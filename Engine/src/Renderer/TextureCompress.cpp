#include "Renderer/TextureCompress.h"
#include "Core/Log.h"
#include "Runtime/AssetPrefetch.h"
#include "Core/Parallel.h"
#include "Core/Profiler.h"

#include <glad/glad.h>
#include <bc7enc.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <map>
#include <set>
#include <thread>

namespace Engine::TextureCompress {

    namespace {
        std::string g_CacheDir;
        std::set<std::string> g_Entries;          // the cache folder's file names (read once, then kept up to date)
        struct EntryInfo { uint64_t Size = 0; std::filesystem::file_time_type Time{}; };
        std::map<std::string, EntryInfo> g_Info;   // per entry: bytes and last use (the file time; a load renews it)
        uint64_t g_Bytes = 0, g_Limit = 0;
        bool g_LimitSet = false;
        size_t g_Pruned = 0;
        bool g_Scanned = false;
        std::mutex g_Mutex;

        constexpr char kMagic[8] = { 'M', 'D', 'B', 'T', 'E', 'X', '0', '1' };
        constexpr uint32_t kFormatBC7 = 1, kFormatBC5 = 2;

        uint64_t Limit() {
            if (!g_LimitSet) {
                g_LimitSet = true;
                g_Limit = 4096ull << 20;
                if (const char* e = std::getenv("MDB_TEXTURE_CACHE_MB"); e && *e) g_Limit = std::strtoull(e, nullptr, 10) << 20;
            }
            return g_Limit;
        }

        // Over the limit: the least recently used entries go until it holds 90% of it (under g_Mutex)
        void Prune() {
            const uint64_t limit = Limit();
            if (limit == 0 || g_Bytes <= limit || g_CacheDir.empty()) return;
            std::vector<std::pair<std::filesystem::file_time_type, std::string>> byAge;
            for (const auto& [name, info] : g_Info) byAge.emplace_back(info.Time, name);
            std::sort(byAge.begin(), byAge.end());
            const uint64_t goal = limit / 10 * 9;
            size_t removed = 0;
            uint64_t freed = 0;
            for (const auto& [time, name] : byAge) {
                if (g_Bytes <= goal) break;
                std::error_code ec;
                std::filesystem::remove(std::filesystem::u8path(g_CacheDir + name + ".mdbtex"), ec);
                if (ec) continue;
                const uint64_t size = g_Info[name].Size;
                g_Bytes -= std::min(g_Bytes, size);
                freed += size;
                g_Info.erase(name);
                g_Entries.erase(name);
                removed++;
            }
            g_Pruned += removed;
            if (removed) ENGINE_INFO("Texture cache: removed {} entries used least recently ({:.0f} MB) to stay under {:.0f} MB",
                removed, freed / 1048576.0, limit / 1048576.0);
        }

        void Scan() {
            if (g_Scanned) return;
            g_Scanned = true;
            g_Entries.clear();
            g_Info.clear();
            g_Bytes = 0;
            if (g_CacheDir.empty()) return;
            std::error_code ec;
            for (const auto& f : std::filesystem::directory_iterator(std::filesystem::u8path(g_CacheDir), ec)) {
                if (f.path().extension() != ".mdbtex") continue;
                const std::string name = f.path().stem().string();   // hex names: plain ASCII
                g_Entries.insert(name);
                std::error_code e2;
                EntryInfo info;
                info.Size = f.file_size(e2);
                info.Time = f.last_write_time(e2);
                g_Info[name] = info;
                g_Bytes += info.Size;
            }
            Prune();
        }

        struct Tables {
            float ToLinear[256];
            uint8_t ToSRGB[4096];
            Tables() {
                for (int i = 0; i < 256; i++) {
                    const float c = i / 255.0f;
                    ToLinear[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
                }
                for (int i = 0; i < 4096; i++) {
                    const float l = i / 4095.0f;
                    const float c = l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f;
                    ToSRGB[i] = (uint8_t)std::clamp((int)std::lround(c * 255.0f), 0, 255);
                }
            }
        };
        const Tables& T() { static Tables t; return t; }
    }

    bool Enabled() {
        static const bool on = [] {
            const char* e = std::getenv("MDB_TEXTURE_COMPRESSION");
            if (e && std::string(e) == "0") return false;
#ifdef __EMSCRIPTEN__
            const bool bptc = mdbgl_HasBPTC() != 0;          // asked once a GL context exists (the first texture load)
            ENGINE_INFO("BC7 textures: {}", bptc ? "yes (EXT_texture_compression_bptc)"
                                                 : "no, this browser lacks EXT_texture_compression_bptc (RGBA8)");
            return bptc;
#else
            return true;
#endif
        }();
        return on;
    }

    bool CanEncode() {
#ifdef __EMSCRIPTEN__
        return false;      // one thread: a 4096 x 2048 image would take seconds. A miss stays RGBA8.
#else
        return Enabled();
#endif
    }

    bool HasBC5() {
        if (!Enabled()) return false;
#ifdef __EMSCRIPTEN__
        static const bool rgtc = [] {
            const bool on = mdbgl_HasRGTC() != 0;
            ENGINE_INFO("BC5 normal maps: {}", on ? "yes (EXT_texture_compression_rgtc)" : "no (RGBA8 instead)");
            return on;
        }();
        return rgtc;
#else
        return true;
#endif
    }

    namespace {
        // One worker thread, started with the first job. Declared after the cache's globals, so it is destroyed (and
        // joined: the running job finishes, queued ones are dropped) before them at exit.
        struct Worker {
            std::mutex Mutex;
            std::condition_variable Wake, Idle;
            std::deque<std::function<void()>> Jobs;
            size_t Running = 0;
            bool Stop = false;
            std::thread Thread;
            void Loop() {
                std::unique_lock<std::mutex> lock(Mutex);
                for (;;) {
                    Wake.wait(lock, [&] { return Stop || !Jobs.empty(); });
                    if (Stop) return;
                    auto job = std::move(Jobs.front());
                    Jobs.pop_front();
                    Running++;
                    lock.unlock();
                    { PROFILE_SCOPE("Compress texture"); job(); }
                    lock.lock();
                    Running--;
                    if (Jobs.empty() && Running == 0) Idle.notify_all();
                }
            }
            ~Worker() {
                { std::lock_guard<std::mutex> lock(Mutex); Stop = true; Jobs.clear(); }
                Wake.notify_all();
                if (Thread.joinable()) Thread.join();
            }
        };
        Worker g_Worker;
    }

    bool Background() {
#ifdef __EMSCRIPTEN__
        return false;
#else
        static const bool on = [] {
            const char* e = std::getenv("MDB_TEXTURE_BACKGROUND");
            return !(e && std::string(e) == "0");
        }();
        return on && CanEncode();
#endif
    }

    void RunInBackground(std::function<void()> fn) {
#ifdef __EMSCRIPTEN__
        fn();
#else
        {
            std::lock_guard<std::mutex> lock(g_Worker.Mutex);
            g_Worker.Jobs.push_back(std::move(fn));
            if (!g_Worker.Thread.joinable()) g_Worker.Thread = std::thread([] { Profiler::SetThreadName("Texture worker"); g_Worker.Loop(); });
        }
        g_Worker.Wake.notify_one();
#endif
    }

    void WaitForBackground() {
        std::unique_lock<std::mutex> lock(g_Worker.Mutex);
        g_Worker.Idle.wait(lock, [] { return g_Worker.Jobs.empty() && g_Worker.Running == 0; });
    }

    size_t BackgroundJobs() {
        std::lock_guard<std::mutex> lock(g_Worker.Mutex);
        return g_Worker.Jobs.size() + g_Worker.Running;
    }

    void SetCacheDir(const std::string& dir) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (dir == g_CacheDir) return;
        g_CacheDir = dir;
        g_Scanned = false;
    }
    const std::string& CacheDir() { return g_CacheDir; }

    uint64_t Hash(const void* data, size_t size, uint64_t h) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; i++) h = (h ^ p[i]) * 1099511628211ull;
        return h;
    }

    std::string HashName(uint64_t hash) {
        char buf[17];
        std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)hash);
        return buf;
    }

    std::vector<std::vector<uint8_t>> BuildMips(const uint8_t* rgba, uint32_t w, uint32_t h, bool srgb) {
        const Tables& t = T();
        std::vector<std::vector<uint8_t>> levels;
        levels.emplace_back(rgba, rgba + size_t(w) * h * 4);
        // Raw pointers in the loops: Debug builds' checked vector access made mip building several times slower
        while (w > 1 || h > 1) {
            const uint32_t w2 = std::max(w / 2, 1u), h2 = std::max(h / 2, 1u);
            std::vector<uint8_t> next(size_t(w2) * h2 * 4);
            const uint8_t* src = levels.back().data();
            uint8_t* dst = next.data();
            for (uint32_t y = 0; y < h2; y++) {
                const uint32_t y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
                for (uint32_t x = 0; x < w2; x++) {
                    const uint32_t x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
                    const uint8_t* s[4] = { src + (size_t(y0) * w + x0) * 4, src + (size_t(y0) * w + x1) * 4,
                                            src + (size_t(y1) * w + x0) * 4, src + (size_t(y1) * w + x1) * 4 };
                    uint8_t* o = dst + (size_t(y) * w2 + x) * 4;
                    for (int c = 0; c < 3; c++) {
                        if (srgb) {
                            const float l = 0.25f * (t.ToLinear[s[0][c]] + t.ToLinear[s[1][c]] + t.ToLinear[s[2][c]] + t.ToLinear[s[3][c]]);
                            o[c] = t.ToSRGB[std::min((int)(l * 4095.0f + 0.5f), 4095)];
                        } else o[c] = (uint8_t)((s[0][c] + s[1][c] + s[2][c] + s[3][c] + 2) / 4);
                    }
                    o[3] = (uint8_t)((s[0][3] + s[1][3] + s[2][3] + s[3][3] + 2) / 4);
                }
            }
            levels.push_back(std::move(next));
            w = w2; h = h2;
        }
        return levels;
    }

    std::vector<uint8_t> EncodeBC7(const uint8_t* rgba, uint32_t w, uint32_t h, bool perceptual, size_t threads) {
        static std::once_flag once;
        std::call_once(once, [] { bc7enc_compress_block_init(); });
        bc7enc_compress_block_params params;
        bc7enc_compress_block_params_init(&params);
        if (!perceptual) bc7enc_compress_block_params_init_linear_weights(&params);
        const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
        std::vector<uint8_t> out(size_t(bw) * bh * 16);
        uint8_t* dst = out.data();
        size_t parts = ParallelParts(bh, 4);
        if (threads > 0) parts = std::min(parts, threads);
        ParallelFor(bh, parts, [&](size_t, size_t begin, size_t end) {
            uint8_t block[64];
            for (size_t by = begin; by < end; by++)
                for (uint32_t bx = 0; bx < bw; bx++) {
                    for (uint32_t py = 0; py < 4; py++)              // edge blocks repeat the last row / column
                        for (uint32_t px = 0; px < 4; px++) {
                            const uint32_t sx = std::min(bx * 4 + px, w - 1), sy = std::min((uint32_t)by * 4 + py, h - 1);
                            std::memcpy(block + (py * 4 + px) * 4, rgba + (size_t(sy) * w + sx) * 4, 4);
                        }
                    bc7enc_compress_block(dst + (by * bw + bx) * 16, block, &params);
                }
        });
        return out;
    }

    namespace {
        // One BC4 block (8 bytes) of one channel of a 4x4 block: the channel's lowest and highest as endpoints in the
        // 8-value mode (e0 > e1), each pixel the nearest of the 8. Then the endpoints moved in by one or two steps if
        // that lowers the error (outliers at both ends are rare in normal maps; this costs little)
        void EncodeBC4(const uint8_t v[16], uint8_t out[8]) {
            uint8_t lo = 255, hi = 0;
            for (int i = 0; i < 16; i++) { lo = std::min(lo, v[i]); hi = std::max(hi, v[i]); }
            auto build = [&](int e0, int e1, uint8_t idx[16]) {
                int pal[8] = { e0, e1 };
                for (int k = 2; k < 8; k++) pal[k] = ((8 - k) * e0 + (k - 1) * e1 + 3) / 7;
                long err = 0;
                for (int i = 0; i < 16; i++) {
                    int best = 0, bestD = 1 << 30;
                    for (int k = 0; k < 8; k++) { const int d = std::abs(pal[k] - v[i]); if (d < bestD) { bestD = d; best = k; } }
                    idx[i] = (uint8_t)best;
                    err += (long)bestD * bestD;
                }
                return err;
            };
            uint8_t idx[16] = {}, tryIdx[16];
            int e0 = hi, e1 = lo;
            if (hi == lo) { out[0] = hi; out[1] = lo; std::memset(out + 2, 0, 6); return; }   // one value: index 0 everywhere
            long best = build(e0, e1, idx);
            for (int a = 0; a <= 2; a++)
                for (int b = 0; b <= 2; b++) {
                    if (!a && !b) continue;
                    const int t0 = hi - a, t1 = lo + b;
                    if (t0 <= t1) continue;
                    const long err = build(t0, t1, tryIdx);
                    if (err < best) { best = err; e0 = t0; e1 = t1; std::memcpy(idx, tryIdx, 16); }
                }
            out[0] = (uint8_t)e0; out[1] = (uint8_t)e1;
            uint64_t bits = 0;
            for (int i = 0; i < 16; i++) bits |= (uint64_t)idx[i] << (3 * i);
            for (int i = 0; i < 6; i++) out[2 + i] = (uint8_t)(bits >> (8 * i));
        }
    }

    std::vector<uint8_t> EncodeBC5(const uint8_t* rgba, uint32_t w, uint32_t h, size_t threads) {
        const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
        std::vector<uint8_t> out(size_t(bw) * bh * 16);
        uint8_t* dst = out.data();
        size_t parts = ParallelParts(bh, 4);
        if (threads > 0) parts = std::min(parts, threads);
        ParallelFor(bh, parts, [&](size_t, size_t begin, size_t end) {
            uint8_t r[16], g[16];
            for (size_t by = begin; by < end; by++)
                for (uint32_t bx = 0; bx < bw; bx++) {
                    for (uint32_t py = 0; py < 4; py++)              // edge blocks repeat the last row / column
                        for (uint32_t px = 0; px < 4; px++) {
                            const uint32_t sx = std::min(bx * 4 + px, w - 1), sy = std::min((uint32_t)by * 4 + py, h - 1);
                            const uint8_t* s = rgba + (size_t(sy) * w + sx) * 4;
                            r[py * 4 + px] = s[0];
                            g[py * 4 + px] = s[1];
                        }
                    uint8_t* b = dst + (by * bw + bx) * 16;
                    EncodeBC4(r, b);
                    EncodeBC4(g, b + 8);
                }
        });
        return out;
    }

    Image Encode(const std::vector<std::vector<uint8_t>>& levels, uint32_t w, uint32_t h, bool srgb, size_t threads, bool bc5) {
        Image img;
        img.Width = w; img.Height = h; img.SRGB = srgb && !bc5; img.BC5 = bc5;
        for (const auto& px : levels) {
            Level l;
            l.Width = w; l.Height = h;
            l.Data = bc5 ? EncodeBC5(px.data(), w, h, threads) : EncodeBC7(px.data(), w, h, srgb, threads);
            img.Levels.push_back(std::move(l));
            w = std::max(w / 2, 1u); h = std::max(h / 2, 1u);
        }
        return img;
    }

    bool Load(const std::string& name, Image& out) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_CacheDir.empty() || !Enabled()) return false;
        Scan();
        if (!g_Entries.count(name)) return false;
        const std::string file = g_CacheDir + name + ".mdbtex";
        std::unique_ptr<std::istream> in;
        if (std::string pre; AssetPrefetch::TakeFile(file, pre)) in = std::make_unique<std::istringstream>(std::move(pre));   // read ahead
        else in = std::make_unique<std::ifstream>(std::filesystem::u8path(file), std::ios::binary);
        std::istream& f = *in;
        char magic[8];
        uint32_t head[5];                                    // format, width, height, levels, srgb
        if (!f.read(magic, 8) || std::memcmp(magic, kMagic, 8) != 0 || !f.read(reinterpret_cast<char*>(head), sizeof(head))) return false;
        if ((head[0] != kFormatBC7 && head[0] != kFormatBC5) || (head[0] == kFormatBC5 && !HasBC5()) || head[1] == 0 || head[2] == 0 || head[3] == 0 || head[3] > 16) return false;
        Image img;
        img.Width = head[1]; img.Height = head[2]; img.SRGB = head[4] != 0;
        img.BC5 = head[0] == kFormatBC5;
        uint32_t w = img.Width, h = img.Height;
        for (uint32_t i = 0; i < head[3]; i++) {
            Level l;
            l.Width = w; l.Height = h;
            const size_t size = size_t((w + 3) / 4) * ((h + 3) / 4) * 16;
            l.Data.resize(size);
            if (!f.read(reinterpret_cast<char*>(l.Data.data()), (std::streamsize)size)) return false;
            img.Levels.push_back(std::move(l));
            w = std::max(w / 2, 1u); h = std::max(h / 2, 1u);
        }
        out = std::move(img);
        in.reset();
        {   // used now: the least recently used go first when the cache is over its limit
            std::error_code ec;
            const auto now = std::filesystem::file_time_type::clock::now();
            std::filesystem::last_write_time(std::filesystem::u8path(file), now, ec);
            if (!ec) g_Info[name].Time = now;
        }
        return true;
    }

    void Save(const std::string& name, const Image& img) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_CacheDir.empty() || !Enabled() || img.Levels.empty()) return;
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::create_directories(fs::u8path(g_CacheDir), ec);
        const fs::path final = fs::u8path(g_CacheDir + name + ".mdbtex");
        const fs::path temp = fs::u8path(g_CacheDir + name + ".tmp");
        {
            std::ofstream f(temp, std::ios::binary | std::ios::trunc);
            if (!f) return;                                  // read-only (a shipped game in Program Files): in memory only
            const uint32_t head[5] = { img.BC5 ? kFormatBC5 : kFormatBC7, img.Width, img.Height, (uint32_t)img.Levels.size(), img.SRGB ? 1u : 0u };
            f.write(kMagic, 8);
            f.write(reinterpret_cast<const char*>(head), sizeof(head));
            for (const Level& l : img.Levels) f.write(reinterpret_cast<const char*>(l.Data.data()), (std::streamsize)l.Data.size());
            if (!f) { f.close(); fs::remove(temp, ec); return; }
        }
        fs::rename(temp, final, ec);
        if (ec) { fs::remove(temp, ec); return; }
        Scan();
        g_Entries.insert(name);
        if (auto it = g_Info.find(name); it != g_Info.end()) g_Bytes -= std::min(g_Bytes, it->second.Size);
        EntryInfo info;
        info.Size = fs::file_size(final, ec);
        info.Time = fs::file_time_type::clock::now();
        g_Info[name] = info;
        g_Bytes += info.Size;
        Prune();
    }

    uint64_t ContentKey(const void* data, size_t size, bool srgb) {
        // Bumped when the encoder or its settings change, so old cache entries are not used
        constexpr uint8_t kEncoderVersion = 1;
        const uint8_t tag[2] = { kEncoderVersion, (uint8_t)(srgb ? 1 : 0) };
        return Hash(tag, 2, Hash(data, size));
    }

    void ContentKeys(const void* data, size_t size, uint64_t& srgbKey, uint64_t& linearKey, uint64_t* normalKey) {
        constexpr uint8_t kEncoderVersion = 1;   // as in ContentKey
        const uint64_t h = Hash(data, size);
        const uint8_t a[2] = { kEncoderVersion, 1 }, b[2] = { kEncoderVersion, 0 };
        srgbKey = Hash(a, 2, h);
        linearKey = Hash(b, 2, h);
        if (normalKey) { const uint8_t n[2] = { kEncoderVersion, 2 }; *normalKey = Hash(n, 2, h); }
    }

    uint64_t NormalKey(const void* data, size_t size) {
        constexpr uint8_t kEncoderVersion = 1;   // as in ContentKey; 2 = used as a normal map (BC5)
        const uint8_t tag[2] = { kEncoderVersion, 2 };
        return Hash(tag, 2, Hash(data, size));
    }

    void SetCacheLimit(uint64_t bytes) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_LimitSet = true;
        g_Limit = bytes;
        Scan();
        Prune();
    }

    CacheStats GetCacheStats() {
        std::lock_guard<std::mutex> lock(g_Mutex);
        Scan();
        CacheStats s;
        s.Entries = g_Entries.size();
        s.Bytes = g_Bytes;
        s.Limit = Limit();
        s.Pruned = g_Pruned;
        return s;
    }

    std::vector<std::string> EntriesFor(const std::string& hashName) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        std::vector<std::string> out;
        if (g_CacheDir.empty()) return out;
        Scan();
        for (auto it = g_Entries.lower_bound(hashName); it != g_Entries.end() && it->compare(0, hashName.size(), hashName) == 0; ++it)
            if (it->size() == hashName.size() || it->compare(hashName.size(), 2, "-a") == 0) out.push_back(*it);
        return out;
    }

    std::string FindAlphaEntry(const std::string& hashName) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_CacheDir.empty() || !Enabled()) return {};
        Scan();
        const std::string prefix = hashName + "-a";
        auto it = g_Entries.lower_bound(prefix);
        if (it != g_Entries.end() && it->compare(0, prefix.size(), prefix) == 0) return *it;
        return {};
    }

    uint32_t CreateTexture(const Image& img) {
        if (img.Levels.empty()) return 0;
        const GLenum format = img.BC5 ? GL_COMPRESSED_RG_RGTC2 : img.SRGB ? GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM : GL_COMPRESSED_RGBA_BPTC_UNORM;
        uint32_t id = 0;
        glCreateTextures(GL_TEXTURE_2D, 1, &id);
        glTextureStorage2D(id, (GLsizei)img.Levels.size(), format, (GLsizei)img.Width, (GLsizei)img.Height);
        for (size_t i = 0; i < img.Levels.size(); i++) {
            const Level& l = img.Levels[i];
            glCompressedTextureSubImage2D(id, (GLint)i, 0, 0, (GLsizei)l.Width, (GLsizei)l.Height, format,
                (GLsizei)l.Data.size(), l.Data.data());
        }
        glTextureParameteri(id, GL_TEXTURE_MAX_LEVEL, (GLint)img.Levels.size() - 1);
        return id;
    }

    size_t ByteSize(const Image& img) {
        size_t s = 0;
        for (const Level& l : img.Levels) s += l.Data.size();
        return s;
    }

} // namespace Engine::TextureCompress
