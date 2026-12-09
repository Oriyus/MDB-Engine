// A stand-in for steam_api64.dll (tests only; never shipped). It exports the Steamworks flat C functions the engine's
// Runtime/Online.cpp loads, keeping everything in memory: achievements (any name; the four of Valve's test app
// Spacewar are known from the start), int and float stats, cloud files with time stamps, rich presence. The overlay
// "opens" when asked (callback 331, active) and closes by itself 20 frames later. Built as
// build/bin/<config>/FakeSteam/steam_api64.dll; the engine loads it with MDB_STEAM_DLL=fake.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#define FAKE_API extern "C" __declspec(dllexport)
#else
#define FAKE_API extern "C" __attribute__((visibility("default")))
#endif

namespace {
    struct CallbackMsg { int32_t User; int Callback; uint8_t* Param; int ParamSize; };
    struct Pending { int Id; std::vector<uint8_t> Data; };
    struct File { std::string Bytes; int64_t Time; };

    std::map<std::string, bool> g_Ach = { { "ACH_WIN_ONE_GAME", false }, { "ACH_WIN_100_GAMES", false },
                                          { "ACH_TRAVEL_FAR_ACCUM", false }, { "ACH_TRAVEL_FAR_SINGLE", false } };
    std::map<std::string, uint32_t> g_AchTime;
    std::map<std::string, int32_t> g_Int = { { "NumGames", 0 }, { "NumWins", 0 } };
    std::map<std::string, float> g_Float = { { "FeetTraveled", 0.0f } };
    std::map<std::string, File> g_Files;
    std::map<std::string, std::string> g_Presence;
    std::deque<Pending> g_Queue;
    bool g_Front = false;            // the front of the queue was handed out
    int g_OverlayCloseIn = -1;
    int g_Stores = 0;
    std::string g_LastOverlay;
    char g_Dummy[8];                 // interface "pointers"

    int64_t Now() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
    void Post(int id, const void* data, size_t n) {
        Pending p{ id, std::vector<uint8_t>((const uint8_t*)data, (const uint8_t*)data + n) };
        g_Queue.push_back(std::move(p));
    }
    void Overlay(bool active) {
        uint8_t d[12] = {};
        d[0] = active ? 1 : 0;
        Post(331, d, sizeof d);
    }
}

// ---- life
FAKE_API bool SteamAPI_RestartAppIfNecessary(uint32_t) { return false; }
FAKE_API int SteamAPI_InitFlat(char* msg) { if (msg) msg[0] = 0; return 0; }
FAKE_API bool SteamAPI_Init() { return true; }
FAKE_API void SteamAPI_Shutdown() {}
FAKE_API void SteamAPI_ManualDispatch_Init() {}
FAKE_API int32_t SteamAPI_GetHSteamPipe() { return 1; }
FAKE_API void SteamAPI_ManualDispatch_RunFrame(int32_t) {
    if (g_OverlayCloseIn > 0 && --g_OverlayCloseIn == 0) { g_OverlayCloseIn = -1; Overlay(false); }
}
FAKE_API bool SteamAPI_ManualDispatch_GetNextCallback(int32_t, CallbackMsg* msg) {
    if (g_Queue.empty() || !msg) return false;
    g_Front = true;
    msg->User = 1;
    msg->Callback = g_Queue.front().Id;
    msg->Param = g_Queue.front().Data.data();
    msg->ParamSize = (int)g_Queue.front().Data.size();
    return true;
}
FAKE_API void SteamAPI_ManualDispatch_FreeLastCallback(int32_t) {
    if (g_Front && !g_Queue.empty()) g_Queue.pop_front();
    g_Front = false;
}

// ---- interfaces
FAKE_API void* SteamAPI_SteamUserStats_v013() { return g_Dummy + 0; }
FAKE_API void* SteamAPI_SteamRemoteStorage_v016() { return g_Dummy + 1; }
FAKE_API void* SteamAPI_SteamFriends_v017() { return g_Dummy + 2; }
FAKE_API void* SteamAPI_SteamUtils_v010() { return g_Dummy + 3; }
FAKE_API void* SteamAPI_SteamUser_v023() { return g_Dummy + 4; }
FAKE_API void* SteamAPI_SteamApps_v008() { return g_Dummy + 5; }

// ---- user stats
FAKE_API bool SteamAPI_ISteamUserStats_GetAchievement(void*, const char* n, bool* out) {
    auto it = g_Ach.find(n ? n : "");
    if (it == g_Ach.end()) return false;
    if (out) *out = it->second;
    return true;
}
FAKE_API bool SteamAPI_ISteamUserStats_GetAchievementAndUnlockTime(void*, const char* n, bool* out, uint32_t* t) {
    auto it = g_Ach.find(n ? n : "");
    if (it == g_Ach.end()) return false;
    if (out) *out = it->second;
    if (t) *t = it->second ? g_AchTime[n] : 0;
    return true;
}
// Any name sets (games define their own achievements on Steam; the fake has no list to check against)
FAKE_API bool SteamAPI_ISteamUserStats_SetAchievement(void*, const char* n) {
    if (!n || !*n) return false;
    g_Ach[n] = true;
    g_AchTime[n] = (uint32_t)Now();
    return true;
}
FAKE_API bool SteamAPI_ISteamUserStats_ClearAchievement(void*, const char* n) {
    auto it = g_Ach.find(n ? n : "");
    if (it == g_Ach.end()) return false;
    it->second = false;
    return true;
}
FAKE_API bool SteamAPI_ISteamUserStats_StoreStats(void*) {
    g_Stores++;
    uint8_t d[16] = {};          // UserStatsStored_t { uint64 game id; EResult result = 1 (OK) }
    int32_t ok = 1;
    std::memcpy(d + 8, &ok, 4);
    Post(1102, d, sizeof d);
    return true;
}
FAKE_API bool SteamAPI_ISteamUserStats_GetStatInt32(void*, const char* n, int32_t* v) {
    auto it = g_Int.find(n ? n : "");
    if (it == g_Int.end()) return false;
    *v = it->second;
    return true;
}
FAKE_API bool SteamAPI_ISteamUserStats_SetStatInt32(void*, const char* n, int32_t v) {
    if (!n || !*n || g_Float.count(n)) return false;
    g_Int[n] = v;
    return true;
}
FAKE_API bool SteamAPI_ISteamUserStats_GetStatFloat(void*, const char* n, float* v) {
    auto it = g_Float.find(n ? n : "");
    if (it == g_Float.end()) return false;
    *v = it->second;
    return true;
}
FAKE_API bool SteamAPI_ISteamUserStats_SetStatFloat(void*, const char* n, float v) {
    if (!n || !*n || g_Int.count(n)) return false;
    g_Float[n] = v;
    return true;
}
FAKE_API bool SteamAPI_ISteamUserStats_IndicateAchievementProgress(void*, const char* n, uint32_t, uint32_t) { return n && g_Ach.count(n); }
FAKE_API uint32_t SteamAPI_ISteamUserStats_GetNumAchievements(void*) { return (uint32_t)g_Ach.size(); }
FAKE_API const char* SteamAPI_ISteamUserStats_GetAchievementName(void*, uint32_t i) {
    for (auto& [k, v] : g_Ach) if (i-- == 0) return k.c_str();
    return nullptr;
}
FAKE_API const char* SteamAPI_ISteamUserStats_GetAchievementDisplayAttribute(void*, const char* n, const char* key) {
    static std::string s;
    if (!n || !key) return "";
    const std::string k = key;
    s = k == "name" ? std::string("Fake ") + n : k == "desc" ? "A fake Steam achievement" : k == "hidden" ? "0" : "";
    return s.c_str();
}
FAKE_API bool SteamAPI_ISteamUserStats_ResetAllStats(void*, bool achievements) {
    for (auto& [k, v] : g_Int) v = 0;
    for (auto& [k, v] : g_Float) v = 0.0f;
    if (achievements) for (auto& [k, v] : g_Ach) v = false;
    return true;
}

// ---- remote storage
FAKE_API bool SteamAPI_ISteamRemoteStorage_FileWrite(void*, const char* n, const void* d, int32_t size) {
    if (!n || !*n || size < 0) return false;
    g_Files[n] = File{ std::string((const char*)d, (size_t)size), Now() };
    return true;
}
FAKE_API int32_t SteamAPI_ISteamRemoteStorage_FileRead(void*, const char* n, void* d, int32_t size) {
    auto it = g_Files.find(n ? n : "");
    if (it == g_Files.end()) return 0;
    const int32_t c = (int32_t)std::min<size_t>(it->second.Bytes.size(), (size_t)size);
    std::memcpy(d, it->second.Bytes.data(), (size_t)c);
    return c;
}
FAKE_API bool SteamAPI_ISteamRemoteStorage_FileDelete(void*, const char* n) { return n && g_Files.erase(n) > 0; }
FAKE_API bool SteamAPI_ISteamRemoteStorage_FileExists(void*, const char* n) { return n && g_Files.count(n) > 0; }
FAKE_API int32_t SteamAPI_ISteamRemoteStorage_GetFileSize(void*, const char* n) {
    auto it = g_Files.find(n ? n : "");
    return it == g_Files.end() ? 0 : (int32_t)it->second.Bytes.size();
}
FAKE_API int64_t SteamAPI_ISteamRemoteStorage_GetFileTimestamp(void*, const char* n) {
    auto it = g_Files.find(n ? n : "");
    return it == g_Files.end() ? 0 : it->second.Time;
}
FAKE_API int32_t SteamAPI_ISteamRemoteStorage_GetFileCount(void*) { return (int32_t)g_Files.size(); }
FAKE_API const char* SteamAPI_ISteamRemoteStorage_GetFileNameAndSize(void*, int i, int32_t* size) {
    for (auto& [k, f] : g_Files) if (i-- == 0) { if (size) *size = (int32_t)f.Bytes.size(); return k.c_str(); }
    return nullptr;
}
FAKE_API bool SteamAPI_ISteamRemoteStorage_IsCloudEnabledForAccount(void*) { return true; }
FAKE_API bool SteamAPI_ISteamRemoteStorage_IsCloudEnabledForApp(void*) { return true; }

// ---- friends, utils, user, apps
FAKE_API void SteamAPI_ISteamFriends_ActivateGameOverlay(void*, const char* dialog) {
    g_LastOverlay = dialog ? dialog : "";
    Overlay(true);
    g_OverlayCloseIn = 20;
}
FAKE_API void SteamAPI_ISteamFriends_ActivateGameOverlayToWebPage(void*, const char* url, int) {
    g_LastOverlay = url ? url : "";
    Overlay(true);
    g_OverlayCloseIn = 20;
}
FAKE_API void SteamAPI_ISteamFriends_ActivateGameOverlayToStore(void*, uint32_t, int) { Overlay(true); g_OverlayCloseIn = 20; }
FAKE_API const char* SteamAPI_ISteamFriends_GetPersonaName(void*) { return "Fake Player"; }
FAKE_API bool SteamAPI_ISteamFriends_SetRichPresence(void*, const char* k, const char* v) {
    if (!k) return false;
    if (!v || !*v) g_Presence.erase(k); else g_Presence[k] = v;
    return true;
}
FAKE_API void SteamAPI_ISteamFriends_ClearRichPresence(void*) { g_Presence.clear(); }
FAKE_API bool SteamAPI_ISteamUtils_IsOverlayEnabled(void*) { return true; }
FAKE_API uint32_t SteamAPI_ISteamUtils_GetAppID(void*) {
    const char* e = std::getenv("SteamAppId");
    return e && *e ? (uint32_t)std::strtoul(e, nullptr, 10) : 480u;
}
FAKE_API uint64_t SteamAPI_ISteamUser_GetSteamID(void*) { return 76561197960287930ull; }
FAKE_API bool SteamAPI_ISteamApps_BIsDlcInstalled(void*, uint32_t id) { return id == 1234; }
FAKE_API const char* SteamAPI_ISteamApps_GetCurrentGameLanguage(void*) { return "english"; }

// ---- for tests that want to look inside (not part of Steam)
FAKE_API int FakeSteam_StoreCount() { return g_Stores; }
