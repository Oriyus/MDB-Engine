#pragma once
#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Online services for a shipped game: achievements and stats, cloud saves, the store overlay, the player's name,
// rich presence and DLC. Two backends behind one API:
//  - Steam: steam_api64.dll loaded at run time (LoadLibrary + the SDK's flat C exports, so the engine builds without
//    the Steamworks SDK and runs without the DLL). Callbacks by manual dispatch (SteamAPI_ManualDispatch_*), no C++
//    callback objects. Achievement and stat ids are the Steamworks API names.
//  - Local: the same calls kept in a file (<LocalDir>/online.json: unlocked achievements with their time, stats) and
//    a folder standing in for the cloud (<LocalDir>/Cloud). Used when Steam is off or can't start, in the editor and
//    on the web, so games and tests behave the same everywhere. Unlocks show a toast the app draws (Runtime/GameUI
//    DrawAchievementToasts); Steam shows its own.
//
// Definitions (optional) in Assets/Data/achievements.json:
//   { "achievements": [ { "id": "FIRST_COIN", "name": "First coin", "description": "...", "icon": "Textures/x.png",
//                         "hidden": false, "stat": "coins", "target": 8 } ],
//     "stats": [ { "id": "coins", "type": "int" | "float", "default": 0, "min": 0, "max": 1000 } ] }
// An achievement with a stat and a target unlocks when the stat reaches it (both backends). On Steam, achievements the
// file doesn't list come from Steam (names, descriptions, hidden).
//
// One per process, main thread only (like Steam itself). Application::Run calls Update every frame.
namespace Engine::Online {

    struct Options {
        bool Steam = false;             // try Steam (project.json online.steam; the editor only with MDB_STEAM=1)
        uint32_t AppId = 0;             // the Steam app id (480 = Valve's test app Spacewar)
        std::string Dll;                // steam_api64.dll to load: full path; "" = next to the exe; MDB_STEAM_DLL wins
                                        // ("fake" = <exe dir>/FakeSteam/steam_api64.dll, the test stand-in)
        bool RestartViaSteam = false;   // SteamAPI_RestartAppIfNecessary: started outside Steam -> Steam starts it again
        bool SetAppIdEnv = false;       // set SteamAppId / SteamGameId first (development runs without steam_appid.txt)
        std::string LocalDir;           // the local backend's file and cloud folder (made on first write)
        std::string AssetDir;           // the project's Assets (Data/achievements.json, toast icons)
        bool Toasts = true;             // local unlocks queue a toast for the app to draw
        bool LocalCloud = false;        // the local backend has a cloud (its folder): tests, MDB_LOCAL_CLOUD=1. Off, a
                                        // game without Steam has no cloud (saves aren't copied for nothing)
    };

    enum class InitResult { Local, Steam, Restart };

    // Starts the services. Steam if asked for and it starts, else the local backend (the reason is logged and kept in
    // SteamError). Restart: Steam is starting the game again through itself; the app should quit at once.
    InitResult Init(const Options& options);
    void Shutdown();                    // stores pending stats, shuts Steam down; the local backend keeps working
    void Update(float dt);              // callbacks, overlay state, toasts, stats written at most once a second
    const char* Backend();              // "steam", "local", or "off" before Init
    const std::string& SteamError();    // why Steam isn't running ("" when it is or wasn't asked for)
    uint32_t AppId();

    // ---- achievements and stats
    struct AchievementDef {
        std::string Id, Name, Description, Icon;
        bool Hidden = false;
        std::string Stat;               // unlocks when this stat reaches Target
        double Target = 0.0;
    };
    struct StatDef {
        std::string Id;
        bool Float = false;
        double Default = 0.0, Min = -1e300, Max = 1e300;
    };
    struct Achievement {                // a definition with its state
        AchievementDef Def;
        bool Unlocked = false;
        int64_t Time = 0;               // unlock time, Unix seconds (0 = unknown / locked)
        double Progress = -1.0;         // stat / target, 0..1 (-1 = no stat)
    };

    void ReloadDefinitions();           // Assets/Data/achievements.json (Init reads it; also when its time stamp changes)
    const std::vector<AchievementDef>& AchievementDefs();
    const std::vector<StatDef>& StatDefs();
    std::vector<Achievement> Achievements();      // the file's order, then Steam's own

    bool Unlock(const std::string& id);           // false: unknown to the backend. Unlocking twice is fine (no event)
    bool Clear(const std::string& id);
    bool IsUnlocked(const std::string& id);
    bool IndicateProgress(const std::string& id, uint32_t current, uint32_t max);   // Steam's "3 / 8" popup; local: a toast
    bool GetStat(const std::string& id, double& out);
    bool SetStat(const std::string& id, double value);   // clamped to the definition; may unlock linked achievements
    bool StoreStats();                  // send / write now (otherwise at most once a second)
    bool ResetAll(bool achievementsToo);

    // ---- cloud files (Steam Remote Storage; locally a folder). Names use '/' and are relative.
    struct CloudFile { std::string Name; int64_t Size = 0; int64_t Time = 0; };   // Time: Unix seconds
    bool CloudAvailable();              // the backend has a cloud and the player allows it
    bool CloudWrite(const std::string& name, const std::string& bytes);
    bool CloudRead(const std::string& name, std::string& bytes);
    bool CloudDelete(const std::string& name);
    bool CloudExists(const std::string& name);
    std::vector<CloudFile> CloudFiles();
    // Two-way sync of a folder's files (not subfolders) with cloud names `prefix` + file name: a file only on one side
    // or newer on one side (by more than 2 s) is copied to the other; a download gets the cloud's time stamp
    struct SyncResult { int Downloaded = 0, Uploaded = 0; std::vector<std::string> Errors; };
    SyncResult SyncFolder(const std::string& localDir, const std::string& prefix,
        const std::function<bool(const std::string& fileName)>& include);
    bool CloudUpload(const std::string& localPath, const std::string& name);     // the local file gets the cloud's time stamp
    bool CloudDownload(const std::string& name, const std::string& localPath);   // temp file + rename, the cloud's time stamp
    // Save slots (GameSession): whether saves are copied to the cloud (project.json online.cloudSaves)
    bool CloudSaves();
    void SetCloudSaves(bool on);

    // ---- overlay, player, presence, DLC
    bool OverlayEnabled();              // Steam: the overlay is injected; local: false
    bool OverlayActive();               // the overlay is open now (Game: pauses; event overlay_changed)
    bool OpenOverlay(const std::string& dialog);     // "friends", "achievements", "community", "players", "settings", "stats", ...
    bool OpenUrl(const std::string& url);            // Steam: in the overlay's browser; local: false
    bool OpenStore(uint32_t appId);                  // 0 = this game
    std::string UserName();             // Steam persona name; local: the system user name
    uint64_t UserId();                  // Steam ID (0 locally)
    bool SetRichPresence(const std::string& key, const std::string& value);   // value "" removes it
    void ClearRichPresence();
    nlohmann::json RichPresence();      // what was set this run (both backends)
    bool DlcInstalled(uint32_t appId);
    std::string Language();             // Steam's game language ("english", "german", ...); "" locally
    std::string LanguageCode();         // the same as a code for Localization ("en", "de", "zh-Hans", ...), "" if unknown

    // Test hooks (local backend; on Steam only the events): an overlay opening / closing, a DLC owned
    void SimulateOverlay(bool active);
    void SimulateDlc(uint32_t appId, bool installed);

    // ---- what the app and scripts take each frame
    struct Event { std::string Name; nlohmann::json Data; };
    std::vector<Event> TakeEvents();    // achievement_unlocked { id, name }, achievement_progress, overlay_changed { active }
    struct Toast { std::string Title, Text, Detail, Icon; float Age = 0.0f, Duration = 4.0f; };
    const std::vector<Toast>& Toasts(); // oldest first, aged by Update

} // namespace Engine::Online
