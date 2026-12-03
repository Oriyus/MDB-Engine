#include "Runtime/GameSession.h"
#include "Core/Profiler.h"
#include "Runtime/LevelState.h"
#include "Runtime/AssetPrefetch.h"
#include "Runtime/LevelStreaming.h"
#include "Core/Project.h"
#include "Scene/Scene.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/Prefab.h"
#include "Scene/SceneSerializer.h"
#include "Physics/PhysicsWorld.h"
#include "Audio/AudioEngine.h"
#include "Scripting/ScriptEngine.h"
#include "Renderer/Camera.h"
#include "Navigation/NavGrid.h"
#include "Navigation/FogOfWar.h"
#include "Core/Log.h"
#include "Renderer/Thumbnail.h"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace Engine {

    using json = nlohmann::json;

    namespace {
        // Slot names become file names: letters, digits, _ and -, at most 40
        bool ValidSlot(const std::string& slot) {
            if (slot.empty() || slot.size() > 40) return false;
            return std::all_of(slot.begin(), slot.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
            });
        }

        std::string NowString() {
            const std::time_t t = std::time(nullptr);
            std::tm tm{};
#ifdef _WIN32
            localtime_s(&tm, &t);
#else
            localtime_r(&t, &tm);
#endif
            char buf[32];
            std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm);
            return buf;
        }

        bool ReadJson(const fs::path& path, json& out) {
            std::ifstream in(path);
            if (!in) return false;
            try { in >> out; }
            catch (const std::exception&) { return false; }
            return out.is_object();
        }
    }

    enum class PendingKind { None, Load, Level, Restart };

    struct GameSession::Campaign {
        std::string AssetDir;
        ResourceRegistry Resources;
        std::string SaveDir;

        std::string Level, Entry;            // the scene file being played ("" = an unsaved scene) and how it was entered
        float PlayTime = 0.0f;
        json Visited = json::object();       // scene file -> { diff, shared, scripts } as it was left
        json EntryState;                     // how the current level was entered (what a restart repeats)
        bool Replaced = false;
        bool Arrived = false;                // entered by level.change
        std::unordered_map<std::string, LevelBase> Bases;   // scene files as they load (diffs are against these)

        PendingKind Pending = PendingKind::None;
        std::string PendingSlot, PendingLevel, PendingEntry;
        std::string PendingFile;             // the scene file a pending level change or load enters (read ahead first)
        std::vector<uint64_t> PendingCarry;

        fs::path SlotPath(const std::string& slot) const { return fs::path(SaveDir) / (slot + ".json"); }
        fs::path ThumbPath(const std::string& slot) const { return fs::path(SaveDir) / (slot + ".bmp"); }

        const LevelBase& Base(const std::string& level, PrefabLibrary* prefabs) {
            static const LevelBase empty;
            if (level.empty()) return empty;
            auto it = Bases.find(level);
            if (it != Bases.end()) return it->second;
            LevelBase base;
            if (!ReadLevelBase(AssetDir + "Scenes/" + level, Resources, prefabs, base))
                ENGINE_WARN("Save games: could not read Scenes/{}; its entities are saved in full", level);
            return Bases.emplace(level, std::move(base)).first->second;
        }
    };

    GameSession::GameSession(Scene& scene, const std::string& assetDir, const std::string& engineDir, const ResourceRegistry& resources)
        : m_Scene(scene) {
        m_Physics = std::make_unique<PhysicsWorld>();
        m_Nav = std::make_unique<NavGrid>();
        m_Fog = std::make_unique<FogOfWar>();
        m_Audio = std::make_unique<AudioEngine>(assetDir);
        m_Prefabs = std::make_unique<PrefabLibrary>(assetDir, resources);
        m_Scripts = std::make_unique<ScriptEngine>(assetDir, engineDir, m_Physics.get(), m_Audio.get());
        // Sound occlusion: a ray against the level itself (static bodies and nav obstacles), as the nav bake sees it
        m_Audio->SetOcclusionQuery([this](const glm::vec3& from, const glm::vec3& to) {
            const glm::vec3 d = to - from;
            const float len = glm::length(d);
            if (!m_Running || len < 1e-3f) return false;
            RayHit hit;
            return m_Physics->Raycast(from, d / len, len, hit, entt::null, true);
        });
        m_Scripts->SetResources(resources);
        m_Scripts->SetPrefabs(m_Prefabs.get());
        m_Scripts->SetNavigation(m_Nav.get());
        m_Scripts->SetFog(m_Fog.get());
        m_Scripts->SetHost(this);
        m_Campaign = std::make_unique<Campaign>();
        m_Campaign->AssetDir = assetDir;
        m_Campaign->Resources = resources;
        m_Streams = std::make_unique<LevelStreamer>(m_Scene, assetDir, m_Campaign->Resources, m_Prefabs.get());
        m_Streams->SetScripts(m_Scripts.get());
        m_Streams->OnEvent = [this](const std::string& name, const json& data) { m_Scripts->EmitEvent(name, data); };
        m_Scripts->SetStreams(m_Streams.get());
        m_LoadScreen = std::make_unique<LoadingScreen>();
    }

    GameSession::~GameSession() {
        if (m_Running) Stop();
        AssetPrefetch::Cancel();          // no worker left reading for a level nobody will enter
    }

    void GameSession::Start() {
        if (m_Running) Stop();
        m_Physics->Reset();
        m_Nav->Clear();                  // the level may have changed: baked again on first use
        m_NavPending.clear();
        *m_Fog = FogOfWar{};             // a script turns fog on again (and loads what was explored)
        m_Scene.Fog = FogOfWarState{};
        m_Scene.ResetParticles();        // emitters start over (the editor preview already ran them)
        m_Physics->Sync(m_Scene);
        // Foot placement asks the physics world for the ground. An animated model is often a child of the body or
        // character that carries it ("Player" > "Model"), so both look up the nearest one with a body.
        auto carrier = [this](entt::entity e) {
            for (entt::entity n = e; n != entt::null; n = m_Scene.GetParent(n))
                if (m_Physics->HasCharacter(n) || m_Physics->HasBody(n)) return n;
            return e;
        };
        m_Scene.GroundRay = [this, carrier](const glm::vec3& origin, const glm::vec3& dir, float maxDistance, entt::entity ignore,
            glm::vec3& point, glm::vec3& normal) {
            RayHit hit;
            if (!m_Physics->Raycast(origin, dir, maxDistance, hit, carrier(ignore))) return false;
            point = hit.Point; normal = hit.Normal;
            return true;
        };
        m_Scene.Grounded = [this, carrier](entt::entity e) {
            const entt::entity c = carrier(e);
            if (!m_Physics->HasCharacter(c)) return -1;
            return m_Physics->GetCharacterState(c).Grounded ? 1 : 0;
        };
        m_Scripts->Start(m_Scene);
        m_Scene.BuildStaticBatches();    // after on_create, which may build or change the level
        m_Running = true;
    }

    void GameSession::Stop() {
        m_Scripts->Stop(m_Scene);        // first: on_destroy still sees the scene and its bodies
        m_Audio->StopAll();
        m_Scene.ClearStaticBatches();
        m_Nav->Clear();
        *m_Fog = FogOfWar{};
        m_Scene.Fog = FogOfWarState{};
        m_Physics->Reset();
        m_Streams->Reset();              // what is streamed in stays in the scene (the caller restores or replaces it)
        m_Scene.GroundRay = nullptr;
        m_Scene.Grounded = nullptr;
        m_Running = false;
    }

    bool GameSession::IsRunning() const { return m_Running; }

    void GameSession::Update(float dt, bool singleStep) {
        if (!m_Running) return;
        const float realDt = singleStep ? 1.0f / 60.0f : dt;
        m_Campaign->PlayTime += realDt;                    // play time is the player's: unscaled
        // scene.time_scale / scene.hitstop slow animation, scripts and physics alike (a single step stays one step)
        const float scale = m_Scripts->AdvanceTimeScale(realDt);
        const float stepDt = singleStep ? realDt : dt * scale;
        AdvanceTimeOfDay(m_Scene.Sky, stepDt);              // the clock (Scene::Sky; the renderer places the sun)
        { PROFILE_SCOPE("Scene update"); m_Scene.OnUpdate(stepDt); }   // Spin / Orbit / animation
        m_Scripts->DispatchAnimationEvents(m_Scene);       // on_anim_event, "sound:" events
        { PROFILE_SCOPE("Level streaming"); m_Streams->Update(); }   // before the scripts: what streams in starts this frame
        { PROFILE_SCOPE("Scripts"); m_Scripts->Update(m_Scene, stepDt); }   // Lua on_update
        { PROFILE_SCOPE("Physics"); m_Physics->Step(m_Scene, stepDt, singleStep); }   // physics overrides dynamic transforms
        { PROFILE_SCOPE("Navigation"); UpdateNavigation(realDt); }
        m_Scripts->DispatchCollisions(m_Scene);            // on_collision_* / on_trigger_*
        { PROFILE_SCOPE("Audio"); m_Audio->Update(m_Scene, realDt); }   // entity sounds follow their transforms (occlusion: real time)
        if (m_Scripts->ConsumeRestartRequest()) RequestRestart();   // scene.restart(): next frame
    }

    // Level geometry changed (static bodies added, removed or moved; NavObstacle bodies moving): bake those parts of the
    // grid again. Changes are gathered and done together at most every RebakeInterval seconds (a door swinging open is
    // a few re-bakes, the last one where it stopped); boxes that touch are merged into one.
    void GameSession::UpdateNavigation(float dt) {
        m_Physics->TakeNavChanges(m_NavPending);
        m_NavTimer += dt;
        if (!m_Nav->IsBaked() || !m_Nav->Settings().AutoRebake) { m_NavPending.clear(); return; }   // (a bake sees it all)
        if (m_NavPending.empty() || m_NavTimer < m_Nav->Settings().RebakeInterval) return;
        const float gap = m_Nav->Settings().CellSize * 2.0f;
        std::vector<std::pair<glm::vec3, glm::vec3>> merged;
        for (const auto& b : m_NavPending) {
            auto box = b;
            for (bool again = true; again;) {
                again = false;
                for (size_t i = 0; i < merged.size(); i++) {
                    const auto& m = merged[i];
                    if (box.first.x > m.second.x + gap || m.first.x > box.second.x + gap ||
                        box.first.z > m.second.z + gap || m.first.z > box.second.z + gap) continue;
                    box = { glm::min(box.first, m.first), glm::max(box.second, m.second) };
                    merged.erase(merged.begin() + i);
                    again = true;
                    break;
                }
            }
            merged.push_back(box);
        }
        m_NavPending.clear();
        for (const auto& b : merged) m_Nav->Rebake(*m_Physics, b.first, b.second);
        m_NavTimer = 0.0f;
    }

    void GameSession::SetPaused(bool paused) { m_Audio->SetPaused(paused); }

    // ------------------------------------------------------------------ campaign
    void GameSession::NewGame(const std::string& levelFile) {
        Campaign& c = *m_Campaign;
        c.Level = levelFile;
        c.Entry.clear();
        c.PlayTime = 0.0f;
        c.Visited = json::object();
        c.Bases.clear();                 // scene files may have been edited since the last game
        c.Replaced = false;
        c.Arrived = false;
        c.Pending = PendingKind::None;
        c.PendingFile.clear();
        AssetPrefetch::Cancel();         // nothing read ahead for an earlier game
        // A restart goes back to the scene as it is now: its file plus whatever differs (in the editor,
        // edits not saved yet and test entities)
        c.EntryState = { { "level", levelFile }, { "entry", "" },
                         { "diff", DiffLevel(m_Scene, c.Base(levelFile, m_Prefabs.get()), c.Resources) },
                         { "carried", json::array() }, { "restore", { { "game", json::object() } } }, { "loading", false } };
    }

    void GameSession::SetSaveDirectory(const std::string& dir) { m_Campaign->SaveDir = dir; }
    void GameSession::SetThumbnailSource(ThumbnailSource source) { m_Thumbnail = std::move(source); }

    namespace {
        std::string Utf8(const std::u8string& s) { return std::string(s.begin(), s.end()); }
        constexpr int kSaveVersion = 2;   // 2: levels (file hashes), meta, thumbnails beside the save

        // A scene file's contents as 16 hex digits (FNV-1a 64), cached by path and write time; "" if it can't be read
        std::string SceneFileHash(const std::string& path) {
            static std::unordered_map<std::string, std::pair<int64_t, std::string>> cache;
            std::error_code ec;
            const auto stamp = fs::last_write_time(fs::u8path(path), ec);
            if (ec) return std::string();
            const int64_t t = (int64_t)stamp.time_since_epoch().count();
            if (auto it = cache.find(path); it != cache.end() && it->second.first == t) return it->second.second;
            std::ifstream in(fs::u8path(path), std::ios::binary);
            if (!in) return std::string();
            uint64_t h = 1469598103934665603ull;
            char buf[16384];
            while (in.read(buf, sizeof buf) || in.gcount() > 0) {
                for (std::streamsize i = 0; i < in.gcount(); i++) { h ^= (uint8_t)buf[i]; h *= 1099511628211ull; }
                if (!in) break;
            }
            char hex[17];
            std::snprintf(hex, sizeof hex, "%016llx", (unsigned long long)h);
            return (cache[path] = { t, hex }).second;
        }

        // The levels of a save whose scene file changed since (or is gone)
        json ChangedLevels(const json& save, const std::string& assetDir) {
            json out = json::array();
            if (!save.contains("levels") || !save["levels"].is_object()) return out;   // version 1: unknown
            for (auto& [level, hash] : save["levels"].items())
                if (!hash.is_string() || SceneFileHash(assetDir + "Scenes/" + level) != hash.get<std::string>()) out.push_back(level);
            return out;
        }
    }
    const std::string& GameSession::SaveDirectory() const { return m_Campaign->SaveDir; }
    bool GameSession::SceneReplaced() const { return m_Campaign->Replaced; }
    std::string GameSession::CurrentLevel() const { return m_Campaign->Level; }
    std::string GameSession::LevelEntry() const { return m_Campaign->Entry; }
    bool GameSession::Arrived() const { return m_Campaign->Arrived; }
    float GameSession::PlayTime() const { return m_Campaign->PlayTime; }

    void GameSession::RequestRestart() { m_Campaign->Pending = PendingKind::Restart; }

    void GameSession::RequestLevel(const std::string& scene, const std::string& entry, const std::vector<uint64_t>& carry) {
        Campaign& c = *m_Campaign;
        c.Pending = PendingKind::Level;
        c.PendingLevel = scene;
        c.PendingEntry = entry;
        c.PendingCarry = carry;
        c.PendingFile = PreloadLevel(scene) ? c.AssetDir + "Scenes/" + scene : std::string();
    }

    // Read a level's files ahead on worker threads (Runtime/AssetPrefetch); level.change waits for it
    bool GameSession::PreloadLevel(const std::string& scene) {
        Campaign& c = *m_Campaign;
        const std::string file = c.AssetDir + "Scenes/" + scene;
        std::error_code ec;
        if (scene.empty() || !fs::is_regular_file(file, ec)) return false;
        if (AssetPrefetch::Enabled())
            AssetPrefetch::Start(file, AssetPrefetch::SourcesFrom(c.Resources));
        return true;
    }

    float GameSession::LevelLoading() const {
        const Campaign& c = *m_Campaign;
        if (c.Pending != PendingKind::Level || c.PendingFile.empty()) return -1.0f;
        return std::max(AssetPrefetch::Progress(c.PendingFile), 0.0f);
    }

    bool GameSession::RequestLoad(const std::string& slot) {
        Campaign& c = *m_Campaign;
        if (!ValidSlot(slot) || c.SaveDir.empty() || !fs::exists(c.SlotPath(slot))) return false;
        c.Pending = PendingKind::Load;
        c.PendingSlot = slot;
        c.PendingFile.clear();
        {   // read the saved level's files ahead while this one keeps running
            std::ifstream in(c.SlotPath(slot));
            const json save = json::parse(in, nullptr, false);
            if (save.is_object()) {
                const std::string level = save.value("level", std::string());
                if (PreloadLevel(level)) c.PendingFile = c.AssetDir + "Scenes/" + level;
            }
        }
        return true;
    }

    // The level as it is now: { diff, shared, scripts }. Entities in `exclude` (and below them) and
    // their scripts are left out. game receives the `game` table.
    json GameSession::CaptureLevel(const std::vector<uint64_t>& exclude, json* game) {
        Campaign& c = *m_Campaign;
        std::unordered_set<uint64_t> roots(exclude.begin(), exclude.end()), all;
        for (uint64_t id : exclude) {
            const entt::entity h = m_Scene.FindByID(id);
            if (h != entt::null) for (entt::entity x : Subtree(m_Scene, h)) all.insert(m_Scene.GetID(x));
        }
        json scripts = m_Scripts->CaptureState([&](uint64_t uid) { return !all.contains(uid); });
        if (game) *game = scripts["game"];
        return { { "diff", DiffLevel(m_Scene, c.Base(c.Level, m_Prefabs.get()), c.Resources, roots) },
                 { "shared", scripts["shared"] }, { "scripts", scripts["scripts"] }, { "streams", m_Streams->Capture() } };
    }

    bool GameSession::SaveGame(const std::string& slot, const std::string& name, const json& meta, std::string& error) {
        Campaign& c = *m_Campaign;
        if (!ValidSlot(slot)) { error = "a slot name is 1 to 40 letters, digits, _ or -"; return false; }
        if (c.SaveDir.empty()) { error = "no save directory"; return false; }
        if (!m_Running) { error = "the game is not running"; return false; }

        json game;
        json current = CaptureLevel({}, &game);
        json root = { { "version", kSaveVersion }, { "name", name }, { "time", NowString() }, { "playTime", c.PlayTime },
                      { "level", c.Level }, { "entry", c.Entry }, { "game", game },
                      { "current", std::move(current) }, { "visited", c.Visited } };
        if (!meta.is_null()) root["meta"] = meta;
        {   // each level's scene file as it was, so a load can tell when the game was changed since
            json levels = json::object();
            auto note = [&](const std::string& level) {
                if (level.empty() || levels.contains(level)) return;
                const std::string h = SceneFileHash(c.AssetDir + "Scenes/" + level);
                if (!h.empty()) levels[level] = h;
            };
            note(c.Level);
            for (auto& [level, state] : c.Visited.items()) note(level);
            root["levels"] = std::move(levels);
        }

        std::error_code ec;
        fs::create_directories(c.SaveDir, ec);
        const fs::path path = c.SlotPath(slot), temp = path.string() + ".tmp";
        {
            std::ofstream out(temp);
            if (!out) { error = "could not write " + temp.string(); return false; }
            out << root.dump(1);
            if (!out) { error = "could not write " + temp.string(); return false; }
        }
        fs::rename(temp, path, ec);      // whole or not at all: a crash mid-write leaves the old save
        if (ec) { error = "could not replace " + path.string() + ": " + ec.message(); return false; }
        {   // the thumbnail: the last frame drawn (a failure only loses the picture)
            std::vector<uint8_t> px;
            int tw = 0, th = 0;
            const fs::path thumb = c.ThumbPath(slot);
            if (!(m_Thumbnail && m_Thumbnail(px, tw, th) && tw > 0 && th > 0 &&
                  WriteBmp(Utf8(thumb.u8string()), px.data(), (uint32_t)tw, (uint32_t)th)))
                fs::remove(thumb, ec);                   // never keep an older save's picture
        }
        ENGINE_INFO("Saved the game to {} ({})", path.string(), name);
        return true;
    }

    bool GameSession::DeleteSave(const std::string& slot) {
        if (!ValidSlot(slot) || m_Campaign->SaveDir.empty()) return false;
        std::error_code ec;
        fs::remove(m_Campaign->ThumbPath(slot), ec);
        return fs::remove(m_Campaign->SlotPath(slot), ec);
    }

    json GameSession::ListSaves() const {
        const Campaign& c = *m_Campaign;
        std::vector<std::pair<fs::file_time_type, json>> found;
        std::error_code ec;
        if (c.SaveDir.empty() || !fs::is_directory(c.SaveDir, ec)) return json::array();
        for (const auto& f : fs::directory_iterator(c.SaveDir, ec)) {
            if (f.path().extension() != ".json") continue;
            json j;
            if (!ReadJson(f.path(), j)) continue;
            const std::string slot = f.path().stem().string();
            json e = { { "slot", slot }, { "name", j.value("name", std::string()) }, { "level", j.value("level", std::string()) },
                       { "time", j.value("time", std::string()) }, { "play_time", j.value("playTime", 0.0) },
                       { "version", j.value("version", 1) } };
            if (j.contains("meta")) e["meta"] = j["meta"];
            const json changed = ChangedLevels(j, c.AssetDir);
            e["outdated"] = !changed.empty();            // a level's scene file changed since (the save still loads)
            if (!changed.empty()) e["outdated_levels"] = changed;
            e["newer"] = j.value("version", 1) > kSaveVersion;   // made by a newer version: won't load
            const fs::path thumb = c.ThumbPath(slot);
            int tw = 0, th = 0;
            if (BmpSize(Utf8(thumb.u8string()), tw, th)) {     // "file:<path>?<time>": ui.image shows it; the time renews it
                std::error_code tec;
                const auto stamp = fs::last_write_time(thumb, tec);
                e["thumbnail"] = "file:" + Utf8(fs::absolute(thumb, tec).generic_u8string()) + "?" + std::to_string((int64_t)stamp.time_since_epoch().count());
                e["thumbnail_width"] = tw;
                e["thumbnail_height"] = th;
            }
            found.emplace_back(f.last_write_time(ec), std::move(e));
        }
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        json out = json::array();
        for (auto& [t, j] : found) out.push_back(std::move(j));
        return out;
    }

    bool GameSession::ApplyPending(SceneSettings& settings) {
        Campaign& c = *m_Campaign;
        // A level change waits until its files are read (the level being left keeps playing meanwhile). A save loads on
        // the next frame as it always did (scripts rely on it), taking what was read so far and reading the rest then.
        if (c.Pending == PendingKind::Level && m_Running && !c.PendingFile.empty() &&
            AssetPrefetch::Progress(c.PendingFile) >= 0.0f && !AssetPrefetch::Ready(c.PendingFile))
            return false;
        const PendingKind what = c.Pending;
        c.Pending = PendingKind::None;
        c.PendingFile.clear();
        if (what == PendingKind::None || !m_Running) return false;

        json enter, pendingOutdated;          // pendingOutdated: a loaded save whose levels changed since
        if (what == PendingKind::Restart) {
            enter = c.EntryState;
        }
        else if (what == PendingKind::Level) {
            if (!fs::exists(c.AssetDir + "Scenes/" + c.PendingLevel)) {
                ENGINE_ERROR("level.change: there is no Scenes/{}", c.PendingLevel);
                return false;
            }
            // Carried entities leave with their children and their script data
            json carried = json::array();
            std::unordered_set<uint64_t> carriedIds;
            for (uint64_t id : c.PendingCarry) {
                const entt::entity root = m_Scene.FindByID(id);
                if (root == entt::null) continue;
                for (entt::entity x : Subtree(m_Scene, root)) {
                    json state = EntityState(m_Scene, x, c.Resources);
                    if (x == root) state.erase("parent");        // a root in the new level
                    carriedIds.insert(m_Scene.GetID(x));
                    carried.push_back(std::move(state));
                }
            }
            json game;
            c.Visited[c.Level] = CaptureLevel(c.PendingCarry, &game);
            json carriedScripts = m_Scripts->CaptureState([&](uint64_t uid) { return carriedIds.contains(uid); })["scripts"];

            const auto visited = c.Visited.find(c.PendingLevel);
            const bool seen = visited != c.Visited.end();
            json restore = { { "game", game }, { "scripts", seen ? (*visited)["scripts"] : json::object() } };
            if (seen) restore["shared"] = (*visited)["shared"];
            restore["scripts"].update(carriedScripts);
            enter = { { "level", c.PendingLevel }, { "entry", c.PendingEntry },
                      { "diff", seen ? (*visited)["diff"] : json(nullptr) }, { "carried", carried },
                      { "streams", seen ? visited->value("streams", json::object()) : json::object() },
                      { "restore", restore }, { "loading", seen }, { "arrived", true } };
        }
        else {   // Load
            json save;
            if (!ReadJson(c.SlotPath(c.PendingSlot), save) || !save.contains("current")) {
                ENGINE_ERROR("Could not read save {}", c.SlotPath(c.PendingSlot).string());
                return false;
            }
            if (save.value("version", 1) > kSaveVersion) {
                ENGINE_ERROR("Save {} was made by a newer version of the game (save format {}, this one reads up to {})",
                             c.PendingSlot, save.value("version", 1), kSaveVersion);
                return false;
            }
            const json changed = ChangedLevels(save, c.AssetDir);
            if (!changed.empty()) {
                ENGINE_WARN("Save {}: {} changed since it was saved; changed entities from the save win, new ones appear",
                            c.PendingSlot, changed.dump());
                pendingOutdated = { { "slot", c.PendingSlot }, { "levels", changed } };
            }
            const json& cur = save["current"];
            c.Visited = save.value("visited", json::object());
            c.PlayTime = save.value("playTime", 0.0f);
            enter = { { "level", save.value("level", std::string()) }, { "entry", save.value("entry", std::string()) },
                      { "diff", cur.value("diff", json(nullptr)) }, { "carried", json::array() },
                      { "streams", cur.value("streams", json::object()) },
                      { "restore", { { "game", save.value("game", json::object()) },
                                     { "shared", cur.value("shared", json::object()) },
                                     { "scripts", cur.value("scripts", json::object()) } } },
                      { "loading", true } };
            ENGINE_INFO("Loading save {} ({})", c.PendingSlot, save.value("name", std::string()));
        }
        const bool entered = EnterLevel(enter, settings);
        if (entered) m_LoadEntered = what == PendingKind::Load ? 2 : 1;
        if (entered && !pendingOutdated.is_null()) m_Scripts->EmitEvent("save_outdated", pendingOutdated);   // after Start: the new scripts get it
        return entered;
    }

    // Replace the scene: the level's file, then its saved differences and the carried entities, then
    // Start with the scripts' state to restore. enter = { level, entry, diff, carried, restore, loading }.
    bool GameSession::EnterLevel(const json& enter, SceneSettings& settings) {
        Campaign& c = *m_Campaign;
        const std::string level = enter.value("level", std::string());
        Stop();
        bool ok = true;
        if (!level.empty())
            ok = SceneSerializer(m_Scene, c.Resources, m_Prefabs.get()).Load(c.AssetDir + "Scenes/" + level, &settings);
        else
            m_Scene.Clear();             // an unsaved scene: the diff holds every entity
        if (ok) {
            try {
                if (enter.contains("diff") && !enter["diff"].is_null()) ApplyLevelDiff(m_Scene, enter["diff"], c.Resources);
                for (const json& e : enter.value("carried", json::array())) ApplyEntityState(m_Scene, e, c.Resources);
                m_Streams->Restore(enter.value("streams", json::object()));   // streams loaded when it was left come back
            }
            catch (const std::exception& ex) {
                ENGINE_ERROR("Save games: a saved entity is malformed ({}); the level may be incomplete", ex.what());
            }
            c.Level = level;
            c.Entry = enter.value("entry", std::string());
            c.EntryState = enter;
            c.Arrived = enter.value("arrived", false);
            c.Replaced = true;
            m_Physics->SetGravity(settings.Gravity);
            m_Scripts->SetRestore(enter.value("restore", json::object()), enter.value("loading", false));
        }
        else {
            ENGINE_ERROR("Could not load Scenes/{}: the current level starts over", level);
        }
        Start();
        ENGINE_INFO("Entered level {}{}", level.empty() ? std::string("(unsaved scene)") : level,
            c.Entry.empty() ? std::string() : " at " + c.Entry);
        return ok;
    }

    // ------------------------------------------------------------------ cameras, listener, parts
    bool GameSession::UpdateGameCamera(Camera& camera, float aspect) const {
        auto& reg = m_Scene.Registry();
        entt::entity chosen = entt::null;
        for (auto [e, c] : reg.view<CameraComponent>().each()) {
            if (chosen == entt::null) chosen = e;
            if (c.Primary) { chosen = e; break; }
        }
        if (chosen == entt::null) return false;

        glm::vec3 pos, scale;               // the camera's world placement (it may sit under a parent)
        glm::quat rot;
        Scene::Decompose(m_Scene.GetWorldMatrix(chosen), pos, rot, scale);
        const auto& c = reg.get<CameraComponent>(chosen);
        camera.SetAspect(aspect);
        camera.SetLens(c.FOV, c.Near, c.Far);
        camera.CullSmallObjects = c.SmallObjects;
        camera.GrassDistanceScale = c.GrassDistance;
        camera.SetPose(pos, rot);
        return true;
    }

    void GameSession::SetListener(const Camera& camera) {
        m_Audio->SetListener(camera.Position, camera.GetFront(), glm::vec3(0.0f, 1.0f, 0.0f));
    }

    PhysicsWorld& GameSession::Physics() { return *m_Physics; }
    AudioEngine& GameSession::Audio() { return *m_Audio; }
    ScriptEngine& GameSession::Scripts() { return *m_Scripts; }
    PrefabLibrary& GameSession::Prefabs() { return *m_Prefabs; }
    NavGrid& GameSession::Navigation() { return *m_Nav; }
    LevelStreamer& GameSession::Streams() { return *m_Streams; }

    void GameSession::SetLoadingScreen(const LoadingScreen& screen) { *m_LoadScreen = screen; }
    const LoadingScreen& GameSession::GetLoadingScreen() const { return *m_LoadScreen; }

    float GameSession::UpdateLoadingScreen(float dt, float& progress) {
        const LoadingScreen& s = *m_LoadScreen;
        dt = std::clamp(dt, 0.0f, 1.0f / 30.0f);        // the frame after a load is long: don't let it eat the fade
        progress = 1.0f;
        const int entered = m_LoadEntered;
        m_LoadEntered = 0;
        if (!s.Enabled || !m_Running) { m_LoadAlpha = 0.0f; m_LoadWait = 0.0f; return 0.0f; }
        if (entered == 2 || (entered == 1 && m_LoadAlpha > 0.0f)) {   // just entered: cover the new level, then fade
            if (m_LoadAlpha <= 0.0f) m_LoadUp = 0.0f;
            m_LoadAlpha = 1.0f;
        }
        const float loading = LevelLoading();
        if (loading >= 0.0f) {                           // waiting for a level's files
            m_LoadWait += dt;
            progress = loading;
            if (m_LoadWait >= s.Delay) {
                if (m_LoadAlpha <= 0.0f) m_LoadUp = 0.0f;
                m_LoadAlpha = 1.0f;
            }
            if (m_LoadAlpha > 0.0f) m_LoadUp += dt;
            return m_LoadAlpha;
        }
        m_LoadWait = 0.0f;
        if (m_LoadAlpha > 0.0f) {
            m_LoadUp += dt;
            if (m_LoadUp >= s.MinTime) m_LoadAlpha = s.Fade > 0.0f ? std::max(m_LoadAlpha - dt / s.Fade, 0.0f) : 0.0f;
        }
        return m_LoadAlpha;
    }

} // namespace Engine
