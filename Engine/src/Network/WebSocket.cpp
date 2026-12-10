#include "Network/WebSocket.h"
#include "Core/Log.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <random>

#if defined(_WIN32)
#   ifndef WIN32_LEAN_AND_MEAN
#   define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#   define NOMINMAX
#   endif
#   include <winsock2.h>
#   include <ws2tcpip.h>
#   define SECURITY_WIN32
#   include <wincrypt.h>
#   include <security.h>
#   include <schannel.h>
#   include <ncrypt.h>
#   include <fstream>
#   include <sstream>
#   define MDB_WS_SOCKETS 1
#   define MDB_WS_TLS 1
using WsSocket = SOCKET;
static const WsSocket kNoWs = INVALID_SOCKET;
static int WsLastError() { return WSAGetLastError(); }
static bool WsWouldBlock(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY; }
static void WsCloseSocket(WsSocket s) { closesocket(s); }
static void WsNonBlocking(WsSocket s) { u_long nb = 1; ioctlsocket(s, FIONBIO, &nb); }
#elif !defined(__EMSCRIPTEN__)
#   include <arpa/inet.h>
#   include <cerrno>
#   include <fcntl.h>
#   include <netdb.h>
#   include <netinet/in.h>
#   include <netinet/tcp.h>
#   include <sys/select.h>
#   include <sys/socket.h>
#   include <unistd.h>
#   define MDB_WS_SOCKETS 1
#   ifdef MDB_OPENSSL                  // wss:// through OpenSSL (CMake defines it when it finds the library)
#   include <openssl/err.h>
#   include <openssl/pkcs12.h>
#   include <openssl/ssl.h>
#   include <openssl/x509v3.h>
#   include <cstdio>
#   define MDB_WS_TLS 1
#   endif
using WsSocket = int;
static const WsSocket kNoWs = -1;
static int WsLastError() { return errno; }
static bool WsWouldBlock(int e) { return e == EWOULDBLOCK || e == EAGAIN || e == EINPROGRESS; }
static void WsCloseSocket(WsSocket s) { close(s); }
static void WsNonBlocking(WsSocket s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace Engine {

    // ------------------------------------------------------------------ helpers
    bool IsWsUrl(const std::string& a) { return a.rfind("ws://", 0) == 0 || a.rfind("wss://", 0) == 0; }

    bool WsTlsAvailable() {
#if defined(MDB_WS_TLS) || defined(__EMSCRIPTEN__)
        return true;
#else
        return false;
#endif
    }

#ifdef __EMSCRIPTEN__
    EM_JS(int, mdbws_page_secure, (), { return (typeof location !== "undefined" && location.protocol === "https:") ? 1 : 0; });
#endif
    bool WsPageSecure() {
#ifdef __EMSCRIPTEN__
        return mdbws_page_secure() != 0;
#else
        return false;
#endif
    }

    bool ParseWsUrl(const std::string& url, std::string& host, uint16_t& port, std::string& path, uint16_t defaultPort, bool* secure) {
        std::string s = url;
        if (secure) *secure = false;
        if (s.rfind("ws://", 0) == 0) s = s.substr(5);
        else if (s.rfind("wss://", 0) == 0) { s = s.substr(6); if (secure) *secure = true; }
        const size_t slash = s.find('/');
        path = slash == std::string::npos ? "/" : s.substr(slash);
        if (slash != std::string::npos) s = s.substr(0, slash);
        const size_t colon = s.rfind(':');
        port = defaultPort;
        if (colon != std::string::npos) {
            try { const int p = std::stoi(s.substr(colon + 1)); if (p <= 0 || p > 65535) return false; port = (uint16_t)p; }
            catch (...) { return false; }
            s = s.substr(0, colon);
        }
        host = s.empty() ? "127.0.0.1" : s;
        return true;
    }

    namespace {
        // SHA-1 (only for the handshake's accept key)
        void Sha1(const uint8_t* data, size_t len, uint8_t out[20]) {
            uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
            std::vector<uint8_t> m(data, data + len);
            const uint64_t bits = (uint64_t)len * 8;
            m.push_back(0x80);
            while (m.size() % 64 != 56) m.push_back(0);
            for (int i = 7; i >= 0; i--) m.push_back((uint8_t)(bits >> (i * 8)));
            auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
            for (size_t c = 0; c < m.size(); c += 64) {
                uint32_t w[80];
                for (int i = 0; i < 16; i++)
                    w[i] = (uint32_t)m[c + i * 4] << 24 | (uint32_t)m[c + i * 4 + 1] << 16 | (uint32_t)m[c + i * 4 + 2] << 8 | m[c + i * 4 + 3];
                for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
                uint32_t a = h[0], b = h[1], cc = h[2], d = h[3], e = h[4];
                for (int i = 0; i < 80; i++) {
                    uint32_t f, k;
                    if (i < 20) { f = (b & cc) | (~b & d); k = 0x5A827999u; }
                    else if (i < 40) { f = b ^ cc ^ d; k = 0x6ED9EBA1u; }
                    else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8F1BBCDCu; }
                    else { f = b ^ cc ^ d; k = 0xCA62C1D6u; }
                    const uint32_t t = rol(a, 5) + f + e + k + w[i];
                    e = d; d = cc; cc = rol(b, 30); b = a; a = t;
                }
                h[0] += a; h[1] += b; h[2] += cc; h[3] += d; h[4] += e;
            }
            for (int i = 0; i < 5; i++) for (int j = 0; j < 4; j++) out[i * 4 + j] = (uint8_t)(h[i] >> (24 - j * 8));
        }
        std::string Base64(const uint8_t* p, size_t n) {
            static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string s;
            for (size_t i = 0; i < n; i += 3) {
                const uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
                s += t[(v >> 18) & 63]; s += t[(v >> 12) & 63];
                s += i + 1 < n ? t[(v >> 6) & 63] : '=';
                s += i + 2 < n ? t[v & 63] : '=';
            }
            return s;
        }
        std::string Lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }
        // A header's value from an HTTP head (case-insensitive name), "" if missing
        std::string HeaderValue(const std::string& head, const std::string& name) {
            const std::string low = Lower(head), key = "\r\n" + Lower(name) + ":";
            const size_t at = low.find(key);
            if (at == std::string::npos) return {};
            size_t b = at + key.size();
            const size_t e = head.find("\r\n", b);
            while (b < e && head[b] == ' ') b++;
            size_t end = e;
            while (end > b && head[end - 1] == ' ') end--;
            return head.substr(b, end - b);
        }
    }

    std::string WsAcceptKey(const std::string& key) {
        const std::string s = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        uint8_t d[20];
        Sha1((const uint8_t*)s.data(), s.size(), d);
        return Base64(d, 20);
    }

    // ------------------------------------------------------------------ TLS (Windows: Schannel; OpenSSL below)
#if defined(MDB_WS_TLS) && defined(_WIN32)
    namespace {
        std::string SecError(SECURITY_STATUS s) {
            switch (s) {
            case SEC_E_UNTRUSTED_ROOT: return "the server's certificate isn't trusted (self-signed? join with verify = false to test)";
            case SEC_E_CERT_EXPIRED: return "the server's certificate has expired";
            case SEC_E_WRONG_PRINCIPAL: return "the server's certificate is for another name";
            case SEC_E_CERT_UNKNOWN: return "the server's certificate can't be checked";
            case SEC_E_ILLEGAL_MESSAGE: return "the other side refused the TLS handshake";
            case SEC_E_ALGORITHM_MISMATCH: return "no TLS version or cipher in common";
            case SEC_E_NO_CREDENTIALS: return "no usable certificate";
            default: { char b[64]; std::snprintf(b, sizeof(b), "TLS error 0x%08lx", (unsigned long)s); return b; }
            }
        }

        // A server certificate: a .pfx file, or a self-signed one made now (CN=localhost, key kept in the user's
        // "MDB Engine WebSocket" key container, made the first time). nullptr + error if it can't be had.
        PCCERT_CONTEXT LoadServerCertificate(const WsTls& tls, std::string& error) {
            if (tls.Certificate == "self-signed") {
                HCRYPTPROV prov = 0;
                const wchar_t* container = L"MDB Engine WebSocket";
                if (!CryptAcquireContextW(&prov, container, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES, 0) &&
                    !CryptAcquireContextW(&prov, container, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES, CRYPT_NEWKEYSET)) {
                    error = "can't open a key container for the self-signed certificate";
                    return nullptr;
                }
                HCRYPTKEY key = 0;
                if (!CryptGetUserKey(prov, AT_KEYEXCHANGE, &key) && !CryptGenKey(prov, AT_KEYEXCHANGE, (2048u << 16) | CRYPT_EXPORTABLE, &key)) {
                    CryptReleaseContext(prov, 0);
                    error = "can't make a key for the self-signed certificate";
                    return nullptr;
                }
                CryptDestroyKey(key);
                BYTE nameBuf[256];
                DWORD nameSize = sizeof(nameBuf);
                if (!CertStrToNameA(X509_ASN_ENCODING, "CN=localhost", CERT_X500_NAME_STR, nullptr, nameBuf, &nameSize, nullptr)) {
                    CryptReleaseContext(prov, 0);
                    error = "can't name the self-signed certificate";
                    return nullptr;
                }
                CERT_NAME_BLOB subject{ nameSize, nameBuf };
                CRYPT_KEY_PROV_INFO kpi{};
                kpi.pwszContainerName = const_cast<wchar_t*>(container);
                kpi.pwszProvName = const_cast<wchar_t*>(MS_ENH_RSA_AES_PROV_W);
                kpi.dwProvType = PROV_RSA_AES;
                kpi.dwKeySpec = AT_KEYEXCHANGE;
                CRYPT_ALGORITHM_IDENTIFIER alg{};
                alg.pszObjId = const_cast<char*>(szOID_RSA_SHA256RSA);
                SYSTEMTIME start, end;
                GetSystemTime(&start);
                FILETIME ft;
                SystemTimeToFileTime(&start, &ft);
                ULARGE_INTEGER u{ { ft.dwLowDateTime, ft.dwHighDateTime } };
                u.QuadPart -= 86400ull * 10000000ull;                 // from yesterday (clocks differ)
                ft = { u.LowPart, u.HighPart };
                FileTimeToSystemTime(&ft, &start);
                u.QuadPart += 366ull * 86400ull * 10000000ull;        // for a year
                ft = { u.LowPart, u.HighPart };
                FileTimeToSystemTime(&ft, &end);
                PCCERT_CONTEXT cert = CertCreateSelfSignCertificate(prov, &subject, 0, &kpi, &alg, &start, &end, nullptr);
                CryptReleaseContext(prov, 0);
                if (!cert) error = "can't make a self-signed certificate";
                return cert;
            }
            std::ifstream f(tls.Certificate, std::ios::binary);
            if (!f) { error = "can't read the certificate " + tls.Certificate; return nullptr; }
            std::stringstream ss;
            ss << f.rdbuf();
            const std::string bytes = ss.str();
            CRYPT_DATA_BLOB blob{ (DWORD)bytes.size(), (BYTE*)bytes.data() };
            std::wstring pw(tls.Password.begin(), tls.Password.end());
            // (Schannel works in another process, so the key is stored in the user's key store; DropImportedKey removes it
            // again when the server closes)
            HCERTSTORE store = PFXImportCertStore(&blob, pw.c_str(), CRYPT_USER_KEYSET);
            if (!store) { error = "can't open " + tls.Certificate + " (not a .pfx file, or the wrong password)"; return nullptr; }
            PCCERT_CONTEXT found = nullptr;
            for (PCCERT_CONTEXT c = CertEnumCertificatesInStore(store, nullptr); c; c = CertEnumCertificatesInStore(store, c)) {
                HCRYPTPROV_OR_NCRYPT_KEY_HANDLE key = 0;       // (cached on the certificate: nothing to free)
                DWORD spec = 0;
                BOOL mustFree = FALSE;
                if (CryptAcquireCertificatePrivateKey(c, CRYPT_ACQUIRE_CACHE_FLAG | CRYPT_ACQUIRE_ALLOW_NCRYPT_KEY_FLAG | CRYPT_ACQUIRE_SILENT_FLAG,
                                                      nullptr, &key, &spec, &mustFree)) {
                    found = CertDuplicateCertificateContext(c);
                    break;
                }
            }
            CertCloseStore(store, 0);
            if (!found) error = tls.Certificate + " has no certificate with its private key";
            return found;
        }

        // Removes the key a .pfx import stored (CSP or CNG) from the user's key store
        void DropImportedKey(PCCERT_CONTEXT cert) {
            DWORD size = 0;
            if (!CertGetCertificateContextProperty(cert, CERT_KEY_PROV_INFO_PROP_ID, nullptr, &size)) return;
            std::vector<uint8_t> buf(size);
            auto* info = (CRYPT_KEY_PROV_INFO*)buf.data();
            if (!CertGetCertificateContextProperty(cert, CERT_KEY_PROV_INFO_PROP_ID, info, &size)) return;
            if (info->dwProvType == 0) {                                  // a CNG key storage provider
                NCRYPT_PROV_HANDLE prov = 0;
                NCRYPT_KEY_HANDLE key = 0;
                if (NCryptOpenStorageProvider(&prov, info->pwszProvName, 0) == ERROR_SUCCESS) {
                    if (NCryptOpenKey(prov, &key, info->pwszContainerName, info->dwKeySpec, NCRYPT_SILENT_FLAG) == ERROR_SUCCESS)
                        NCryptDeleteKey(key, NCRYPT_SILENT_FLAG);
                    NCryptFreeObject(prov);
                }
            }
            else {
                HCRYPTPROV p = 0;
                CryptAcquireContextW(&p, info->pwszContainerName, info->pwszProvName, info->dwProvType,
                    CRYPT_DELETEKEYSET | (info->dwFlags & CRYPT_MACHINE_KEYSET));
            }
        }

        // One side of a TLS connection over a socket's bytes: Handshake until Done, then Decrypt / Encrypt
        struct Tls {
            CredHandle* Cred = nullptr;              // the server's (shared) or OwnCred (a client's)
            CredHandle OwnCred{};
            bool OwnsCred = false;
            CtxtHandle Ctx{};
            bool HasCtx = false, Server = false, Started = false, Done = false, Failed = false;
            std::string Host, Error;
            SecPkgContext_StreamSizes Sizes{};
            std::vector<uint8_t> RawIn;              // encrypted bytes not used yet

            ~Tls() {
                if (HasCtx) DeleteSecurityContext(&Ctx);
                if (OwnsCred) FreeCredentialsHandle(&OwnCred);
            }
            bool MakeClient(const std::string& host, bool verify, std::string& error) {
                SCHANNEL_CRED sc{};
                sc.dwVersion = SCHANNEL_CRED_VERSION;
                sc.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO |
                    (verify ? SCH_CRED_AUTO_CRED_VALIDATION : SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_SERVERNAME_CHECK);
                const SECURITY_STATUS s = AcquireCredentialsHandleA(nullptr, const_cast<char*>(UNISP_NAME_A), SECPKG_CRED_OUTBOUND,
                    nullptr, &sc, nullptr, nullptr, &OwnCred, nullptr);
                if (s != SEC_E_OK) { error = "can't start TLS: " + SecError(s); return false; }
                OwnsCred = true;
                Cred = &OwnCred;
                Host = host;
                return true;
            }
            // Moves the handshake on with what came in; what to send goes to out. False once it failed.
            bool Handshake(std::vector<uint8_t>& out) {
                while (!Done && !Failed) {
                    if (Started && RawIn.empty()) return true;
                    SecBuffer inB[2] = { { (ULONG)RawIn.size(), SECBUFFER_TOKEN, RawIn.data() }, { 0, SECBUFFER_EMPTY, nullptr } };
                    SecBufferDesc inD{ SECBUFFER_VERSION, 2, inB };
                    SecBuffer outB[1] = { { 0, SECBUFFER_TOKEN, nullptr } };
                    SecBufferDesc outD{ SECBUFFER_VERSION, 1, outB };
                    ULONG attrs = 0;
                    SECURITY_STATUS s;
                    if (Server)
                        s = AcceptSecurityContext(Cred, HasCtx ? &Ctx : nullptr, &inD,
                            ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY | ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM,
                            0, &Ctx, &outD, &attrs, nullptr);
                    else
                        s = InitializeSecurityContextA(Cred, HasCtx ? &Ctx : nullptr, const_cast<char*>(Host.c_str()),
                            ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM,
                            0, 0, Started ? &inD : nullptr, 0, &Ctx, &outD, &attrs, nullptr);
                    Started = true;
                    // (an incomplete first record makes no context yet: a browser's hello with a post-quantum key share
                    // comes in two TCP pieces)
                    if (s == SEC_E_OK || s == SEC_I_CONTINUE_NEEDED || s == SEC_I_INCOMPLETE_CREDENTIALS) HasCtx = true;
                    if (outB[0].cbBuffer && outB[0].pvBuffer) {
                        const uint8_t* p = (const uint8_t*)outB[0].pvBuffer;
                        out.insert(out.end(), p, p + outB[0].cbBuffer);
                        FreeContextBuffer(outB[0].pvBuffer);
                    }
                    if (s == SEC_E_INCOMPLETE_MESSAGE) return true;          // wait for more (nothing used)
                    // what was used: everything but an "extra" tail (the next record)
                    const size_t extra = inB[1].BufferType == SECBUFFER_EXTRA ? inB[1].cbBuffer : 0;
                    RawIn.erase(RawIn.begin(), RawIn.end() - std::min(extra, RawIn.size()));
                    if (s == SEC_E_OK) {
                        Done = true;
                        QueryContextAttributes(&Ctx, SECPKG_ATTR_STREAM_SIZES, &Sizes);
                        return true;
                    }
                    if (s == SEC_I_CONTINUE_NEEDED || s == SEC_I_INCOMPLETE_CREDENTIALS) continue;
                    Failed = true;
                    Error = SecError(s);
                    return false;
                }
                return !Failed;
            }
            // The plain bytes of every whole record in RawIn (to plain). False: the other side closed or it failed.
            bool Decrypt(std::vector<uint8_t>& plain, std::vector<uint8_t>& out) {
                while (Done && !RawIn.empty()) {
                    SecBuffer b[4] = { { (ULONG)RawIn.size(), SECBUFFER_DATA, RawIn.data() }, { 0, SECBUFFER_EMPTY, nullptr },
                                       { 0, SECBUFFER_EMPTY, nullptr }, { 0, SECBUFFER_EMPTY, nullptr } };
                    SecBufferDesc d{ SECBUFFER_VERSION, 4, b };
                    const SECURITY_STATUS s = DecryptMessage(&Ctx, &d, 0, nullptr);
                    if (s == SEC_E_INCOMPLETE_MESSAGE) return true;
                    if (s == SEC_I_CONTEXT_EXPIRED) return false;          // a close_notify
                    if (s != SEC_E_OK && s != SEC_I_RENEGOTIATE) { Failed = true; Error = SecError(s); return false; }
                    std::vector<uint8_t> rest;
                    for (const SecBuffer& x : b) {
                        if (x.BufferType == SECBUFFER_DATA && x.cbBuffer) plain.insert(plain.end(), (uint8_t*)x.pvBuffer, (uint8_t*)x.pvBuffer + x.cbBuffer);
                        if (x.BufferType == SECBUFFER_EXTRA && x.cbBuffer) rest.assign((uint8_t*)x.pvBuffer, (uint8_t*)x.pvBuffer + x.cbBuffer);
                    }
                    RawIn = std::move(rest);
                    if (s == SEC_I_RENEGOTIATE) {                           // post-handshake messages: the handshake goes on
                        Done = false;
                        if (!Handshake(out)) return false;
                    }
                }
                return true;
            }
            void Encrypt(const uint8_t* p, size_t n, std::vector<uint8_t>& out) {
                while (n > 0) {
                    const size_t m = std::min<size_t>(n, Sizes.cbMaximumMessage ? Sizes.cbMaximumMessage : 16384);
                    const size_t base = out.size();
                    out.resize(base + Sizes.cbHeader + m + Sizes.cbTrailer);
                    uint8_t* buf = out.data() + base;
                    std::memcpy(buf + Sizes.cbHeader, p, m);
                    SecBuffer b[4] = { { Sizes.cbHeader, SECBUFFER_STREAM_HEADER, buf }, { (ULONG)m, SECBUFFER_DATA, buf + Sizes.cbHeader },
                                       { Sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, buf + Sizes.cbHeader + m }, { 0, SECBUFFER_EMPTY, nullptr } };
                    SecBufferDesc d{ SECBUFFER_VERSION, 4, b };
                    if (EncryptMessage(&Ctx, 0, &d, 0) != SEC_E_OK) { out.resize(base); Failed = true; Error = "TLS: can't encrypt"; return; }
                    out.resize(base + b[0].cbBuffer + b[1].cbBuffer + b[2].cbBuffer);
                    p += m;
                    n -= m;
                }
            }
        };
    }
#elif defined(MDB_WS_TLS)   // OpenSSL (Linux / macOS): the same Tls over memory BIOs, the server's SSL_CTX in WsServer
    namespace {
        std::string OsslError(const char* what) {
            std::string out = what;
            char b[256];
            bool first = true;
            while (unsigned long e = ERR_get_error()) {
                ERR_error_string_n(e, b, sizeof b);
                out += first ? ": " : "; ";
                out += b;
                first = false;
            }
            return out;
        }

        // A server certificate: a .pfx (PKCS #12) file, or a self-signed one made now (CN=localhost, also for 127.0.0.1)
        SSL_CTX* MakeServerCtx(const WsTls& tls, std::string& error) {
            EVP_PKEY* key = nullptr;
            X509* cert = nullptr;
            STACK_OF(X509)* chain = nullptr;
            if (tls.Certificate == "self-signed") {
                key = EVP_RSA_gen(2048);
                cert = X509_new();
                if (!key || !cert) { error = OsslError("can't make a key"); EVP_PKEY_free(key); X509_free(cert); return nullptr; }
                X509_set_version(cert, 2);
                ASN1_INTEGER_set(X509_get_serialNumber(cert), (long)(std::random_device{}() & 0x7fffffff));
                X509_gmtime_adj(X509_getm_notBefore(cert), -86400L);          // a year from yesterday
                X509_gmtime_adj(X509_getm_notAfter(cert), 365L * 86400L);
                X509_set_pubkey(cert, key);
                X509_NAME* name = X509_get_subject_name(cert);
                X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char*)"localhost", -1, -1, 0);
                X509_set_issuer_name(cert, name);
                X509V3_CTX v3;
                X509V3_set_ctx_nodb(&v3);
                X509V3_set_ctx(&v3, cert, cert, nullptr, nullptr, 0);
                if (X509_EXTENSION* san = X509V3_EXT_conf_nid(nullptr, &v3, NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1")) {
                    X509_add_ext(cert, san, -1);
                    X509_EXTENSION_free(san);
                }
                if (!X509_sign(cert, key, EVP_sha256())) { error = OsslError("can't sign the certificate"); EVP_PKEY_free(key); X509_free(cert); return nullptr; }
            }
            else {
                FILE* f = std::fopen(tls.Certificate.c_str(), "rb");
                if (!f) { error = "can't open the certificate file " + tls.Certificate; return nullptr; }
                PKCS12* p12 = d2i_PKCS12_fp(f, nullptr);
                std::fclose(f);
                if (!p12) { error = OsslError("not a .pfx (PKCS #12) file"); return nullptr; }
                const bool ok = PKCS12_parse(p12, tls.Password.c_str(), &key, &cert, &chain) == 1;
                PKCS12_free(p12);
                if (!ok || !key || !cert) { error = OsslError("can't read the certificate (wrong password?)"); return nullptr; }
            }
            SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
            bool ok = ctx && SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) == 1 &&
                      SSL_CTX_use_certificate(ctx, cert) == 1 && SSL_CTX_use_PrivateKey(ctx, key) == 1 &&
                      SSL_CTX_check_private_key(ctx) == 1;
            if (ok && chain)
                for (int i = 0; i < sk_X509_num(chain); i++) SSL_CTX_add1_chain_cert(ctx, sk_X509_value(chain, i));
            if (!ok) { error = OsslError("can't use the certificate"); SSL_CTX_free(ctx); ctx = nullptr; }
            EVP_PKEY_free(key);
            X509_free(cert);
            sk_X509_pop_free(chain, X509_free);
            return ctx;
        }

        struct Tls {
            SSL_CTX** Cred = nullptr;                // the server's (shared)
            SSL_CTX* OwnCtx = nullptr;               // a client's
            SSL* S = nullptr;
            BIO* Rb = nullptr;                       // what came in (encrypted)
            BIO* Wb = nullptr;                       // what to send (encrypted)
            bool Server = false, Verify = true, Done = false, Failed = false;
            std::string Host, Error;
            std::vector<uint8_t> RawIn;              // encrypted bytes not handed to OpenSSL yet

            ~Tls() {
                if (S) SSL_free(S);                  // (frees both BIOs)
                if (OwnCtx) SSL_CTX_free(OwnCtx);
            }
            bool MakeClient(const std::string& host, bool verify, std::string& error) {
                OwnCtx = SSL_CTX_new(TLS_client_method());
                if (!OwnCtx) { error = OsslError("can't start TLS"); return false; }
                SSL_CTX_set_min_proto_version(OwnCtx, TLS1_2_VERSION);
                if (verify) { SSL_CTX_set_default_verify_paths(OwnCtx); SSL_CTX_set_verify(OwnCtx, SSL_VERIFY_PEER, nullptr); }
                else SSL_CTX_set_verify(OwnCtx, SSL_VERIFY_NONE, nullptr);
                Host = host;
                Verify = verify;
                return true;
            }
            bool Start() {
                if (S) return true;
                SSL_CTX* ctx = Server ? (Cred ? *Cred : nullptr) : OwnCtx;
                if (!ctx || !(S = SSL_new(ctx))) { Failed = true; Error = OsslError("can't start TLS"); return false; }
                Rb = BIO_new(BIO_s_mem());
                Wb = BIO_new(BIO_s_mem());
                BIO_set_mem_eof_return(Rb, -1);      // empty = "wait for more", not the end
                SSL_set_bio(S, Rb, Wb);
                if (Server) SSL_set_accept_state(S);
                else {
                    SSL_set_connect_state(S);
                    SSL_set_tlsext_host_name(S, Host.c_str());
                    if (Verify) SSL_set1_host(S, Host.c_str());
                }
                return true;
            }
            void Feed() {
                if (RawIn.empty()) return;
                BIO_write(Rb, RawIn.data(), (int)RawIn.size());
                RawIn.clear();
            }
            void Drain(std::vector<uint8_t>& out) {
                char buf[16384];
                int n;
                while ((n = BIO_read(Wb, buf, sizeof buf)) > 0) out.insert(out.end(), buf, buf + n);
            }
            void Fail(int r) {
                Failed = true;
                const long v = SSL_get_verify_result(S);
                if (!Server && v != X509_V_OK) {
                    Error = v == X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT || v == X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN ||
                            v == X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY
                        ? "the server's certificate isn't trusted (self-signed? join with verify = false to test)"
                        : v == X509_V_ERR_CERT_HAS_EXPIRED ? "the server's certificate has expired"
                        : v == X509_V_ERR_HOSTNAME_MISMATCH ? "the server's certificate is for another name"
                        : std::string("the server's certificate can't be checked: ") + X509_verify_cert_error_string(v);
                }
                else Error = OsslError(r == 0 ? "the other side closed the connection" : "the TLS handshake failed");
            }
            bool Handshake(std::vector<uint8_t>& out) {
                if (Failed || !Start()) return false;
                if (Done) return true;
                Feed();
                const int r = SSL_do_handshake(S);
                Drain(out);
                if (r == 1) { Done = true; return true; }
                const int e = SSL_get_error(S, r);
                if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return true;
                Fail(r);
                return false;
            }
            bool Decrypt(std::vector<uint8_t>& plain, std::vector<uint8_t>& out) {
                if (!Done || !S) return !Failed;
                Feed();
                char buf[16384];
                for (;;) {
                    const int n = SSL_read(S, buf, sizeof buf);
                    if (n > 0) { plain.insert(plain.end(), buf, buf + n); continue; }
                    const int e = SSL_get_error(S, n);
                    Drain(out);                       // (key updates, session tickets)
                    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return true;
                    if (e == SSL_ERROR_ZERO_RETURN) return false;   // a close_notify
                    Failed = true;
                    Error = OsslError("TLS: can't decrypt");
                    return false;
                }
            }
            void Encrypt(const uint8_t* p, size_t n, std::vector<uint8_t>& out) {
                while (n > 0) {
                    const int w = SSL_write(S, p, (int)std::min<size_t>(n, 16384));
                    if (w <= 0) { Failed = true; Error = "TLS: can't encrypt"; return; }
                    p += w;
                    n -= (size_t)w;
                }
                Drain(out);
            }
        };
    }
#endif

    // ------------------------------------------------------------------ one connection (desktop): frames both ways
#ifdef MDB_WS_SOCKETS
    namespace {
        struct Conn {
            WsSocket S = kNoWs;
            bool Client = false;                    // a client masks what it sends
            bool Open = false;                      // the upgrade is done
            bool Closing = false, Dead = false;
            bool Sniffed = false;                   // (server) the first byte seen: TLS or not
            uint32_t PeerIp = 0;                    // (server) the client's IPv4 address, network order
            std::vector<uint8_t> In, Out, Frag;
            int FragOp = 0;
#ifdef MDB_WS_TLS
            std::unique_ptr<Tls> T;                 // wss://: Out is encrypted into Wire, what comes in is decrypted into In
            std::vector<uint8_t> Wire;
            // Handshake / decrypt what came in
            void Pump() {
                if (!T->Done && !T->Handshake(Wire)) { Dead = true; return; }
                if (T->Done && !T->Decrypt(In, Wire)) Dead = true;
            }
#endif

            void Queue(uint8_t opcode, const uint8_t* p, size_t n) {
                Out.push_back((uint8_t)(0x80 | opcode));
                const uint8_t mask = Client ? 0x80 : 0;
                if (n < 126) Out.push_back((uint8_t)(mask | n));
                else if (n < 65536) { Out.push_back(mask | 126); Out.push_back((uint8_t)(n >> 8)); Out.push_back((uint8_t)n); }
                else { Out.push_back(mask | 127); for (int i = 7; i >= 0; i--) Out.push_back((uint8_t)((uint64_t)n >> (i * 8))); }
                if (Client) {
                    static std::mt19937 rng(std::random_device{}());
                    uint8_t k[4];
                    for (uint8_t& b : k) b = (uint8_t)rng();
                    Out.insert(Out.end(), k, k + 4);
                    for (size_t i = 0; i < n; i++) Out.push_back(p[i] ^ k[i & 3]);
                }
                else Out.insert(Out.end(), p, p + n);
            }
            void FlushOut() {
                std::vector<uint8_t>* wire = &Out;
#ifdef MDB_WS_TLS
                if (T) {                                    // plain bytes wait for the handshake, then go encrypted
                    if (T->Done && !Out.empty()) { T->Encrypt(Out.data(), Out.size(), Wire); Out.clear(); }
                    wire = &Wire;
                }
#endif
                while (!wire->empty() && !Dead) {
                    const int n = send(S, (const char*)wire->data(), (int)std::min<size_t>(wire->size(), 1 << 20), 0);
                    if (n > 0) { wire->erase(wire->begin(), wire->begin() + n); continue; }
                    if (n < 0 && WsWouldBlock(WsLastError())) break;
                    Dead = true;
                }
            }
            // read what came in (Dead: the other side closed)
            void Read() {
                uint8_t buf[16384];
                for (;;) {
                    const int n = recv(S, (char*)buf, sizeof(buf), 0);
                    if (n > 0) {
#ifdef MDB_WS_TLS
                        if (T) { T->RawIn.insert(T->RawIn.end(), buf, buf + n); continue; }
#endif
                        In.insert(In.end(), buf, buf + n);
                        continue;
                    }
                    if (n == 0) { Dead = true; break; }
                    if (!WsWouldBlock(WsLastError())) Dead = true;
                    break;
                }
#ifdef MDB_WS_TLS
                if (T && !Dead) Pump();
#endif
            }
            // complete frames out of In: data messages to out
            void Frames(uint32_t id, std::vector<WsMessage>& out) {
                size_t at = 0;
                for (;;) {
                    if (In.size() - at < 2) break;
                    const uint8_t b0 = In[at], b1 = In[at + 1];
                    const bool fin = b0 & 0x80, masked = b1 & 0x80;
                    const int op = b0 & 0x0F;
                    uint64_t len = b1 & 0x7F;
                    size_t h = 2;
                    if (len == 126) { if (In.size() - at < 4) break; len = (uint64_t)In[at + 2] << 8 | In[at + 3]; h = 4; }
                    else if (len == 127) {
                        if (In.size() - at < 10) break;
                        len = 0;
                        for (int i = 0; i < 8; i++) len = len << 8 | In[at + 2 + i];
                        h = 10;
                    }
                    if (len > (64u << 20)) { Dead = true; return; }      // nothing this big is ours
                    const size_t mk = masked ? 4 : 0;
                    if (In.size() - at < h + mk + len) break;
                    std::vector<uint8_t> pay(In.begin() + at + h + mk, In.begin() + at + h + mk + (size_t)len);
                    if (masked) for (size_t i = 0; i < pay.size(); i++) pay[i] ^= In[at + h + (i & 3)];
                    at += h + mk + (size_t)len;
                    if (op == 8) { if (!Closing) Queue(8, pay.data(), std::min<size_t>(pay.size(), 2)); Closing = true; Dead = true; break; }
                    if (op == 9) { Queue(10, pay.data(), pay.size()); continue; }
                    if (op == 10) continue;
                    if (op == 1 || op == 2) {
                        if (fin) out.push_back({ id, std::move(pay) });
                        else { Frag = std::move(pay); FragOp = op; }
                    }
                    else if (op == 0 && FragOp) {
                        Frag.insert(Frag.end(), pay.begin(), pay.end());
                        if (fin) { out.push_back({ id, std::move(Frag) }); Frag.clear(); FragOp = 0; }
                    }
                }
                In.erase(In.begin(), In.begin() + at);
            }
        };
    }
#endif

    // ------------------------------------------------------------------ the server
    struct WsServer::Impl {
#ifdef MDB_WS_SOCKETS
        WsSocket Listen = kNoWs;
        std::map<uint32_t, Conn> Conns;
        uint32_t NextId = 1;
#endif
#if defined(MDB_WS_TLS) && !defined(_WIN32)
        SSL_CTX* Cred = nullptr;
        bool HasCred = false;
        void FreeTls() { if (Cred) SSL_CTX_free(Cred); Cred = nullptr; HasCred = false; }
#elif defined(MDB_WS_TLS)
        PCCERT_CONTEXT Cert = nullptr;
        CredHandle Cred{};
        bool HasCred = false, Imported = false;            // Imported: from a .pfx (its stored key is removed at the end)
        void FreeTls() {
            if (HasCred) FreeCredentialsHandle(&Cred);
            HasCred = false;
            if (Cert) {
                if (Imported) DropImportedKey(Cert);
                CertFreeCertificateContext(Cert);
            }
            Cert = nullptr;
            Imported = false;
        }
#endif
    };

    WsServer::WsServer() : m_Impl(std::make_unique<Impl>()) {}
    WsServer::~WsServer() { Close(); }

    bool WsServer::Listen(uint16_t port, std::string& error, const WsTls* tls) {
        Close();
#ifdef MDB_WS_SOCKETS
        Impl& I = *m_Impl;
        if (tls && !tls->Certificate.empty()) {
#if defined(MDB_WS_TLS) && !defined(_WIN32)
            I.Cred = MakeServerCtx(*tls, error);
            if (!I.Cred) return false;
            I.HasCred = true;
#elif defined(MDB_WS_TLS)
            I.Cert = LoadServerCertificate(*tls, error);
            if (!I.Cert) return false;
            I.Imported = tls->Certificate != "self-signed";
            SCHANNEL_CRED sc{};
            sc.dwVersion = SCHANNEL_CRED_VERSION;
            sc.cCreds = 1;
            sc.paCred = &I.Cert;
            sc.dwFlags = SCH_USE_STRONG_CRYPTO;
            const SECURITY_STATUS s = AcquireCredentialsHandleA(nullptr, const_cast<char*>(UNISP_NAME_A), SECPKG_CRED_INBOUND,
                nullptr, &sc, nullptr, nullptr, &I.Cred, nullptr);
            if (s != SEC_E_OK) { error = "can't use the certificate: " + SecError(s); I.FreeTls(); return false; }
            I.HasCred = true;
#else
            error = "wss:// can't be served here (no TLS on this platform yet)";
            return false;
#endif
        }
        WsSocket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == kNoWs) { error = "can't make a TCP socket"; return false; }
#ifndef _WIN32
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
#endif
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons(port);
        if (bind(s, (sockaddr*)&a, sizeof(a)) != 0 || listen(s, 16) != 0) {
            WsCloseSocket(s);
            error = "TCP port " + std::to_string(port) + " is taken";
            return false;
        }
        WsNonBlocking(s);
        I.Listen = s;
        return true;
#else
        (void)port;
        error = "a browser can't host";
        return false;
#endif
    }

    void WsServer::Close() {
#ifdef MDB_WS_SOCKETS
        Impl& I = *m_Impl;
        for (auto& [id, c] : I.Conns) {
            if (c.Open && !c.Dead) { const uint8_t code[2] = { 0x03, 0xE9 }; c.Queue(8, code, 2); c.FlushOut(); }   // 1001 going away
            WsCloseSocket(c.S);
        }
        I.Conns.clear();
        if (I.Listen != kNoWs) WsCloseSocket(I.Listen);
        I.Listen = kNoWs;
#endif
#ifdef MDB_WS_TLS
        m_Impl->FreeTls();
#endif
    }

    bool WsServer::Secure() const {
#ifdef MDB_WS_TLS
        return m_Impl->HasCred;
#else
        return false;
#endif
    }

    bool WsServer::Secure(uint32_t conn) const {
#ifdef MDB_WS_TLS
        auto it = m_Impl->Conns.find(conn);
        return it != m_Impl->Conns.end() && it->second.T != nullptr;
#else
        (void)conn;
        return false;
#endif
    }

    bool WsServer::Listening() const {
#ifdef MDB_WS_SOCKETS
        return m_Impl->Listen != kNoWs;
#else
        return false;
#endif
    }

    size_t WsServer::Connections() const {
#ifdef MDB_WS_SOCKETS
        return m_Impl->Conns.size();
#else
        return 0;
#endif
    }

    uint32_t WsServer::PeerIp(uint32_t conn) const {
#ifdef MDB_WS_SOCKETS
        auto it = m_Impl->Conns.find(conn);
        return it != m_Impl->Conns.end() ? it->second.PeerIp : 0;
#else
        (void)conn;
        return 0;
#endif
    }

    void WsServer::Poll(std::vector<WsMessage>& messages, std::vector<uint32_t>& closed) {
#ifdef MDB_WS_SOCKETS
        Impl& I = *m_Impl;
        if (I.Listen == kNoWs) return;
        for (;;) {                                         // new connections
            sockaddr_in peer{};
#ifdef _WIN32
            int peerLen = sizeof(peer);
#else
            socklen_t peerLen = sizeof(peer);
#endif
            WsSocket s = accept(I.Listen, (sockaddr*)&peer, &peerLen);
            if (s == kNoWs) break;
            WsNonBlocking(s);
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
            Conn c;
            c.S = s;
            c.PeerIp = peer.sin_family == AF_INET ? peer.sin_addr.s_addr : 0;
            I.Conns[I.NextId++] = std::move(c);
        }
        for (auto it = I.Conns.begin(); it != I.Conns.end();) {
            Conn& c = it->second;
            c.Read();
            if (!c.Sniffed && !c.In.empty() && !c.Dead) {  // the first byte: a TLS handshake record (0x16), or plain HTTP
                c.Sniffed = true;
                if (c.In[0] == 0x16) {
#ifdef MDB_WS_TLS
                    if (I.HasCred) {
                        c.T = std::make_unique<Tls>();
                        c.T->Server = true;
                        c.T->Cred = &I.Cred;
                        c.T->RawIn = std::move(c.In);
                        c.In.clear();
                        c.Pump();
                    }
                    else c.Dead = true;                    // wss:// to a server without a certificate
#else
                    c.Dead = true;
#endif
                }
            }
            if (!c.Open && !c.Dead && c.Sniffed) {         // the HTTP upgrade
                const std::string text(c.In.begin(), c.In.end());
                const size_t end = text.find("\r\n\r\n");
                if (end != std::string::npos) {
                    const std::string head = text.substr(0, end + 2);
                    const std::string key = HeaderValue(head, "Sec-WebSocket-Key");
                    if (head.rfind("GET ", 0) != 0 || key.empty() || Lower(HeaderValue(head, "Upgrade")) != "websocket") {
                        const std::string no = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                        c.Out.insert(c.Out.end(), no.begin(), no.end());
                        c.FlushOut();
                        c.Dead = true;
                    }
                    else {
                        const std::string yes = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                            "Sec-WebSocket-Accept: " + WsAcceptKey(key) + "\r\n\r\n";
                        c.Out.insert(c.Out.end(), yes.begin(), yes.end());
                        c.In.erase(c.In.begin(), c.In.begin() + end + 4);
                        c.Open = true;
                    }
                }
                else if (c.In.size() > 16384) c.Dead = true;
            }
            if (c.Open) c.Frames(it->first, messages);
            c.FlushOut();
            if (c.Dead) {
                c.FlushOut();
                WsCloseSocket(c.S);
                if (c.Open) closed.push_back(it->first);
                it = I.Conns.erase(it);
            }
            else ++it;
        }
#else
        (void)messages; (void)closed;
#endif
    }

    bool WsServer::Send(uint32_t conn, const uint8_t* data, size_t size) {
#ifdef MDB_WS_SOCKETS
        auto it = m_Impl->Conns.find(conn);
        if (it == m_Impl->Conns.end() || !it->second.Open || it->second.Dead) return false;
        it->second.Queue(2, data, size);
        it->second.FlushOut();
        return true;
#else
        (void)conn; (void)data; (void)size;
        return false;
#endif
    }

    void WsServer::Drop(uint32_t conn) {
#ifdef MDB_WS_SOCKETS
        auto it = m_Impl->Conns.find(conn);
        if (it == m_Impl->Conns.end()) return;
        const uint8_t code[2] = { 0x03, 0xE8 };            // 1000 normal
        if (it->second.Open) { it->second.Queue(8, code, 2); it->second.FlushOut(); }
        WsCloseSocket(it->second.S);
        m_Impl->Conns.erase(it);
#else
        (void)conn;
#endif
    }

    // ------------------------------------------------------------------ the client
#ifdef __EMSCRIPTEN__
    // The browser's WebSocket: messages kept in a JS queue per socket, read one at a time
    EM_JS(int, mdbws_open, (const char* url), {
        if (!Module.mdbws) Module.mdbws = { next: 1, socks: {} };
        const id = Module.mdbws.next++;
        const rec = { q: [], state: 1, error: "" };
        try {
            const ws = new WebSocket(UTF8ToString(url));
            ws.binaryType = "arraybuffer";
            ws.onopen = () => { rec.state = 2; };
            ws.onmessage = (e) => {
                if (typeof e.data === "string") rec.q.push(new TextEncoder().encode(e.data));
                else rec.q.push(new Uint8Array(e.data));
            };
            ws.onerror = () => { if (rec.state !== 2) { rec.state = 3; rec.error = "can't connect"; } };
            ws.onclose = (e) => { rec.state = rec.state === 1 ? 3 : 0; if (!rec.error) rec.error = "closed (" + e.code + ")"; };
            rec.ws = ws;
        } catch (err) { rec.state = 3; rec.error = String(err); }
        Module.mdbws.socks[id] = rec;
        return id;
    });
    EM_JS(int, mdbws_state, (int id), {                    // 0 closed, 1 connecting, 2 open, 3 failed
        const r = Module.mdbws && Module.mdbws.socks[id];
        return r ? r.state : 0;
    });
    EM_JS(int, mdbws_peek, (int id), {                     // the next message's size, -1 = none
        const r = Module.mdbws && Module.mdbws.socks[id];
        return r && r.q.length ? r.q[0].length : -1;
    });
    EM_JS(void, mdbws_take, (int id, uint8_t* out), {
        const r = Module.mdbws.socks[id];
        const m = r.q.shift();
        HEAPU8.set(m, out);
    });
    EM_JS(int, mdbws_send, (int id, const uint8_t* p, int n), {
        const r = Module.mdbws && Module.mdbws.socks[id];
        if (!r || r.state !== 2) return 0;
        try { r.ws.send(HEAPU8.slice(p, p + n)); return 1; } catch (err) { return 0; }
    });
    EM_JS(void, mdbws_close, (int id), {
        const r = Module.mdbws && Module.mdbws.socks[id];
        if (!r) return;
        try { if (r.ws) r.ws.close(1000); } catch (err) {}
        delete Module.mdbws.socks[id];
    });
#endif

    struct WsClient::Impl {
        State St = State::Closed;
        std::string Error, Host, Path;
        uint16_t Port = 0;
        bool Secure = false, Verify = true;
        std::vector<std::vector<uint8_t>> Waiting;         // sent before it opened
#ifdef MDB_WS_SOCKETS
        Conn C;
        bool Upgrading = false;
        std::string Key;
#endif
#ifdef __EMSCRIPTEN__
        int Id = 0;
#endif
    };

    WsClient::WsClient() : m_Impl(std::make_unique<Impl>()) {}
    WsClient::~WsClient() { Close(); }
    WsClient::State WsClient::GetState() const { return m_Impl->St; }
    const std::string& WsClient::Error() const { return m_Impl->Error; }

    bool WsClient::Secure() const { return m_Impl->Secure && m_Impl->St != State::Closed; }

    bool WsClient::Connect(const std::string& url, uint16_t defaultPort, std::string& error, bool verify) {
        Close();
        Impl& I = *m_Impl;
        if (!ParseWsUrl(url, I.Host, I.Port, I.Path, defaultPort, &I.Secure)) { error = "not a ws:// or wss:// address: " + url; return false; }
        I.Verify = verify;
#ifdef __EMSCRIPTEN__
        // (the browser checks the certificate of a wss:// server itself; verify can't turn that off)
        const std::string full = std::string(I.Secure ? "wss://" : "ws://") + I.Host + ":" + std::to_string(I.Port) + I.Path;
        I.Id = mdbws_open(full.c_str());
        I.St = State::Connecting;
        return true;
#elif defined(MDB_WS_SOCKETS)
        addrinfo hints{}, * res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(I.Host.c_str(), nullptr, &hints, &res) != 0 || !res) { error = "can't find " + I.Host; return false; }
        sockaddr_in a = *(sockaddr_in*)res->ai_addr;
        freeaddrinfo(res);
        a.sin_port = htons(I.Port);
        WsSocket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == kNoWs) { error = "can't make a TCP socket"; return false; }
        WsNonBlocking(s);
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
        if (connect(s, (sockaddr*)&a, sizeof(a)) != 0 && !WsWouldBlock(WsLastError())) {
            WsCloseSocket(s);
            error = "can't connect to " + I.Host;
            return false;
        }
        I.C = Conn{};
        I.C.S = s;
        I.C.Client = true;
        I.C.Sniffed = true;
        if (I.Secure) {
#ifdef MDB_WS_TLS
            I.C.T = std::make_unique<Tls>();
            if (!I.C.T->MakeClient(I.Host, verify, error)) { WsCloseSocket(s); I.C = Conn{}; return false; }
#else
            WsCloseSocket(s);
            I.C = Conn{};
            error = "wss:// can't be joined from here (no TLS on this platform yet)";
            return false;
#endif
        }
        I.Upgrading = false;
        I.St = State::Connecting;
        return true;
#else
        error = "no sockets here";
        return false;
#endif
    }

    void WsClient::Close() {
        Impl& I = *m_Impl;
#ifdef __EMSCRIPTEN__
        if (I.Id) mdbws_close(I.Id);
        I.Id = 0;
#elif defined(MDB_WS_SOCKETS)
        if (I.C.S != kNoWs) {
            if (I.C.Open && !I.C.Dead) { const uint8_t code[2] = { 0x03, 0xE8 }; I.C.Queue(8, code, 2); I.C.FlushOut(); }
            WsCloseSocket(I.C.S);
        }
        I.C = Conn{};
#endif
        I.Waiting.clear();
        I.St = State::Closed;
    }

    void WsClient::Poll(std::vector<WsMessage>& messages) {
        Impl& I = *m_Impl;
        if (I.St == State::Closed || I.St == State::Failed) return;
#ifdef __EMSCRIPTEN__
        const int st = mdbws_state(I.Id);
        if (st == 2 && I.St == State::Connecting) {
            I.St = State::Open;
            for (auto& w : I.Waiting) mdbws_send(I.Id, w.data(), (int)w.size());
            I.Waiting.clear();
        }
        for (int n = mdbws_peek(I.Id); n >= 0; n = mdbws_peek(I.Id)) {
            WsMessage m;
            m.Conn = 1;
            m.Data.resize((size_t)n);
            mdbws_take(I.Id, m.Data.data());
            messages.push_back(std::move(m));
        }
        if (st == 3) { I.St = State::Failed; I.Error = "can't connect to " + I.Host + ":" + std::to_string(I.Port); }
        else if (st == 0 && I.St == State::Open) { I.St = State::Closed; I.Error = "the connection closed"; }
#elif defined(MDB_WS_SOCKETS)
        Conn& c = I.C;
        if (I.St == State::Connecting && !I.Upgrading) {   // the TCP connect: writable = done
            fd_set w, e;
            FD_ZERO(&w); FD_ZERO(&e);
            FD_SET(c.S, &w); FD_SET(c.S, &e);
            timeval tv{ 0, 0 };
            if (select((int)c.S + 1, nullptr, &w, &e, &tv) > 0) {
                int err = 0;
#ifdef _WIN32
                int len = sizeof(err);
#else
                socklen_t len = sizeof(err);
#endif
                getsockopt(c.S, SOL_SOCKET, SO_ERROR, (char*)&err, &len);
                if (FD_ISSET(c.S, &e) || err != 0) { I.St = State::Failed; I.Error = "can't connect to " + I.Host + ":" + std::to_string(I.Port); return; }
#ifdef MDB_WS_TLS
                if (c.T) c.Pump();                        // the TLS hello first; the upgrade waits for the handshake
#endif
                static std::mt19937 rng(std::random_device{}());
                uint8_t k[16];
                for (uint8_t& b : k) b = (uint8_t)rng();
                I.Key = Base64(k, 16);
                const std::string req = "GET " + I.Path + " HTTP/1.1\r\nHost: " + I.Host + ":" + std::to_string(I.Port) +
                    "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + I.Key + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
                c.Out.insert(c.Out.end(), req.begin(), req.end());
                I.Upgrading = true;
            }
        }
        if (I.Upgrading || I.St == State::Open) c.Read();
        if (I.St == State::Connecting && I.Upgrading) {
            const std::string text(c.In.begin(), c.In.end());
            const size_t end = text.find("\r\n\r\n");
            if (end != std::string::npos) {
                const std::string head = text.substr(0, end + 2);
                if (head.find(" 101") == std::string::npos || HeaderValue(head, "Sec-WebSocket-Accept") != WsAcceptKey(I.Key)) {
                    I.St = State::Failed; I.Error = "the server didn't accept the WebSocket";
                    return;
                }
                c.In.erase(c.In.begin(), c.In.begin() + end + 4);
                c.Open = true;
                I.St = State::Open;
                for (auto& w : I.Waiting) c.Queue(2, w.data(), w.size());
                I.Waiting.clear();
            }
        }
        if (c.Open) c.Frames(1, messages);
        c.FlushOut();
        if (c.Dead) {
            I.St = I.St == State::Open ? State::Closed : State::Failed;
            I.Error = I.St == State::Closed ? "the connection closed" : "can't connect to " + I.Host;
#ifdef MDB_WS_TLS
            if (c.T && c.T->Failed) I.Error = "TLS: " + c.T->Error;
#endif
            WsCloseSocket(c.S);
            c.S = kNoWs;
        }
#else
        (void)messages;
#endif
    }

    bool WsClient::Send(const uint8_t* data, size_t size) {
        Impl& I = *m_Impl;
        if (I.St == State::Connecting) { I.Waiting.emplace_back(data, data + size); return true; }
        if (I.St != State::Open) return false;
#ifdef __EMSCRIPTEN__
        return mdbws_send(I.Id, data, (int)size) != 0;
#elif defined(MDB_WS_SOCKETS)
        I.C.Queue(2, data, size);
        I.C.FlushOut();
        return true;
#else
        return false;
#endif
    }
}
