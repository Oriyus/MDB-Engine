#include "Runtime/Localization.h"
#include "Core/Mounts.h"
#include "Core/Log.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace Engine {

    namespace fs = std::filesystem;

    namespace {
        int64_t StampOf(const fs::path& p) {
            std::error_code ec;
            const auto t = fs::last_write_time(p, ec);
            return ec ? 0 : (int64_t)t.time_since_epoch().count();
        }
        // A sum of the tables' times and names: changes when a file is added, removed or written
        int64_t FolderStamp(const std::string& dir) {
            int64_t s = 0;
            std::error_code ec;
            for (auto it = fs::directory_iterator(fs::u8path(dir), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
                if (it->path().extension() != ".json") continue;
                s += StampOf(it->path()) ^ (int64_t)std::hash<std::string>()(it->path().filename().string());
            }
            return s;
        }
        bool KeyChar(char c) { return std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == ':'; }
    }

    std::string Localization::SystemLocale() {
#if defined(_WIN32)
        wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
        const int n = GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH);
        std::string out;
        for (int i = 0; i + 1 < n; i++) out += (char)(name[i] < 128 ? name[i] : '?');
        return out;
#elif defined(__EMSCRIPTEN__)
        char buf[64] = {};
        EM_ASM({ var s = (typeof navigator !== "undefined" && navigator.language) || ""; for (var i = 0; i < s.length && i < 63; i++) HEAPU8[$0 + i] = s.charCodeAt(i) & 127; }, buf);   // ASCII locale names
        return buf;
#else
        return std::string();
#endif
    }

    Localization& Localization::Get() {
        static Localization instance;
        return instance;
    }

    bool Localization::ReadTable(const std::string& path, Table& out) const {
        std::ifstream f(fs::u8path(path), std::ios::binary);
        if (!f) return false;
        nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (j.is_discarded() || !j.is_object()) { ENGINE_WARN("Localization: {} isn't valid JSON", path); return false; }
        out.Name = j.value("name", std::string());
        out.Strings.clear();
        out.Plurals.clear();
        if (j.contains("strings") && j["strings"].is_object())
            for (auto& [k, v] : j["strings"].items()) {
                if (v.is_string()) out.Strings[k] = v.get<std::string>();
                else if (v.is_object()) {                    // plural forms by category
                    auto& forms = out.Plurals[k];
                    for (auto& [cat, text] : v.items())
                        if (text.is_string()) forms[cat] = text.get<std::string>();
                    if (forms.empty()) { out.Plurals.erase(k); continue; }
                    out.Strings[k] = forms.count("other") ? forms["other"] : forms.begin()->second;
                }
            }
        return true;
    }

    void Localization::Load(const std::string& assetDir) {
        m_AssetDir = assetDir;
        m_MountRevision = Mounts::Revision();
        m_Tables.clear();
        m_Default = "en";
        {
            std::ifstream pf(fs::u8path(assetDir + "../project.json"), std::ios::binary);
            nlohmann::json pj = pf ? nlohmann::json::parse(pf, nullptr, false) : nlohmann::json();
            if (pj.is_object() && pj.contains("language") && pj["language"].is_string()) m_Default = pj["language"].get<std::string>();
        }
        const std::string dir = assetDir + "Localization/";
        std::error_code ec;
        for (auto it = fs::directory_iterator(fs::u8path(dir), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            if (it->path().extension() != ".json") continue;
            Table t;
            const auto s = it->path().stem().u8string();
            const std::string code(s.begin(), s.end());
            if (!ReadTable(dir + code + ".json", t)) continue;
            if (t.Name.empty()) t.Name = code;
            t.Stamp = StampOf(it->path());
            m_Tables[code] = std::move(t);
        }
        // DLC / mods: their Localization/<code>.json add keys (and languages), theirs winning
        {
            std::vector<Mounts::Mount> mounts = Mounts::List();
            ec.clear();
            for (auto mt = mounts.rbegin(); mt != mounts.rend(); ++mt) {   // lowest first, so higher ones overwrite
                const std::string mdir = mt->Folder + "Localization/";
                for (auto it = fs::directory_iterator(fs::u8path(mdir), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
                    if (it->path().extension() != ".json") continue;
                    Table extra;
                    const auto s = it->path().stem().u8string();
                    const std::string code(s.begin(), s.end());
                    if (!ReadTable(mdir + code + ".json", extra)) continue;
                    Table& into = m_Tables[code];
                    if (into.Name.empty()) into.Name = extra.Name.empty() ? code : extra.Name;
                    for (auto& [k, v] : extra.Strings) into.Strings[k] = v;
                    for (auto& [k, v] : extra.Plurals) into.Plurals[k] = v;
                }
                ec.clear();
            }
        }
        m_FolderStamp = FolderStamp(dir);
        m_AssetPaths.clear();
        if (!m_Tables.count(m_Language)) m_Language = m_Tables.count(m_Default) || m_Tables.empty() ? m_Default : m_Tables.begin()->first;
        m_Revision++;
    }

    void Localization::Refresh() {
        if (m_AssetDir.empty()) return;
        if (FolderStamp(m_AssetDir + "Localization/") == m_FolderStamp && m_MountRevision == Mounts::Revision()) return;
        Load(m_AssetDir);
        ENGINE_INFO("Localization: string tables re-read ({} languages)", m_Tables.size());
    }

    bool Localization::SetLanguage(const std::string& code) {
        if (!m_Tables.count(code)) return false;
        if (code != m_Language) { m_Language = code; m_Revision++; m_AssetPaths.clear(); }
        return true;
    }

    std::vector<std::pair<std::string, std::string>> Localization::Languages() const {
        std::vector<std::pair<std::string, std::string>> out;
        for (const auto& [code, t] : m_Tables) out.push_back({ code, t.Name });
        std::sort(out.begin(), out.end());
        return out;
    }

    std::string Localization::Match(const std::string& locale) const {
        if (locale.empty()) return std::string();
        std::string l = locale;
        std::replace(l.begin(), l.end(), '_', '-');
        if (m_Tables.count(l)) return l;
        const std::string lang = l.substr(0, l.find('-'));
        if (m_Tables.count(lang)) return lang;
        for (const auto& [code, t] : m_Tables)       // "pt" asked, "pt-BR" there
            if (code.rfind(lang + "-", 0) == 0) return code;
        return std::string();
    }

    const std::string* Localization::Find(const std::string& key) const {
        for (const std::string* code : { &m_Language, &m_Default }) {
            auto t = m_Tables.find(*code);
            if (t == m_Tables.end()) continue;
            auto s = t->second.Strings.find(key);
            if (s != t->second.Strings.end()) return &s->second;
        }
        return nullptr;
    }

    const std::string* Localization::FindPlural(const std::string& key, double n) const {
        for (const std::string* code : { &m_Language, &m_Default }) {
            auto t = m_Tables.find(*code);
            if (t == m_Tables.end()) continue;
            auto p = t->second.Plurals.find(key);
            if (p != t->second.Plurals.end()) {
                auto f = p->second.find(PluralCategory(*code, n));
                if (f == p->second.end()) f = p->second.find("other");
                return f != p->second.end() ? &f->second : &p->second.begin()->second;
            }
            auto s = t->second.Strings.find(key);
            if (s != t->second.Strings.end()) return &s->second;
        }
        return nullptr;
    }

    bool Localization::IsPlural(const std::string& key) const {
        for (const std::string* code : { &m_Language, &m_Default }) {
            auto t = m_Tables.find(*code);
            if (t == m_Tables.end()) continue;
            if (t->second.Plurals.count(key)) return true;
            if (t->second.Strings.count(key)) return false;
        }
        return false;
    }

    // CLDR plural rules (cardinal) for the common languages; others: "one" for exactly 1, else "other"
    const char* Localization::PluralCategory(const std::string& language, double n) {
        std::string lang = language.substr(0, language.find_first_of("-_"));
        for (char& c : lang) c = (char)std::tolower((unsigned char)c);
        const double an = std::fabs(n);
        const bool integer = an == std::floor(an) && an < 1e15;
        const long long i = (long long)std::floor(std::min(an, 1e15));
        const long long m10 = i % 10, m100 = i % 100;
        auto in = [&lang](std::initializer_list<const char*> set) {
            for (const char* s : set) if (lang == s) return true;
            return false;
        };
        if (in({ "ja", "zh", "ko", "vi", "th", "id", "ms", "lo", "my" })) return "other";
        if (in({ "fr", "pt" })) return i <= 1 ? "one" : "other";                  // 0 and 1 (and 1.5) are singular
        const bool few = m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14);
        if (in({ "ru", "uk", "be" })) {
            if (!integer) return "other";
            if (m10 == 1 && m100 != 11) return "one";
            return few ? "few" : "many";
        }
        if (in({ "sr", "hr", "bs", "sh" })) {
            if (!integer) return "other";
            if (m10 == 1 && m100 != 11) return "one";
            return few ? "few" : "other";
        }
        if (lang == "pl") {
            if (!integer) return "other";
            if (i == 1) return "one";
            return few ? "few" : "many";
        }
        if (in({ "cs", "sk" })) {
            if (!integer) return "many";
            if (i == 1) return "one";
            return i >= 2 && i <= 4 ? "few" : "other";
        }
        if (lang == "ar") {
            if (!integer) return "other";
            if (i == 0) return "zero";
            if (i == 1) return "one";
            if (i == 2) return "two";
            if (m100 >= 3 && m100 <= 10) return "few";
            if (m100 >= 11) return "many";
            return "other";
        }
        return integer && i == 1 ? "one" : "other";
    }

    std::string Localization::AssetPath(const std::string& path) const {
        if (m_AssetDir.empty() || path.empty()) return path;
        const std::string cacheKey = m_Language + "|" + std::to_string(Mounts::Revision()) + "|" + path;
        if (auto c = m_AssetPaths.find(cacheKey); c != m_AssetPaths.end()) return c->second;
        std::string out = path;
        for (const std::string* code : { &m_Language, &m_Default }) {
            const std::string candidate = "Localization/" + *code + "/" + path;
            std::error_code ec;
            if (fs::is_regular_file(fs::u8path(Mounts::File(m_AssetDir, candidate)), ec)) { out = candidate; break; }
        }
        return m_AssetPaths[cacheKey] = out;
    }

    std::string Localization::Text(const std::string& key, const std::string& fallback) const {
        const std::string* s = Find(key);
        return s ? *s : fallback;
    }

    std::string Localization::Expand(const std::string& text) const {
        if (!NeedsExpand(text)) return text;
        std::string out;
        out.reserve(text.size() + 16);
        size_t i = 0;
        while (i < text.size()) {
            const size_t at = text.find("{@", i);
            if (at == std::string::npos) { out.append(text, i, std::string::npos); break; }
            size_t end = at + 2;
            while (end < text.size() && KeyChar(text[end])) end++;
            if (end >= text.size() || text[end] != '}' || end == at + 2) {   // not a key: keep the text as it is
                out.append(text, i, at + 2 - i);
                i = at + 2;
                continue;
            }
            out.append(text, i, at - i);
            const std::string key = text.substr(at + 2, end - at - 2);
            const std::string* s = Find(key);
            out += s ? *s : key;
            i = end + 1;
        }
        return out;
    }

    std::string Localization::Format(const std::string& text, const std::unordered_map<std::string, std::string>& vars) {
        if (vars.empty() || text.find('{') == std::string::npos) return text;
        std::string out;
        size_t i = 0;
        while (i < text.size()) {
            const size_t at = text.find('{', i);
            if (at == std::string::npos) { out.append(text, i, std::string::npos); break; }
            const size_t end = text.find('}', at);
            if (end == std::string::npos) { out.append(text, i, std::string::npos); break; }
            out.append(text, i, at - i);
            auto v = vars.find(text.substr(at + 1, end - at - 1));
            if (v != vars.end()) out += v->second;
            else out.append(text, at, end - at + 1);
            i = end + 1;
        }
        return out;
    }

} // namespace Engine
