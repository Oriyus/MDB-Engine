#include "Runtime/TextShaping.h"
#include <algorithm>

namespace Engine::TextShaping {

    std::u32string Decode(const std::string& s) {
        std::u32string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size();) {
            const unsigned char c = (unsigned char)s[i++];
            int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            char32_t cp = extra == 3 ? (c & 0x07) : extra == 2 ? (c & 0x0F) : extra == 1 ? (c & 0x1F) : c;
            while (extra-- > 0 && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) cp = (cp << 6) | ((unsigned char)s[i++] & 0x3F);
            out.push_back(cp);
        }
        return out;
    }

    std::string Encode(const std::u32string& cps) {
        std::string out;
        out.reserve(cps.size() * 2);
        for (char32_t c : cps) {
            if (c < 0x80) out += (char)c;
            else if (c < 0x800) { out += (char)(0xC0 | (c >> 6)); out += (char)(0x80 | (c & 0x3F)); }
            else if (c < 0x10000) { out += (char)(0xE0 | (c >> 12)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
            else { out += (char)(0xF0 | (c >> 18)); out += (char)(0x80 | ((c >> 12) & 0x3F)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
        }
        return out;
    }

    namespace {
        bool IsRtlCp(char32_t c) {
            return (c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF);
        }

        // ---------------------------------------------------------------- Arabic joining
        // Presentation forms: isolated, final, initial, medial (0 = none); dual = joins on both sides
        struct Forms { char32_t Letter; char32_t Iso, Fin, Ini, Med; };
        const Forms kForms[] = {
            { 0x0621, 0xFE80, 0, 0, 0 },
            { 0x0622, 0xFE81, 0xFE82, 0, 0 }, { 0x0623, 0xFE83, 0xFE84, 0, 0 }, { 0x0624, 0xFE85, 0xFE86, 0, 0 },
            { 0x0625, 0xFE87, 0xFE88, 0, 0 }, { 0x0626, 0xFE89, 0xFE8A, 0xFE8B, 0xFE8C }, { 0x0627, 0xFE8D, 0xFE8E, 0, 0 },
            { 0x0628, 0xFE8F, 0xFE90, 0xFE91, 0xFE92 }, { 0x0629, 0xFE93, 0xFE94, 0, 0 },
            { 0x062A, 0xFE95, 0xFE96, 0xFE97, 0xFE98 }, { 0x062B, 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C },
            { 0x062C, 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0 }, { 0x062D, 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4 },
            { 0x062E, 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8 }, { 0x062F, 0xFEA9, 0xFEAA, 0, 0 }, { 0x0630, 0xFEAB, 0xFEAC, 0, 0 },
            { 0x0631, 0xFEAD, 0xFEAE, 0, 0 }, { 0x0632, 0xFEAF, 0xFEB0, 0, 0 },
            { 0x0633, 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4 }, { 0x0634, 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8 },
            { 0x0635, 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC }, { 0x0636, 0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0 },
            { 0x0637, 0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4 }, { 0x0638, 0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8 },
            { 0x0639, 0xFEC9, 0xFECA, 0xFECB, 0xFECC }, { 0x063A, 0xFECD, 0xFECE, 0xFECF, 0xFED0 },
            { 0x0640, 0x0640, 0x0640, 0x0640, 0x0640 },                       // tatweel: joins both ways, one shape
            { 0x0641, 0xFED1, 0xFED2, 0xFED3, 0xFED4 }, { 0x0642, 0xFED5, 0xFED6, 0xFED7, 0xFED8 },
            { 0x0643, 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC }, { 0x0644, 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0 },
            { 0x0645, 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4 }, { 0x0646, 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8 },
            { 0x0647, 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC }, { 0x0648, 0xFEED, 0xFEEE, 0, 0 }, { 0x0649, 0xFEEF, 0xFEF0, 0, 0 },
            { 0x064A, 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4 },
            { 0x0671, 0xFB50, 0xFB51, 0, 0 },                                   // alef wasla
            { 0x067E, 0xFB56, 0xFB57, 0xFB58, 0xFB59 }, { 0x0686, 0xFB7A, 0xFB7B, 0xFB7C, 0xFB7D },   // Persian pe, che
            { 0x0698, 0xFB8A, 0xFB8B, 0, 0 },                                   // jeh
            { 0x06A9, 0xFB8E, 0xFB8F, 0xFB90, 0xFB91 }, { 0x06AF, 0xFB92, 0xFB93, 0xFB94, 0xFB95 },   // keheh, gaf
            { 0x06BA, 0xFB9E, 0xFB9F, 0, 0 },                                   // noon ghunna (Urdu)
            { 0x06BE, 0xFBAA, 0xFBAB, 0xFBAC, 0xFBAD },                         // heh doachashmee (Urdu)
            { 0x06C1, 0xFBA6, 0xFBA7, 0xFBA8, 0xFBA9 },                         // heh goal (Urdu)
            { 0x06CC, 0xFBFC, 0xFBFD, 0xFBFE, 0xFBFF },                         // Farsi yeh
            { 0x06D2, 0xFBAE, 0xFBAF, 0, 0 },                                   // yeh barree (Urdu)
        };
        const Forms* FormsOf(char32_t c) {
            if (c < 0x0621 || c > 0x06D2) return nullptr;
            for (const Forms& f : kForms) if (f.Letter == c) return &f;
            return nullptr;
        }
        bool Transparent(char32_t c) {    // marks drawn over / under letters: skipped when looking for a neighbour
            return (c >= 0x0610 && c <= 0x061A) || (c >= 0x064B && c <= 0x065F) || c == 0x0670 ||
                   (c >= 0x06D6 && c <= 0x06DC) || (c >= 0x06DF && c <= 0x06E4) || c == 0x06E7 || c == 0x06E8 ||
                   (c >= 0x06EA && c <= 0x06ED);
        }
        bool JoinsForward(const Forms* f) { return f && f->Ini != 0; }   // has initial / medial forms
    }

    bool HasRtl(const std::string& s) {
        for (size_t i = 0; i < s.size(); i++) {
            const unsigned char c = (unsigned char)s[i];
            if (c >= 0xD6 && c <= 0xDF) return true;                                        // U+0580..07FF
            if (c == 0xE0 && i + 1 < s.size() && (unsigned char)s[i + 1] >= 0xA0 && (unsigned char)s[i + 1] <= 0xA3) return true;   // U+0800..08FF
            if (c == 0xEF && i + 1 < s.size()) {
                const unsigned char d = (unsigned char)s[i + 1];
                if (d >= 0xAC && d <= 0xBB) return true;                                    // U+FB00..FEFF
            }
        }
        return false;
    }

    std::string ShapeArabic(const std::string& utf8, std::vector<int>* source) {
        bool any = false;
        for (unsigned char c : utf8) if (c == 0xD8 || c == 0xD9 || c == 0xDA || c == 0xDB) { any = true; break; }
        if (!any) {
            if (source) { const size_t n = Decode(utf8).size(); source->resize(n); for (size_t i = 0; i < n; i++) (*source)[i] = (int)i; }
            return utf8;
        }
        const std::u32string in = Decode(utf8);
        std::u32string out;
        std::vector<int> src;                                // per output code point: its input code point
        out.reserve(in.size());
        const int n = (int)in.size();
        auto prevLetter = [&](int i) -> const Forms* {       // the letter before i (marks skipped), if it joins forward
            for (int k = i - 1; k >= 0; k--) {
                if (Transparent(in[k])) continue;
                return FormsOf(in[k]);
            }
            return nullptr;
        };
        auto nextIndex = [&](int i) -> int {
            for (int k = i + 1; k < n; k++) if (!Transparent(in[k])) return k;
            return -1;
        };
        for (int i = 0; i < n; i++) {
            const char32_t c = in[i];
            const Forms* f = FormsOf(c);
            if (!f) { out.push_back(c); src.push_back(i); continue; }
            const bool fromPrev = JoinsForward(prevLetter(i));
            const int ni = nextIndex(i);
            // lam + alef (madda, hamza above / below, plain): one ligature
            if (c == 0x0644 && ni >= 0) {
                const char32_t a = in[ni];
                char32_t lig = a == 0x0622 ? 0xFEF5 : a == 0x0623 ? 0xFEF7 : a == 0x0625 ? 0xFEF9 : a == 0x0627 ? 0xFEFB : 0;
                if (lig) {
                    out.push_back(fromPrev ? lig + 1 : lig);
                    src.push_back(i);                                       // (the alef has no glyph of its own)
                    for (int k = i + 1; k < ni; k++) { out.push_back(in[k]); src.push_back(k); }   // marks between them
                    i = ni;
                    continue;
                }
            }
            const bool toNext = JoinsForward(f) && ni >= 0 && FormsOf(in[ni]) != nullptr;
            char32_t form = f->Iso;
            if (fromPrev && toNext) form = f->Med;
            else if (fromPrev) form = f->Fin ? f->Fin : f->Iso;
            else if (toNext) form = f->Ini;
            out.push_back(form ? form : c);
            src.push_back(i);
        }
        if (source) *source = std::move(src);
        return Encode(out);
    }

    // ---------------------------------------------------------------- bidirectional ordering
    namespace {
        enum T : uint8_t { L, R, AL, EN, AN, ES, ET, CS, NSM, WS, ON };
        T TypeOf(char32_t c) {
            if (c < 0x80) {
                if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return L;
                if (c >= '0' && c <= '9') return EN;
                if (c == '+' || c == '-') return ES;
                if (c == '#' || c == '$' || c == '%') return ET;
                if (c == ',' || c == '.' || c == ':' || c == '/') return CS;
                if (c == ' ' || c == '\t') return WS;
                return ON;
            }
            if (c == 0x00A0) return CS;
            if (c == 0x00B0 || c == 0x00A2 || c == 0x00A3 || c == 0x00A5 || c == 0x20AC || (c >= 0x20A0 && c <= 0x20CF) || c == 0x2030 || c == 0x066A) return ET;
            if (c >= 0x0590 && c <= 0x05FF) return (c >= 0x0591 && c <= 0x05C7 && c != 0x05BE && c != 0x05C0 && c != 0x05C3 && c != 0x05C6) ? NSM : R;
            if (c >= 0xFB1D && c <= 0xFB4F) return R;
            if (c >= 0x0600 && c <= 0x08FF) {
                if (c >= 0x0660 && c <= 0x0669) return AN;
                if (c == 0x066B || c == 0x066C) return AN;
                if (c >= 0x06F0 && c <= 0x06F9) return EN;
                if (c == 0x060C) return CS;
                if (Transparent(c)) return NSM;
                return AL;
            }
            if ((c >= 0xFB50 && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFE)) return AL;
            if ((c >= 0x2000 && c <= 0x200A) || c == 0x3000) return WS;
            if ((c >= 0x2010 && c <= 0x2BFF) || (c >= 0x00A1 && c <= 0x00BF) || c == 0x00D7 || c == 0x00F7 ||
                (c >= 0x3001 && c <= 0x3003) || (c >= 0xFF01 && c <= 0xFF0F)) return ON;
            if (c >= 0x0300 && c <= 0x036F) return NSM;
            return L;    // other scripts: Latin, Greek, Cyrillic, CJK...
        }
        char32_t Mirror(char32_t c) {
            switch (c) {
            case '(': return ')'; case ')': return '(';
            case '[': return ']'; case ']': return '[';
            case '{': return '}'; case '}': return '{';
            case '<': return '>'; case '>': return '<';
            case 0x00AB: return 0x00BB; case 0x00BB: return 0x00AB;
            case 0x2039: return 0x203A; case 0x203A: return 0x2039;
            default: return c;
            }
        }
        bool IsStrongRtl(T t) { return t == R || t == AL; }
    }

    Direction FirstStrong(const std::string& utf8) {
        for (char32_t c : Decode(utf8)) {
            const T t = TypeOf(c);
            if (t == L) return Direction::LeftToRight;
            if (IsStrongRtl(t)) return Direction::RightToLeft;
        }
        return Direction::Neutral;
    }

    std::string VisualLine(const std::string& utf8, Direction paragraph, std::vector<int>* order, std::vector<int>* levels) {
        const std::u32string in = Decode(utf8);
        const int n = (int)in.size();
        if (order) { order->resize(n); for (int i = 0; i < n; i++) (*order)[i] = i; }
        if (levels) levels->assign(n, 0);
        if (paragraph == Direction::Neutral) paragraph = FirstStrong(utf8);
        const bool rtl = paragraph == Direction::RightToLeft;
        if (!rtl && !HasRtl(utf8)) return utf8;
        const T base = rtl ? R : L;

        std::vector<T> t(n);
        for (int i = 0; i < n; i++) t[i] = TypeOf(in[i]);
        // W1: marks take the type before them
        for (int i = 0; i < n; i++) if (t[i] == NSM) t[i] = i > 0 ? t[i - 1] : base;
        // W2: European digits after Arabic letters are Arabic numbers; W3: AL -> R
        T last = base;
        for (int i = 0; i < n; i++) {
            if (t[i] == L || t[i] == R || t[i] == AL) last = t[i];
            else if (t[i] == EN && last == AL) t[i] = AN;
        }
        for (T& x : t) if (x == AL) x = R;
        // W4: one separator between two numbers of a kind joins them
        for (int i = 1; i + 1 < n; i++) {
            if (t[i] == ES && t[i - 1] == EN && t[i + 1] == EN) t[i] = EN;
            else if (t[i] == CS && t[i - 1] == t[i + 1] && (t[i - 1] == EN || t[i - 1] == AN)) t[i] = t[i - 1];
        }
        // W5: terminators next to European numbers are part of them
        for (int i = 0; i < n; i++) {
            if (t[i] != ET) continue;
            int j = i;
            while (j < n && t[j] == ET) j++;
            const bool en = (i > 0 && t[i - 1] == EN) || (j < n && t[j] == EN);
            for (int k = i; k < j; k++) t[k] = en ? EN : ON;
            i = j - 1;
        }
        // W6: other separators / terminators are neutral; W7: European numbers in left-to-right text are L
        for (T& x : t) if (x == ES || x == ET || x == CS) x = ON;
        last = base;
        for (int i = 0; i < n; i++) {
            if (t[i] == L || t[i] == R) last = t[i];
            else if (t[i] == EN && last == L) t[i] = L;
        }
        // N1 / N2: a run of neutrals between two of the same direction (numbers count as R) takes it, else the paragraph's
        auto dirOf = [&](T x) -> T { return x == L ? L : (x == R || x == EN || x == AN) ? R : ON; };
        for (int i = 0; i < n; i++) {
            if (t[i] != WS && t[i] != ON) continue;
            int j = i;
            while (j < n && (t[j] == WS || t[j] == ON)) j++;
            const T before = i > 0 ? dirOf(t[i - 1]) : base;
            const T after = j < n ? dirOf(t[j]) : base;
            const T d = before == after ? before : base;
            for (int k = i; k < j; k++) t[k] = d;
            i = j - 1;
        }
        // Levels (I1 / I2), trailing white space at the paragraph's level (L1)
        std::vector<int> level(n);
        const int b = rtl ? 1 : 0;
        for (int i = 0; i < n; i++) {
            if (!rtl) level[i] = t[i] == L ? 0 : t[i] == R ? 1 : 2;
            else level[i] = t[i] == R ? 1 : 2;
        }
        for (int i = n - 1; i >= 0 && (in[i] == ' ' || in[i] == '\t'); i--) level[i] = b;
        // L2: from the highest level down to the lowest odd one, reverse every run at that level or higher
        std::vector<int> idx(n);
        for (int i = 0; i < n; i++) idx[i] = i;
        int maxLevel = 0, minOdd = 99;
        for (int l : level) { maxLevel = std::max(maxLevel, l); if (l & 1) minOdd = std::min(minOdd, l); }
        if (minOdd == 99) minOdd = maxLevel + 1;
        for (int lv = maxLevel; lv >= std::max(minOdd, 1); lv--) {
            for (int i = 0; i < n; i++) {
                if (level[idx[i]] < lv) continue;
                int j = i;
                while (j < n && level[idx[j]] >= lv) j++;
                std::reverse(idx.begin() + i, idx.begin() + j);
                i = j;
            }
        }
        // L4: mirrored brackets in right-to-left runs
        std::u32string out(n, 0);
        for (int i = 0; i < n; i++) {
            const int k = idx[i];
            out[i] = (level[k] & 1) ? Mirror(in[k]) : in[k];
        }
        if (order) *order = idx;
        if (levels) *levels = level;
        return Encode(out);
    }

    std::string Visual(const std::string& utf8, Direction paragraph) {
        if (!HasRtl(utf8) && paragraph != Direction::RightToLeft) return utf8;
        const std::string shaped = ShapeArabic(utf8);
        std::string out;
        size_t start = 0;
        while (true) {
            const size_t nl = shaped.find('\n', start);
            const std::string line = shaped.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
            // each paragraph (line) finds its own direction unless one is given
            out += VisualLine(line, paragraph);
            if (nl == std::string::npos) break;
            out += '\n';
            start = nl + 1;
        }
        return out;
    }

    bool IsRtlLanguage(const std::string& code) {
        std::string c = code.substr(0, code.find_first_of("-_"));
        for (char& ch : c) ch = (char)std::tolower((unsigned char)ch);
        static const char* k[] = { "ar", "he", "iw", "fa", "ur", "ps", "yi", "dv", "ug", "ckb", "sd", "syr" };
        for (const char* x : k) if (c == x) return true;
        return false;
    }

} // namespace Engine::TextShaping
