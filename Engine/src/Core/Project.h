#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Engine {

    // A game project: a folder holding project.json and Assets/ (Scenes, Scripts, Models...). The editor opens
    // one project at a time; Game.exe plays one (a packaged game has project.json next to the exe).
    // The engine's own files (shaders, Scripts/Lib) live apart, in the engine asset folder (EngineAssets/).
    //
    // project.json (every field optional):
    //   { "title": "My Game", "scene": "main.json", "width": 1280, "height": 720, "fullscreen": false,
    //     "vsync": true, "exclude": ["Scripts/*_test.lua"], "include": ["Dialogues/*"], "allAssets": false, "webTextures": true,
    //     "fonts": { "regular": "Fonts/x-Regular.ttf", "bold": "Fonts/x-Bold.ttf", "cjk": "Fonts/NotoSansJP.ttf" } }
    // "language": the string tables' default language (Assets/Localization/<code>.json; Runtime/Localization), else "en".
    // "fonts": the game UI's two fonts (files under Assets; Runtime/GameUI LoadGameFonts), else the engine's own;
    // "cjk": the font for the Chinese / Japanese / Korean characters the texts use (else Windows' own; the web has none).
    // "scene" is the start scene (in Assets/Scenes). "exclude" lists files under Assets that Build Game
    // leaves out ('*' matches anything, including '/'). Build Game ships only the assets the game uses (found by
    // following references from project.json and the files every game reads: Editor/src/AssetReferences
    // FindUsedAssets); "include" lists files to ship anyway (assets a script finds by a name it builds at run time),
    // and "allAssets": true ships everything under Assets.
    // "webTextures": false leaves the compressed textures (BC7, Library/TextureCache) out of web builds: a smaller
    // download (they add about 1.3 bytes a pixel, roughly half that once a host gzips them) for four times the GPU
    // memory and slower loading in browsers that have BC7.
    // "loadingScreen": what covers the game while a level change waits for its files or a save loads (GameSession
    // LoadingScreenAlpha, drawn by Runtime/GameUI DrawLoadingScreen in both apps):
    //   { "enabled": true, "image": "Textures/x.png" (cover-fitted; "" = the colour), "color": [r, g, b] (sRGB 0..1),
    //     "text": "Loading" ({@key} localized), "bar": true, "delay": 0.25 (s a level change waits before it shows;
    //     a load shows it at once), "minTime": 0 (s it stays up at least), "fade": 0.3 (s to fade out) }
    struct LoadingScreen {
        bool Enabled = true;
        std::string Image;
        float Color[3] = { 0.04f, 0.045f, 0.055f };
        std::string Text = "Loading";
        bool Bar = true;
        float Delay = 0.25f, MinTime = 0.0f, Fade = 0.3f;
    };

    // "online": Steam and the other online services (Runtime/Online), written only when not default:
    //   { "steam": false (try Steam in the Game), "appId": 0, "steamDll": "" (steam_api64.dll to ship: a path from the
    //     project folder; Build Game copies it next to the exe; "" = Steam/steam_api64.dll in the project if there is one),
    //     "restartViaSteam": false, "appIdFile": false (Build Game writes steam_appid.txt: development builds only),
    //     "cloudSaves": true (save slots go to the cloud when there is one), "pauseOnOverlay": true, "toasts": true }
    struct OnlineOptions {
        bool Steam = false;
        uint32_t AppId = 0;
        std::string SteamDll;
        bool RestartViaSteam = false, AppIdFile = false;
        bool CloudSaves = true, PauseOnOverlay = true, Toasts = true;
    };

    // A packaging profile (project.json "profiles": { "<name>": { ... } }): a variant of the game Build Game can make
    // (a demo, a store build): its exclude / include patterns added to the project's, its own title / start scene, and
    // which DLC folders (<project>/DLC/<name>) ship with it (all, none, or a list)
    struct BuildProfile {
        std::string Name;
        std::string Title, Scene;              // "" = the project's
        std::vector<std::string> Exclude, Include;
        bool AllDlc = true;                    // "dlc": true (default) / false / [names]
        std::vector<std::string> Dlc;          // with AllDlc false: these only
    };

    struct Project {
        std::string Root;                      // absolute, '/' separators, ending in '/'
        std::string Title = "MDB Game";
        std::string Scene = "main.json";
        uint32_t Width = 1280, Height = 720;
        bool Fullscreen = false, VSync = true;
        std::string Renderer = "opengl";       // the default graphics API of the Game: "opengl" or "vulkan" (players may change it)
        std::vector<std::string> Exclude;
        std::vector<std::string> Include;      // shipped even if nothing seems to use them (same patterns)
        bool AllAssets = false;                // ship every asset, used or not
        bool WebTextures = true;               // web builds pack the BC7 texture cache
        std::string FontRegular, FontBold, FontCjk;     // under Assets ("" = the engine's fonts)
        std::string FontRtl;                            // Arabic / Hebrew (fonts.rtl; "" = Windows' own, none on the web)
        std::string Language;                  // the default language of the string tables ("" = "en"; Runtime/Localization)
        LoadingScreen Loading;
        OnlineOptions Online;
        // DLC and mods (Core/Mounts): a built game always mounts <game>/DLC/*; with Mods it also mounts <game>/Mods/*
        // and %APPDATA%/<title>/Mods/* (players' mods)
        bool Mods = false;
        std::vector<BuildProfile> Profiles;
        std::string Profile;                   // in a built game: the profile it was made with ("" = none)
        const BuildProfile* FindProfile(const std::string& name) const;
        // This project as the profile makes it (exclude / include added, title / scene replaced, Profile set);
        // false for an unknown name
        bool WithProfile(const std::string& name, Project& out) const;

        std::string AssetDir() const { return Root + "Assets/"; }
        std::string File() const { return Root + "project.json"; }

        static bool IsProject(const std::string& folder);    // has a project.json
        // Reads <folder>/project.json (a missing file is an error; a malformed one too)
        static bool Load(const std::string& folder, Project& out, std::string* error = nullptr);
        bool Save(std::string* error = nullptr) const;
        // A new project: the folder (made if needed, must not hold a project already), project.json,
        // Assets with the usual subfolders, and a .gitignore for Build/
        static bool Create(const std::string& folder, const std::string& title, Project& out, std::string* error = nullptr);

        // True if `path` (relative to Assets, '/' separators) matches any Exclude pattern
        bool IsExcluded(const std::string& path) const;
        bool IsIncluded(const std::string& path) const;     // matches an Include pattern
        static bool Matches(const std::string& path, const std::string& pattern);
        // The folder as Root expects it: absolute, '/' separators, a trailing '/'
        static std::string Normalize(const std::string& folder);
        // A path as UTF-8 with '/' separators (C++20's u8string is a different type from std::string)
        static std::string PathString(const std::filesystem::path& p) { auto s = p.generic_u8string(); return std::string(s.begin(), s.end()); }
    };

} // namespace Engine
