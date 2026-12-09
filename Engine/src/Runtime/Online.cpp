#include "Runtime/Online.h"
#include "Core/Log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <dlfcn.h>
#include <cstdlib>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

// Steam runs wherever its library can be loaded: the desktop (Windows: steam_api64.dll; Linux: libsteam_api.so;
// macOS: libsteam_api.dylib), not the web
#ifndef __EMSCRIPTEN__
#define MDB_STEAM 1
#endif

namespace Engine::Online {

    namespace {
        using json = nlohmann::json;
        namespace fs = std::filesystem;

        fs::path U8(const std::string& s) { return fs::u8path(s); }
        std::string Utf8(const fs::path& p) { auto s = p.generic_u8string(); return std::string(s.begin(), s.end()); }

        int64_t NowUnix() {
            return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        }
        // File times <-> Unix seconds without clock_cast (not in every standard library): through the clocks' "now"
        int64_t FileUnix(fs::file_time_type t) {
            const auto sys = t - fs::file_time_type::clock::now() + std::chrono::system_clock::now();
            return std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
        }
        fs::file_time_type UnixFile(int64_t s) {
            const auto sys = std::chrono::system_clock::time_point(std::chrono::seconds(s));
            return std::chrono::time_point_cast<fs::file_time_type::duration>(sys - std::chrono::system_clock::now() + fs::file_time_type::clock::now());
        }

        bool ReadFile(const fs::path& p, std::string& out) {
            std::ifstream f(p, std::ios::binary);
            if (!f) return false;
            std::ostringstream ss;
            ss << f.rdbuf();
            out = ss.str();
            return true;
        }
        bool WriteFileAtomic(const fs::path& p, const std::string& bytes) {
            std::error_code ec;
            if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
            const fs::path tmp = p.string() + ".tmp";
            {
                std::ofstream f(tmp, std::ios::binary);
                if (!f) return false;
                f.write(bytes.data(), (std::streamsize)bytes.size());
                if (!f) return false;
            }
            fs::rename(tmp, p, ec);
            if (ec) { fs::remove(tmp, ec); return false; }
            return true;
        }

        // A cloud file name: relative, '/' separators, no "..", no drive or root, printable
        bool ValidCloudName(const std::string& n) {
            if (n.empty() || n.size() > 255 || n[0] == '/' || n.find('\\') != std::string::npos || n.find(':') != std::string::npos) return false;
            if (n.find("..") != std::string::npos) return false;
            for (unsigned char c : n) if (c < 32) return false;
            return true;
        }

        // ---------------------------------------------------------------- Steam (flat C API, loaded at run time)
#ifdef MDB_STEAM
        struct CallbackMsg { int32_t User; int Callback; uint8_t* Param; int ParamSize; };

        // The library, the platform's way
#ifdef _WIN32
        using LibHandle = HMODULE;
        constexpr const char* kSteamLib = "steam_api64.dll";
        LibHandle LibOpen(const fs::path& p) { return LoadLibraryW(p.wstring().c_str()); }
        void* LibSym(LibHandle h, const char* name) { return reinterpret_cast<void*>(GetProcAddress(h, name)); }
        void LibClose(LibHandle h) { FreeLibrary(h); }
        void SetEnv(const char* name, const std::string& v) { _putenv_s(name, v.c_str()); }
        fs::path ExeFolder() {
            wchar_t exe[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            return fs::path(exe).parent_path();
        }
#else
        using LibHandle = void*;
#ifdef __APPLE__
        constexpr const char* kSteamLib = "libsteam_api.dylib";
#else
        constexpr const char* kSteamLib = "libsteam_api.so";
#endif
        LibHandle LibOpen(const fs::path& p) { return dlopen(p.string().c_str(), RTLD_NOW | RTLD_LOCAL); }
        void* LibSym(LibHandle h, const char* name) { return dlsym(h, name); }
        void LibClose(LibHandle h) { dlclose(h); }
        void SetEnv(const char* name, const std::string& v) { setenv(name, v.c_str(), 1); }
        fs::path ExeFolder() {
            std::error_code ec;
#ifdef __APPLE__
            char buf[4096];
            uint32_t size = sizeof buf;
            return _NSGetExecutablePath(buf, &size) == 0 ? fs::path(buf).parent_path() : fs::current_path(ec);
#else
            return fs::read_symlink("/proc/self/exe", ec).parent_path();
#endif
        }
#endif

        struct SteamApi {
            LibHandle Dll = nullptr;
            bool Running = false;
            int32_t Pipe = 0;
            void* UserStats = nullptr; void* Storage = nullptr; void* Friends = nullptr;
            void* Utils = nullptr; void* User = nullptr; void* Apps = nullptr;

            bool (*RestartAppIfNecessary)(uint32_t) = nullptr;
            int (*InitFlat)(char*) = nullptr;
            bool (*InitSafe)() = nullptr;
            bool (*InitPlain)() = nullptr;
            void (*ShutdownFn)() = nullptr;
            void (*DispatchInit)() = nullptr;
            int32_t (*GetPipe)() = nullptr;
            void (*RunFrame)(int32_t) = nullptr;
            bool (*NextCallback)(int32_t, CallbackMsg*) = nullptr;
            void (*FreeLast)(int32_t) = nullptr;

            bool (*GetAchievement)(void*, const char*, bool*) = nullptr;
            bool (*GetAchievementTime)(void*, const char*, bool*, uint32_t*) = nullptr;
            bool (*SetAchievement)(void*, const char*) = nullptr;
            bool (*ClearAchievement)(void*, const char*) = nullptr;
            bool (*StoreStats)(void*) = nullptr;
            bool (*GetStatInt)(void*, const char*, int32_t*) = nullptr;
            bool (*SetStatInt)(void*, const char*, int32_t) = nullptr;
            bool (*GetStatFloat)(void*, const char*, float*) = nullptr;
            bool (*SetStatFloat)(void*, const char*, float) = nullptr;
            bool (*IndicateProgress)(void*, const char*, uint32_t, uint32_t) = nullptr;
            uint32_t (*NumAchievements)(void*) = nullptr;
            const char* (*AchievementName)(void*, uint32_t) = nullptr;
            const char* (*AchievementAttr)(void*, const char*, const char*) = nullptr;
            bool (*ResetAllStats)(void*, bool) = nullptr;
            bool (*RequestCurrentStats)(void*) = nullptr;   // SDKs before 1.61 (stats arrive by themselves after)

            bool (*FileWrite)(void*, const char*, const void*, int32_t) = nullptr;
            int32_t (*FileRead)(void*, const char*, void*, int32_t) = nullptr;
            bool (*FileDelete)(void*, const char*) = nullptr;
            bool (*FileExists)(void*, const char*) = nullptr;
            int32_t (*FileSize)(void*, const char*) = nullptr;
            int64_t (*FileTime)(void*, const char*) = nullptr;
            int32_t (*FileCount)(void*) = nullptr;
            const char* (*FileNameAndSize)(void*, int, int32_t*) = nullptr;
            bool (*CloudForAccount)(void*) = nullptr;
            bool (*CloudForApp)(void*) = nullptr;

            void (*ActivateOverlay)(void*, const char*) = nullptr;
            void (*OverlayWebPage)(void*, const char*, int) = nullptr;
            void (*OverlayStore)(void*, uint32_t, int) = nullptr;
            const char* (*PersonaName)(void*) = nullptr;
            bool (*SetPresence)(void*, const char*, const char*) = nullptr;
            void (*ClearPresence)(void*) = nullptr;
            bool (*OverlayEnabledFn)(void*) = nullptr;
            uint32_t (*GetAppId)(void*) = nullptr;
            uint64_t (*SteamId)(void*) = nullptr;
            bool (*DlcInstalledFn)(void*, uint32_t) = nullptr;
            const char* (*GameLanguage)(void*) = nullptr;

            template <class F> bool Get(F& f, const char* name) {
                f = reinterpret_cast<F>(LibSym(Dll, name));
                return f != nullptr;
            }
            // The first interface version the DLL has (newest first)
            void* Interface(std::initializer_list<const char*> names) {
                for (const char* n : names) {
                    void* (*fn)() = nullptr;
                    if (Get(fn, n)) if (void* p = fn()) return p;
                }
                return nullptr;
            }
        };
#endif

        struct State {
            Options Opt;
            std::string BackendName = "off";
            std::string SteamErr;
            bool UsingSteam = false;
#ifdef MDB_STEAM
            SteamApi S;
#endif
            std::vector<AchievementDef> Defs;
            std::vector<StatDef> Stats;
            bool HasDefsFile = false;
            fs::file_time_type DefsTime{};
            float DefsCheck = 0.0f;

            json Local = json::object();      // { achievements: { id: time }, stats: { id: value } }
            bool LocalDirty = false;
            float LocalSaveIn = 0.0f;
            bool StatsDirty = false;          // Steam: StoreStats owed
            float StoreWait = 0.0f;           // seconds until the next StoreStats may go

            bool Overlay = false;
            bool SimOverlay = false;
            json Presence = json::object();
            std::set<uint32_t> SimDlc;
            std::set<std::string> Warned;
            bool CloudSavesOn = true;

            std::vector<Event> Events;
            std::vector<Toast> Toasts;
        };
        State g;

        void Push(const std::string& name, json data) {
            if (g.Events.size() < 256) g.Events.push_back({ name, std::move(data) });
        }
        void WarnOnce(const std::string& key, const std::string& text) {
            if (g.Warned.insert(key).second) ENGINE_WARN("{}", text);
        }

        fs::path LocalFile() { return U8(g.Opt.LocalDir) / "online.json"; }
        fs::path CloudRoot() { return U8(g.Opt.LocalDir) / "Cloud"; }

        void LoadLocal() {
            g.Local = json::object();
            std::string text;
            if (!g.Opt.LocalDir.empty() && ReadFile(LocalFile(), text)) {
                try { g.Local = json::parse(text); }
                catch (const std::exception& e) { ENGINE_WARN("Online: {} is malformed ({}); starting afresh", Utf8(LocalFile()), e.what()); }
            }
            if (!g.Local.is_object()) g.Local = json::object();
            if (!g.Local.contains("achievements") || !g.Local["achievements"].is_object()) g.Local["achievements"] = json::object();
            if (!g.Local.contains("stats") || !g.Local["stats"].is_object()) g.Local["stats"] = json::object();
        }
        void SaveLocal() {
            g.LocalDirty = false;
            if (g.Opt.LocalDir.empty()) return;
            if (!WriteFileAtomic(LocalFile(), g.Local.dump(1))) ENGINE_WARN("Online: could not write {}", Utf8(LocalFile()));
        }
        void MarkLocal() { g.LocalDirty = true; g.LocalSaveIn = 0.5f; }

        const AchievementDef* FindDef(const std::string& id) {
            for (const auto& d : g.Defs) if (d.Id == id) return &d;
            return nullptr;
        }
        const StatDef* FindStat(const std::string& id) {
            for (const auto& s : g.Stats) if (s.Id == id) return &s;
            return nullptr;
        }

        void AddToast(const std::string& title, const std::string& text, const std::string& detail, const std::string& icon) {
            if (!g.Opt.Toasts || g.UsingSteam) return;   // Steam draws its own
            if (g.Toasts.size() >= 6) g.Toasts.erase(g.Toasts.begin());
            Toast t;
            t.Title = title; t.Text = text; t.Detail = detail; t.Icon = icon;
            g.Toasts.push_back(std::move(t));
        }

#ifdef MDB_STEAM
        // ---- Steam start-up
        bool StartSteam() {
            SteamApi& s = g.S;
            // MDB_STEAM_DLL, else the one next to the exe (a built game), else the project's (Options::Dll)
            const fs::path exeDir = ExeFolder();
            std::error_code ec;
            fs::path path = exeDir / kSteamLib;
            if (!fs::exists(path, ec) && !g.Opt.Dll.empty()) path = U8(g.Opt.Dll);
            if (const char* e = std::getenv("MDB_STEAM_DLL"); e && *e)
                path = std::string(e) == "fake" ? exeDir / "FakeSteam" / kSteamLib : U8(e);
            if (!fs::exists(path, ec)) { g.SteamErr = "no " + Utf8(path); return false; }
            s.Dll = LibOpen(path);
            if (!s.Dll) { g.SteamErr = "could not load " + Utf8(path); return false; }
            s.Get(s.RestartAppIfNecessary, "SteamAPI_RestartAppIfNecessary");
            s.Get(s.InitFlat, "SteamAPI_InitFlat");
            s.Get(s.InitSafe, "SteamAPI_InitSafe");
            s.Get(s.InitPlain, "SteamAPI_Init");
            const bool core = s.Get(s.ShutdownFn, "SteamAPI_Shutdown") && s.Get(s.DispatchInit, "SteamAPI_ManualDispatch_Init") &&
                s.Get(s.GetPipe, "SteamAPI_GetHSteamPipe") && s.Get(s.RunFrame, "SteamAPI_ManualDispatch_RunFrame") &&
                s.Get(s.NextCallback, "SteamAPI_ManualDispatch_GetNextCallback") && s.Get(s.FreeLast, "SteamAPI_ManualDispatch_FreeLastCallback");
            if (!core || !(s.InitFlat || s.InitSafe || s.InitPlain)) {
                g.SteamErr = Utf8(path) + " is too old (no flat API / manual dispatch: Steamworks SDK 1.48 or newer)";
                LibClose(s.Dll); s.Dll = nullptr;
                return false;
            }
            if (g.Opt.SetAppIdEnv && g.Opt.AppId) {
                const std::string id = std::to_string(g.Opt.AppId);
                SetEnv("SteamAppId", id);
                SetEnv("SteamGameId", id);
            }
            if (g.Opt.RestartViaSteam && g.Opt.AppId && s.RestartAppIfNecessary && s.RestartAppIfNecessary(g.Opt.AppId)) {
                g.SteamErr = "restarting through Steam";
                return false;
            }
            bool ok;
            if (s.InitFlat) {
                char msg[1024] = {};
                const int r = s.InitFlat(msg);
                ok = r == 0;
                if (!ok) g.SteamErr = std::string("SteamAPI_InitFlat failed (") + std::to_string(r) + "): " + msg;
            }
            else {
                ok = s.InitSafe ? s.InitSafe() : s.InitPlain();
                if (!ok) g.SteamErr = "SteamAPI_Init failed (is Steam running? is the app id known: steam_appid.txt or online.appIdFile?)";
            }
            if (!ok) { LibClose(s.Dll); s.Dll = nullptr; return false; }
            s.DispatchInit();
            s.Pipe = s.GetPipe();
            s.UserStats = s.Interface({ "SteamAPI_SteamUserStats_v013", "SteamAPI_SteamUserStats_v012", "SteamAPI_SteamUserStats_v011" });
            s.Storage = s.Interface({ "SteamAPI_SteamRemoteStorage_v016", "SteamAPI_SteamRemoteStorage_v014" });
            s.Friends = s.Interface({ "SteamAPI_SteamFriends_v018", "SteamAPI_SteamFriends_v017" });
            s.Utils = s.Interface({ "SteamAPI_SteamUtils_v010", "SteamAPI_SteamUtils_v009" });
            s.User = s.Interface({ "SteamAPI_SteamUser_v023", "SteamAPI_SteamUser_v021", "SteamAPI_SteamUser_v020" });
            s.Apps = s.Interface({ "SteamAPI_SteamApps_v008" });
            s.Get(s.GetAchievement, "SteamAPI_ISteamUserStats_GetAchievement");
            s.Get(s.GetAchievementTime, "SteamAPI_ISteamUserStats_GetAchievementAndUnlockTime");
            s.Get(s.SetAchievement, "SteamAPI_ISteamUserStats_SetAchievement");
            s.Get(s.ClearAchievement, "SteamAPI_ISteamUserStats_ClearAchievement");
            s.Get(s.StoreStats, "SteamAPI_ISteamUserStats_StoreStats");
            s.Get(s.GetStatInt, "SteamAPI_ISteamUserStats_GetStatInt32");
            s.Get(s.SetStatInt, "SteamAPI_ISteamUserStats_SetStatInt32");
            s.Get(s.GetStatFloat, "SteamAPI_ISteamUserStats_GetStatFloat");
            s.Get(s.SetStatFloat, "SteamAPI_ISteamUserStats_SetStatFloat");
            s.Get(s.IndicateProgress, "SteamAPI_ISteamUserStats_IndicateAchievementProgress");
            s.Get(s.NumAchievements, "SteamAPI_ISteamUserStats_GetNumAchievements");
            s.Get(s.AchievementName, "SteamAPI_ISteamUserStats_GetAchievementName");
            s.Get(s.AchievementAttr, "SteamAPI_ISteamUserStats_GetAchievementDisplayAttribute");
            s.Get(s.ResetAllStats, "SteamAPI_ISteamUserStats_ResetAllStats");
            s.Get(s.RequestCurrentStats, "SteamAPI_ISteamUserStats_RequestCurrentStats");
            s.Get(s.FileWrite, "SteamAPI_ISteamRemoteStorage_FileWrite");
            s.Get(s.FileRead, "SteamAPI_ISteamRemoteStorage_FileRead");
            s.Get(s.FileDelete, "SteamAPI_ISteamRemoteStorage_FileDelete");
            s.Get(s.FileExists, "SteamAPI_ISteamRemoteStorage_FileExists");
            s.Get(s.FileSize, "SteamAPI_ISteamRemoteStorage_GetFileSize");
            s.Get(s.FileTime, "SteamAPI_ISteamRemoteStorage_GetFileTimestamp");
            s.Get(s.FileCount, "SteamAPI_ISteamRemoteStorage_GetFileCount");
            s.Get(s.FileNameAndSize, "SteamAPI_ISteamRemoteStorage_GetFileNameAndSize");
            s.Get(s.CloudForAccount, "SteamAPI_ISteamRemoteStorage_IsCloudEnabledForAccount");
            s.Get(s.CloudForApp, "SteamAPI_ISteamRemoteStorage_IsCloudEnabledForApp");
            s.Get(s.ActivateOverlay, "SteamAPI_ISteamFriends_ActivateGameOverlay");
            s.Get(s.OverlayWebPage, "SteamAPI_ISteamFriends_ActivateGameOverlayToWebPage");
            s.Get(s.OverlayStore, "SteamAPI_ISteamFriends_ActivateGameOverlayToStore");
            s.Get(s.PersonaName, "SteamAPI_ISteamFriends_GetPersonaName");
            s.Get(s.SetPresence, "SteamAPI_ISteamFriends_SetRichPresence");
            s.Get(s.ClearPresence, "SteamAPI_ISteamFriends_ClearRichPresence");
            s.Get(s.OverlayEnabledFn, "SteamAPI_ISteamUtils_IsOverlayEnabled");
            s.Get(s.GetAppId, "SteamAPI_ISteamUtils_GetAppID");
            s.Get(s.SteamId, "SteamAPI_ISteamUser_GetSteamID");
            s.Get(s.DlcInstalledFn, "SteamAPI_ISteamApps_BIsDlcInstalled");
            s.Get(s.GameLanguage, "SteamAPI_ISteamApps_GetCurrentGameLanguage");
            if (s.RequestCurrentStats && s.UserStats) s.RequestCurrentStats(s.UserStats);
            s.Running = true;
            return true;
        }

        void SteamCallbacks() {
            SteamApi& s = g.S;
            s.RunFrame(s.Pipe);
            CallbackMsg msg{};
            int guard = 0;
            while (guard++ < 256 && s.NextCallback(s.Pipe, &msg)) {
                if (msg.Callback == 331 && msg.Param && msg.ParamSize >= 1) {   // GameOverlayActivated_t: uint8 m_bActive first
                    g.Overlay = msg.Param[0] != 0;
                    Push("overlay_changed", { { "active", g.Overlay } });
                }
                else if (msg.Callback == 1102 && msg.Param && msg.ParamSize >= 12) {   // UserStatsStored_t { uint64 game; EResult }
                    int32_t result = 0;
                    std::memcpy(&result, msg.Param + 8, 4);
                    if (result != 1) ENGINE_WARN("Online: Steam didn't store the stats (EResult {})", result);
                }
                s.FreeLast(s.Pipe);
            }
        }
        bool SteamStats() { return g.UsingSteam && g.S.UserStats; }
        bool SteamCloud() { return g.UsingSteam && g.S.Storage && g.S.FileWrite; }
#else
        bool SteamStats() { return false; }
        bool SteamCloud() { return false; }
#endif

        // Linked achievements: every one whose stat this is and whose target the value reaches
        void CheckLinked(const std::string& stat, double value) {
            for (const auto& d : g.Defs)
                if (d.Stat == stat && d.Target > 0.0 && value >= d.Target && !IsUnlocked(d.Id)) Unlock(d.Id);
        }
    } // namespace

    // ---------------------------------------------------------------- life
    InitResult Init(const Options& options) {
        if (g.BackendName != "off") Shutdown();
        g.Opt = options;
        g.SteamErr.clear();
        g.UsingSteam = false;
        g.Overlay = g.SimOverlay = false;
        g.Presence = json::object();
        g.Events.clear();
        g.Toasts.clear();
        g.Warned.clear();
        LoadLocal();
        ReloadDefinitions();
#ifdef MDB_STEAM
        g.S = SteamApi();
        if (options.Steam) {
            if (StartSteam()) {
                g.UsingSteam = true;
                g.BackendName = "steam";
                ENGINE_INFO("Online: Steam is running (app {}, player {})", AppId(), UserName());
                return InitResult::Steam;
            }
            if (g.SteamErr == "restarting through Steam") {
                ENGINE_INFO("Online: started outside Steam; Steam starts the game again");
                g.BackendName = "off";
                return InitResult::Restart;
            }
            ENGINE_WARN("Online: Steam isn't available ({}); using the local backend", g.SteamErr);
        }
#else
        if (options.Steam) g.SteamErr = "Steam needs the Windows build";
#endif
        g.BackendName = "local";
        return InitResult::Local;
    }

    void Shutdown() {
        if (g.BackendName == "off") return;
        if (g.LocalDirty) SaveLocal();
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Running) {
            if (g.StatsDirty && g.S.StoreStats && g.S.UserStats) g.S.StoreStats(g.S.UserStats);
            g.S.ShutdownFn();
            g.S.Running = false;   // the DLL stays loaded: the overlay may still hold hooks into it
        }
#endif
        g.UsingSteam = false;
        g.StatsDirty = false;
        g.BackendName = "local";   // calls after Shutdown keep working locally
    }

    void Update(float dt) {
        if (g.BackendName == "off") return;
        if ((g.DefsCheck -= dt) <= 0.0f) {          // the definitions file edited while running (the editor)
            g.DefsCheck = 2.0f;
            std::error_code ec;
            const fs::path p = U8(g.Opt.AssetDir) / "Data" / "achievements.json";
            const bool has = !g.Opt.AssetDir.empty() && fs::exists(p, ec);
            if (has != g.HasDefsFile || (has && fs::last_write_time(p, ec) != g.DefsTime)) ReloadDefinitions();
        }
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Running) {
            SteamCallbacks();
            g.StoreWait -= dt;
            if (g.StatsDirty && g.StoreWait <= 0.0f && g.S.StoreStats && g.S.UserStats) {
                g.S.StoreStats(g.S.UserStats);
                g.StatsDirty = false;
                g.StoreWait = 1.0f;
            }
        }
#endif
        if (!g.UsingSteam && g.SimOverlay != g.Overlay) {
            g.Overlay = g.SimOverlay;
            Push("overlay_changed", { { "active", g.Overlay } });
        }
        if (g.LocalDirty && (g.LocalSaveIn -= dt) <= 0.0f) SaveLocal();
        for (auto& t : g.Toasts) t.Age += dt;
        g.Toasts.erase(std::remove_if(g.Toasts.begin(), g.Toasts.end(), [](const Toast& t) { return t.Age >= t.Duration; }), g.Toasts.end());
    }

    const char* Backend() { return g.BackendName.c_str(); }
    const std::string& SteamError() { return g.SteamErr; }
    uint32_t AppId() {
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Utils && g.S.GetAppId) return g.S.GetAppId(g.S.Utils);
#endif
        return g.Opt.AppId;
    }

    // ---------------------------------------------------------------- definitions
    void ReloadDefinitions() {
        g.Defs.clear();
        g.Stats.clear();
        g.HasDefsFile = false;
        if (g.Opt.AssetDir.empty()) return;
        const fs::path p = U8(g.Opt.AssetDir) / "Data" / "achievements.json";
        std::string text;
        std::error_code ec;
        if (!ReadFile(p, text)) return;
        g.HasDefsFile = true;
        g.DefsTime = fs::last_write_time(p, ec);
        try {
            const json j = json::parse(text);
            if (j.contains("achievements") && j["achievements"].is_array())
                for (const auto& a : j["achievements"]) {
                    if (!a.is_object() || !a.contains("id")) continue;
                    AchievementDef d;
                    d.Id = a.value("id", std::string());
                    d.Name = a.value("name", d.Id);
                    d.Description = a.value("description", std::string());
                    d.Icon = a.value("icon", std::string());
                    d.Hidden = a.value("hidden", false);
                    d.Stat = a.value("stat", std::string());
                    d.Target = a.value("target", 0.0);
                    if (!d.Id.empty()) g.Defs.push_back(std::move(d));
                }
            if (j.contains("stats") && j["stats"].is_array())
                for (const auto& s : j["stats"]) {
                    if (!s.is_object() || !s.contains("id")) continue;
                    StatDef d;
                    d.Id = s.value("id", std::string());
                    d.Float = s.value("type", std::string("int")) == "float";
                    d.Default = s.value("default", 0.0);
                    d.Min = s.value("min", d.Min);
                    d.Max = s.value("max", d.Max);
                    if (!d.Id.empty()) g.Stats.push_back(std::move(d));
                }
        }
        catch (const std::exception& e) { ENGINE_ERROR("Online: Data/achievements.json is malformed: {}", e.what()); }
    }
    const std::vector<AchievementDef>& AchievementDefs() { return g.Defs; }
    const std::vector<StatDef>& StatDefs() { return g.Stats; }

    std::vector<Achievement> Achievements() {
        std::vector<Achievement> out;
        auto fill = [](Achievement& a) {
            a.Unlocked = IsUnlocked(a.Def.Id);
#ifdef MDB_STEAM
            if (a.Unlocked && SteamStats() && g.S.GetAchievementTime) {
                bool got = false; uint32_t t = 0;
                if (g.S.GetAchievementTime(g.S.UserStats, a.Def.Id.c_str(), &got, &t)) a.Time = t;
            }
#endif
            if (!g.UsingSteam && a.Unlocked) a.Time = g.Local["achievements"].value(a.Def.Id, (int64_t)0);
            double v = 0.0;
            if (!a.Def.Stat.empty() && a.Def.Target > 0.0 && GetStat(a.Def.Stat, v)) a.Progress = std::clamp(v / a.Def.Target, 0.0, 1.0);
        };
        for (const auto& d : g.Defs) { Achievement a; a.Def = d; fill(a); out.push_back(std::move(a)); }
#ifdef MDB_STEAM
        if (SteamStats() && g.S.NumAchievements && g.S.AchievementName) {   // Steam's that the file doesn't list
            const uint32_t n = g.S.NumAchievements(g.S.UserStats);
            for (uint32_t i = 0; i < n; i++) {
                const char* got = g.S.AchievementName(g.S.UserStats, i);
                if (!got) continue;
                const std::string name = got;
                if (FindDef(name)) continue;
                Achievement a;
                a.Def.Id = name;
                if (g.S.AchievementAttr) {
                    auto attr = [&](const char* key) { const char* v = g.S.AchievementAttr(g.S.UserStats, name.c_str(), key); return std::string(v ? v : ""); };
                    const std::string dn = attr("name");   // copied at once: the next call may reuse the buffer
                    a.Def.Name = dn.empty() ? name : dn;
                    a.Def.Description = attr("desc");
                    a.Def.Hidden = attr("hidden") == "1";
                }
                fill(a);
                out.push_back(std::move(a));
            }
        }
#endif
        return out;
    }

    // ---------------------------------------------------------------- achievements
    bool Unlock(const std::string& id) {
        if (g.BackendName == "off" || id.empty()) return false;
        const AchievementDef* def = FindDef(id);
        const std::string name = def ? def->Name : id;
#ifdef MDB_STEAM
        if (SteamStats()) {
            bool was = false;
            if (g.S.GetAchievement) g.S.GetAchievement(g.S.UserStats, id.c_str(), &was);
            if (!g.S.SetAchievement || !g.S.SetAchievement(g.S.UserStats, id.c_str())) {
                WarnOnce("ach:" + id, "Online: Steam doesn't know the achievement '" + id + "' (or its stats aren't in yet)");
                return false;
            }
            g.StatsDirty = true;
            g.StoreWait = 0.0f;           // an unlock shows at once
            if (!was) Push("achievement_unlocked", { { "id", id }, { "name", name } });
            return true;
        }
#endif
        if (g.HasDefsFile && !def) {
            WarnOnce("ach:" + id, "Online: '" + id + "' isn't in Data/achievements.json");
            return false;
        }
        json& a = g.Local["achievements"];
        if (a.contains(id)) return true;
        a[id] = NowUnix();
        MarkLocal();
        Push("achievement_unlocked", { { "id", id }, { "name", name } });
        AddToast("Achievement unlocked", name, def ? def->Description : "", def ? def->Icon : "");
        ENGINE_INFO("Online: achievement '{}' unlocked", id);
        return true;
    }

    bool Clear(const std::string& id) {
#ifdef MDB_STEAM
        if (SteamStats()) {
            if (!g.S.ClearAchievement || !g.S.ClearAchievement(g.S.UserStats, id.c_str())) return false;
            g.StatsDirty = true;
            return true;
        }
#endif
        if (g.BackendName == "off" || (g.HasDefsFile && !FindDef(id))) return false;
        if (g.Local["achievements"].erase(id)) MarkLocal();
        return true;
    }

    bool IsUnlocked(const std::string& id) {
#ifdef MDB_STEAM
        if (SteamStats()) {
            bool got = false;
            return g.S.GetAchievement && g.S.GetAchievement(g.S.UserStats, id.c_str(), &got) && got;
        }
#endif
        return g.Local["achievements"].contains(id);
    }

    bool IndicateProgress(const std::string& id, uint32_t current, uint32_t max) {
        if (max == 0) return false;
        const AchievementDef* def = FindDef(id);
#ifdef MDB_STEAM
        if (SteamStats()) return g.S.IndicateProgress && g.S.IndicateProgress(g.S.UserStats, id.c_str(), current, max);
#endif
        if (g.BackendName == "off" || (g.HasDefsFile && !def) || IsUnlocked(id)) return false;
        Push("achievement_progress", { { "id", id }, { "current", current }, { "max", max } });
        AddToast("Achievement progress", def ? def->Name : id, std::to_string(current) + " / " + std::to_string(max), def ? def->Icon : "");
        return true;
    }

    bool GetStat(const std::string& id, double& out) {
        const StatDef* def = FindStat(id);
#ifdef MDB_STEAM
        if (SteamStats()) {
            if (def && def->Float) { float f = 0; if (g.S.GetStatFloat && g.S.GetStatFloat(g.S.UserStats, id.c_str(), &f)) { out = f; return true; } return false; }
            int32_t i = 0;
            if (g.S.GetStatInt && g.S.GetStatInt(g.S.UserStats, id.c_str(), &i)) { out = i; return true; }
            float f = 0;                    // not an int stat: maybe a float one the file doesn't list
            if (!def && g.S.GetStatFloat && g.S.GetStatFloat(g.S.UserStats, id.c_str(), &f)) { out = f; return true; }
            return false;
        }
#endif
        const json& s = g.Local["stats"];
        if (s.contains(id) && s[id].is_number()) { out = s[id].get<double>(); return true; }
        if (def) { out = def->Default; return true; }
        return false;
    }

    bool SetStat(const std::string& id, double value) {
        if (g.BackendName == "off" || id.empty() || !std::isfinite(value)) return false;
        const StatDef* def = FindStat(id);
        if (def) {
            value = std::clamp(value, def->Min, def->Max);
            if (!def->Float) value = std::round(value);
        }
#ifdef MDB_STEAM
        if (SteamStats()) {
            bool ok;
            if (def && def->Float) ok = g.S.SetStatFloat && g.S.SetStatFloat(g.S.UserStats, id.c_str(), (float)value);
            else {
                ok = g.S.SetStatInt && g.S.SetStatInt(g.S.UserStats, id.c_str(), (int32_t)std::clamp(std::round(value), -2147483648.0, 2147483647.0));
                if (!ok && !def && g.S.SetStatFloat) ok = g.S.SetStatFloat(g.S.UserStats, id.c_str(), (float)value);
            }
            if (!ok) { WarnOnce("stat:" + id, "Online: Steam doesn't know the stat '" + id + "'"); return false; }
            g.StatsDirty = true;
            CheckLinked(id, value);
            return true;
        }
#endif
        if (!g.Stats.empty() && !def) {
            WarnOnce("stat:" + id, "Online: '" + id + "' isn't a stat in Data/achievements.json");
            return false;
        }
        json& s = g.Local["stats"];
        if (!s.contains(id) || s[id] != json(value)) { s[id] = value; MarkLocal(); }
        CheckLinked(id, value);
        return true;
    }

    bool StoreStats() {
#ifdef MDB_STEAM
        if (SteamStats()) {
            g.StatsDirty = false;
            g.StoreWait = 1.0f;
            return g.S.StoreStats && g.S.StoreStats(g.S.UserStats);
        }
#endif
        if (g.BackendName == "off") return false;
        SaveLocal();
        return true;
    }

    bool ResetAll(bool achievementsToo) {
#ifdef MDB_STEAM
        if (SteamStats()) {
            if (!g.S.ResetAllStats || !g.S.ResetAllStats(g.S.UserStats, achievementsToo)) return false;
            g.StatsDirty = true;
            return true;
        }
#endif
        if (g.BackendName == "off") return false;
        g.Local["stats"] = json::object();
        if (achievementsToo) g.Local["achievements"] = json::object();
        SaveLocal();
        return true;
    }

    // ---------------------------------------------------------------- cloud
    bool CloudAvailable() {
#ifdef MDB_STEAM
        if (g.UsingSteam) {
            if (!SteamCloud()) return false;
            const bool acc = !g.S.CloudForAccount || g.S.CloudForAccount(g.S.Storage);
            const bool app = !g.S.CloudForApp || g.S.CloudForApp(g.S.Storage);
            return acc && app;
        }
#endif
        return g.BackendName != "off" && g.Opt.LocalCloud && !g.Opt.LocalDir.empty();
    }

    bool CloudWrite(const std::string& name, const std::string& bytes) {
        if (!ValidCloudName(name) || !CloudAvailable()) return false;
#ifdef MDB_STEAM
        if (g.UsingSteam) return bytes.size() < 0x7fffffff && g.S.FileWrite(g.S.Storage, name.c_str(), bytes.data(), (int32_t)bytes.size());
#endif
        return WriteFileAtomic(CloudRoot() / U8(name), bytes);
    }

    bool CloudRead(const std::string& name, std::string& bytes) {
        if (!ValidCloudName(name) || !CloudAvailable()) return false;
#ifdef MDB_STEAM
        if (g.UsingSteam) {
            if (!g.S.FileExists || !g.S.FileExists(g.S.Storage, name.c_str()) || !g.S.FileSize || !g.S.FileRead) return false;
            const int32_t n = g.S.FileSize(g.S.Storage, name.c_str());
            if (n < 0) return false;
            bytes.resize((size_t)n);
            return n == 0 || g.S.FileRead(g.S.Storage, name.c_str(), bytes.data(), n) == n;
        }
#endif
        return ReadFile(CloudRoot() / U8(name), bytes);
    }

    bool CloudDelete(const std::string& name) {
        if (!ValidCloudName(name) || !CloudAvailable()) return false;
#ifdef MDB_STEAM
        if (g.UsingSteam) return g.S.FileDelete && g.S.FileDelete(g.S.Storage, name.c_str());
#endif
        std::error_code ec;
        return fs::remove(CloudRoot() / U8(name), ec);
    }

    bool CloudExists(const std::string& name) {
        if (!ValidCloudName(name) || !CloudAvailable()) return false;
#ifdef MDB_STEAM
        if (g.UsingSteam) return g.S.FileExists && g.S.FileExists(g.S.Storage, name.c_str());
#endif
        std::error_code ec;
        return fs::is_regular_file(CloudRoot() / U8(name), ec);
    }

    std::vector<CloudFile> CloudFiles() {
        std::vector<CloudFile> out;
        if (!CloudAvailable()) return out;
#ifdef MDB_STEAM
        if (g.UsingSteam) {
            if (!g.S.FileCount || !g.S.FileNameAndSize) return out;
            const int32_t n = g.S.FileCount(g.S.Storage);
            for (int i = 0; i < n; i++) {
                int32_t size = 0;
                const char* name = g.S.FileNameAndSize(g.S.Storage, i, &size);
                if (!name) continue;
                CloudFile f;
                f.Name = name;
                f.Size = size;
                f.Time = g.S.FileTime ? g.S.FileTime(g.S.Storage, name) : 0;
                out.push_back(std::move(f));
            }
            std::sort(out.begin(), out.end(), [](const CloudFile& a, const CloudFile& b) { return a.Name < b.Name; });
            return out;
        }
#endif
        std::error_code ec;
        const fs::path root = CloudRoot();
        if (!fs::is_directory(root, ec)) return out;
        for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file(ec) || it->path().extension() == ".tmp") continue;
            CloudFile f;
            f.Name = Utf8(fs::relative(it->path(), root, ec));
            f.Size = (int64_t)it->file_size(ec);
            f.Time = FileUnix(it->last_write_time(ec));
            out.push_back(std::move(f));
        }
        std::sort(out.begin(), out.end(), [](const CloudFile& a, const CloudFile& b) { return a.Name < b.Name; });
        return out;
    }

    namespace {
        int64_t CloudTimeOf(const std::string& name) {
#ifdef MDB_STEAM
            if (g.UsingSteam) return g.S.FileTime ? g.S.FileTime(g.S.Storage, name.c_str()) : 0;
#endif
            std::error_code ec;
            const fs::path p = CloudRoot() / U8(name);
            return fs::exists(p, ec) ? FileUnix(fs::last_write_time(p, ec)) : 0;
        }
    }

    bool CloudUpload(const std::string& localPath, const std::string& name) {
        std::string bytes;
        if (!ReadFile(U8(localPath), bytes) || !CloudWrite(name, bytes)) return false;
        if (const int64_t t = CloudTimeOf(name); t > 0) {   // so the next sync sees them as the same
            std::error_code ec;
            fs::last_write_time(U8(localPath), UnixFile(t), ec);
        }
        return true;
    }

    bool CloudDownload(const std::string& name, const std::string& localPath) {
        std::string bytes;
        if (!CloudRead(name, bytes) || !WriteFileAtomic(U8(localPath), bytes)) return false;
        if (const int64_t t = CloudTimeOf(name); t > 0) {
            std::error_code ec;
            fs::last_write_time(U8(localPath), UnixFile(t), ec);
        }
        return true;
    }

    SyncResult SyncFolder(const std::string& localDir, const std::string& prefix, const std::function<bool(const std::string&)>& include) {
        SyncResult r;
        if (!CloudAvailable() || localDir.empty()) return r;
        std::map<std::string, int64_t> local, cloud;    // file name -> Unix time
        std::error_code ec;
        const fs::path dir = U8(localDir);
        if (fs::is_directory(dir, ec))
            for (const auto& f : fs::directory_iterator(dir, ec)) {
                if (!f.is_regular_file(ec)) continue;
                const std::string n = Utf8(f.path().filename());
                if (f.path().extension() == ".tmp" || (include && !include(n))) continue;
                local[n] = FileUnix(f.last_write_time(ec));
            }
        for (const CloudFile& c : CloudFiles()) {
            if (c.Name.compare(0, prefix.size(), prefix) != 0) continue;
            const std::string n = c.Name.substr(prefix.size());
            if (n.empty() || n.find('/') != std::string::npos || (include && !include(n))) continue;
            cloud[n] = c.Time;
        }
        for (const auto& [n, t] : local) {
            auto it = cloud.find(n);
            if (it != cloud.end() && t <= it->second + 2) continue;   // the cloud's is as new (or newer: below)
            if (CloudUpload(Utf8(dir / U8(n)), prefix + n)) r.Uploaded++;
            else r.Errors.push_back("could not upload " + n);
        }
        for (const auto& [n, t] : cloud) {
            auto it = local.find(n);
            if (it != local.end() && t <= it->second + 2) continue;
            if (CloudDownload(prefix + n, Utf8(dir / U8(n)))) r.Downloaded++;
            else r.Errors.push_back("could not download " + n);
        }
        return r;
    }

    bool CloudSaves() { return g.CloudSavesOn; }
    void SetCloudSaves(bool on) { g.CloudSavesOn = on; }

    // ---------------------------------------------------------------- overlay, player, presence, DLC
    bool OverlayEnabled() {
#ifdef MDB_STEAM
        if (g.UsingSteam) return g.S.Utils && g.S.OverlayEnabledFn && g.S.OverlayEnabledFn(g.S.Utils);
#endif
        return false;
    }
    bool OverlayActive() { return g.Overlay; }

    bool OpenOverlay(const std::string& dialog) {
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Friends && g.S.ActivateOverlay) {
            static const char* known[] = { "friends", "community", "players", "settings", "officialgamegroup", "stats", "achievements" };
            const char* d = dialog.empty() ? "friends" : dialog.c_str();
            const std::string lower = d;
            if (std::find(std::begin(known), std::end(known), lower) == std::end(known))
                WarnOnce("overlay:" + lower, "Online: '" + lower + "' isn't a Steam overlay dialog Steam documents");
            g.S.ActivateOverlay(g.S.Friends, d);
            return true;
        }
#endif
        (void)dialog;
        return false;
    }
    bool OpenUrl(const std::string& url) {
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Friends && g.S.OverlayWebPage) { g.S.OverlayWebPage(g.S.Friends, url.c_str(), 0); return true; }
#endif
        (void)url;
        return false;
    }
    bool OpenStore(uint32_t appId) {
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Friends && g.S.OverlayStore) { g.S.OverlayStore(g.S.Friends, appId ? appId : AppId(), 0); return true; }
#endif
        (void)appId;
        return false;
    }

    std::string UserName() {
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Friends && g.S.PersonaName) if (const char* n = g.S.PersonaName(g.S.Friends)) return n;
#endif
        for (const char* v : { "USERNAME", "USER" })
            if (const char* e = std::getenv(v); e && *e) return e;
        return "Player";
    }
    uint64_t UserId() {
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.User && g.S.SteamId) return g.S.SteamId(g.S.User);
#endif
        return 0;
    }

    bool SetRichPresence(const std::string& key, const std::string& value) {
        if (key.empty() || g.BackendName == "off") return false;
        if (value.empty()) g.Presence.erase(key);
        else g.Presence[key] = value;
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Friends && g.S.SetPresence) return g.S.SetPresence(g.S.Friends, key.c_str(), value.empty() ? nullptr : value.c_str());
#endif
        return true;
    }
    void ClearRichPresence() {
        g.Presence = json::object();
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Friends && g.S.ClearPresence) g.S.ClearPresence(g.S.Friends);
#endif
    }
    nlohmann::json RichPresence() { return g.Presence; }

    bool DlcInstalled(uint32_t appId) {
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Apps && g.S.DlcInstalledFn) return g.S.DlcInstalledFn(g.S.Apps, appId);
#endif
        return g.SimDlc.count(appId) > 0;
    }

    std::string Language() {
#ifdef MDB_STEAM
        if (g.UsingSteam && g.S.Apps && g.S.GameLanguage) if (const char* l = g.S.GameLanguage(g.S.Apps)) return l;
#endif
        return "";
    }
    std::string LanguageCode() {
        static const std::map<std::string, std::string> codes = {
            { "english", "en" }, { "german", "de" }, { "french", "fr" }, { "spanish", "es" }, { "latam", "es-419" },
            { "italian", "it" }, { "japanese", "ja" }, { "koreana", "ko" }, { "schinese", "zh-Hans" }, { "tchinese", "zh-Hant" },
            { "russian", "ru" }, { "polish", "pl" }, { "brazilian", "pt-BR" }, { "portuguese", "pt" }, { "turkish", "tr" },
            { "arabic", "ar" }, { "ukrainian", "uk" }, { "dutch", "nl" }, { "swedish", "sv" }, { "czech", "cs" },
            { "hungarian", "hu" }, { "danish", "da" }, { "finnish", "fi" }, { "norwegian", "no" }, { "thai", "th" },
            { "vietnamese", "vi" }, { "greek", "el" }, { "romanian", "ro" }, { "bulgarian", "bg" }, { "indonesian", "id" } };
        auto it = codes.find(Language());
        return it == codes.end() ? std::string() : it->second;
    }

    void SimulateOverlay(bool active) {
        if (g.UsingSteam) { g.Overlay = active; Push("overlay_changed", { { "active", active } }); }
        else g.SimOverlay = active;
    }
    void SimulateDlc(uint32_t appId, bool installed) {
        if (installed) g.SimDlc.insert(appId);
        else g.SimDlc.erase(appId);
    }

    std::vector<Event> TakeEvents() { std::vector<Event> e; e.swap(g.Events); return e; }
    const std::vector<Toast>& Toasts() { return g.Toasts; }

} // namespace Engine::Online
