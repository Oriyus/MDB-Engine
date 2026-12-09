#pragma once
#include <cstdlib>
#include <string>

namespace Engine {

    // An environment variable ("" when unset), without MSVC's deprecation warning for getenv
    inline std::string GetEnv(const char* name) {
#ifdef _MSC_VER
        char* value = nullptr;
        size_t len = 0;
        std::string out;
        if (_dupenv_s(&value, &len, name) == 0 && value) out = value;
        std::free(value);
        return out;
#else
        const char* v = std::getenv(name);
        return v ? std::string(v) : std::string();
#endif
    }

    // The folder for the user's own data (settings, saves, crash reports, recent projects), '/' separators, no trailing
    // slash: %APPDATA% on Windows, $XDG_DATA_HOME else ~/.local/share on Linux / macOS ("" when none can be found)
    inline std::string UserDataDir() {
#ifdef _WIN32
        std::string dir = GetEnv("APPDATA");
#else
        std::string dir = GetEnv("XDG_DATA_HOME");
        if (dir.empty()) {
            const std::string home = GetEnv("HOME");
            if (!home.empty()) dir = home + "/.local/share";
        }
#endif
        for (char& c : dir) if (c == '\\') c = '/';
        while (!dir.empty() && dir.back() == '/') dir.pop_back();
        return dir;
    }

} // namespace Engine
