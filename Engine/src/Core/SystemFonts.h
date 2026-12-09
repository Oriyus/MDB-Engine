#pragma once
// The system's font files where no fixed path names them: Linux and macOS ask fontconfig (fc-match), Windows and the web
// have none here (Windows uses C:/Windows/Fonts, the web EngineAssets/Fonts).
#include <cstdio>
#include <string>

namespace Engine {
    // The file fontconfig picks for a pattern ("sans-serif", "sans-serif:bold", "monospace", ":lang=ja", ":lang=ko:bold"),
    // "" if there is none or no fontconfig. fc-match always answers something, so a pattern asking for a language is
    // checked: the font returned must support it (fc-match's own fallback may not).
    inline std::string SystemFont(const std::string& pattern) {
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
        (void)pattern;
        return {};
#else
        const size_t lang = pattern.find(":lang=");
        std::string format = "%{file}";
        if (lang != std::string::npos) format += "\\n%{lang}";
        FILE* p = popen(("fc-match -f '" + format + "' '" + pattern + "' 2>/dev/null").c_str(), "r");
        if (!p) return {};
        std::string out;
        char buf[1024];
        while (size_t n = std::fread(buf, 1, sizeof buf, p)) out.append(buf, n);
        pclose(p);
        if (lang == std::string::npos) return out;
        const size_t nl = out.find('\n');
        if (nl == std::string::npos) return {};
        std::string code = pattern.substr(lang + 6);
        code = code.substr(0, code.find(':'));
        const std::string langs = "|" + out.substr(nl + 1) + "|";
        if (langs.find("|" + code + "|") == std::string::npos) return {};      // the language isn't covered
        return out.substr(0, nl);
#endif
    }
}
