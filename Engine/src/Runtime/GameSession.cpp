#include "Runtime/GameSession.h"
#include "Core/Mounts.h"
#include "Network/Lobby.h"
#include "Core/Profiler.h"
#include "Runtime/LevelState.h"
#include "Runtime/Online.h"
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
#include "Navigation/NavMesh.h"
#include "Navigation/FogOfWar.h"
#include "Core/Log.h"
#include "Renderer/Thumbnail.h"
#include "Runtime/Replay.h"
#include "Network/NetSession.h"
#include <random>
#include <map>
#include <cmath>
#include <glm/gtc/quaternion.hpp>
#include "Core/Input.h"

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
        fs::path ThumbPath(const std::string& slot) const { return fs::path(SaveDir) / (slot + ".png"); }
        fs::path OldThumbPath(const std::string& slot) const { return fs::path(SaveDir) / (slot + ".bmp"); }   // saves before format 3

        const LevelBase& Base(const std::string& level, PrefabLibrary* prefabs) {
            static const LevelBase empty;
            if (level.empty()) return empty;
            auto it = Bases.find(level);
            if (it != Bases.end()) return it->second;
            LevelBase base;
            if (!ReadLevelBase(Mounts::File(AssetDir, "Scenes/" + level), Resources, prefabs, base))
                ENGINE_WARN("Save games: could not read Scenes/{}; its entities are saved in full", level);
            return Bases.emplace(level, std::move(base)).first->second;
        }
    };

    // Recording and playing replays (Runtime/Replay.h)
    struct GameSession::ReplayRun {
        enum class Mode { Off, RecordPending, Recording, PlayPending, Playing };
        Mode M = Mode::Off;
        Replay Rec;                          // being recorded, or the last one finished (HasRec: not saved yet)
        bool HasRec = false;
        Replay Play;                         // being played
        int Frame = 0;                       // frames recorded / played since the start
        double Time = 0.0;                   // their seconds
        double Acc = 0.0;                    // frames owed at the playback speed
        float Speed = 1.0f;
        int SkipTo = -1;                     // seek: play up to this frame at once
        int Desync = -1;                     // the first frame whose check differed
        std::string Tag;                     // replay.play{ tag }: for the scripts of the replay to read
        size_t NextLevel = 0;                // the next Play.LevelFrames entry
        bool Seeded = false;                 // every Start gets a seed from SeedBase (recording / playing)
        uint32_t SeedBase = 0, SeedCount = 0;
        std::mt19937 Rd{ std::random_device{}() };
        uint32_t NextSeed() {
            if (!Seeded) return Rd();
            uint32_t x = SeedBase + 0x9e3779b9u * ++SeedCount;   // a splitmix-style mix per Start
            x ^= x >> 16; x *= 0x85ebca6bu; x ^= x >> 13; x *= 0xc2b2ae35u; x ^= x >> 16;
            return x;
        }
        bool Busy() const { return M != Mode::Off; }

        // Watching: pause, rewind and a free camera. Rewinding shows the history below (what moved, as it was) going back
        // at RewindSpeed x real time; resuming plays on exactly from there (a seek: the level from its start, then fast).
        bool Paused = false;
        bool Rewinding = false;
        float RewindSpeed = 1.0f;
        double ViewTime = 0.0;               // while rewinding: the moment shown
        double RewindTo = -1.0;              // rewind{ by }: stop there and play on (< 0: until told)
        double PauseLeft = 0.0;              // pause{ for }: real seconds until it plays on (0: until told)
        int Rewinds = 0;                     // rewinds played on from (this viewing)
        // The history: about 30 samples a second of replay time, each the local transform (and animator state) of every
        // entity that has moved since the replay began (by IDComponent: a seek restarts the level with the same IDs)
        struct Pose {
            uint64_t Id = 0;
            glm::vec3 Position{ 0.0f }, Rotation{ 0.0f }, Scale{ 1.0f };
            bool Anim = false;
            std::string Clip, ActiveClip, FadeFrom;
            float Time = 0.0f, FadeFromTime = 0.0f, Fade = 1.0f;
            std::vector<AnimGraphLayerState> Layers;
            std::unordered_map<std::string, float> Params;
        };
        struct Sample { double Time = 0.0; std::vector<Pose> Poses; };
        std::map<int, Sample> History;       // by frame
        std::unordered_map<uint64_t, glm::mat3> Baseline;   // each entity's local placement when first seen (position / rotation / scale rows)
        std::unordered_set<uint64_t> Tracked;                // ... and those that have left it since
        std::unordered_set<int> Buckets;
        static constexpr size_t kMaxSamples = 30 * 300;      // five minutes
        // The free camera (live keys / mouse / pad, not the replay's): flies while a replay plays, paused or rewinding
        bool FreeCam = false;
        glm::vec3 CamPos{ 0.0f };
        float CamYaw = 0.0f, CamPitch = 0.0f, CamFov = 60.0f;
        bool SimFly = false;                 // replay.fly{}: instead of the devices (tests)
        glm::vec3 FlyMove{ 0.0f };           // right, up, forward (-1..1)
        glm::vec2 FlyLook{ 0.0f };           // yaw, pitch radians a second
        glm::vec2 LastMouse{ 0.0f };
        bool MouseLooking = false;
        void ClearHistory() { History.clear(); Baseline.clear(); Tracked.clear(); Buckets.clear(); }
        glm::quat CamRotation() const {
            return glm::angleAxis(CamYaw, glm::vec3(0, 1, 0)) * glm::angleAxis(CamPitch, glm::vec3(1, 0, 0));
        }
    };

    namespace {
        // Note what moved this frame into the replay's history (at most ~30 samples a second of replay time; a frame
        // sampled already, e.g. when a seek plays through it again, is kept)
        void SampleHistory(GameSession::ReplayRun& R, Scene& scene) {
            const int bucket = (int)std::floor(R.Time * 30.0);   // one sample per 1/30 s of replay time (kept across seeks)
            if (R.History.count(R.Frame) || !R.Buckets.insert(bucket).second) return;
            auto& reg = scene.Registry();
            GameSession::ReplayRun::Sample s;
            s.Time = R.Time;
            for (auto [e, id, t] : reg.view<IDComponent, TransformComponent>().each()) {
                const glm::mat3 now(t.Position, t.Rotation, t.Scale);
                auto b = R.Baseline.find(id.ID);
                if (b == R.Baseline.end()) { R.Baseline.emplace(id.ID, now); continue; }
                if (!R.Tracked.count(id.ID)) {
                    if (b->second == now) continue;
                    R.Tracked.insert(id.ID);
                }
                GameSession::ReplayRun::Pose p;
                p.Id = id.ID; p.Position = t.Position; p.Rotation = t.Rotation; p.Scale = t.Scale;
                if (const auto* an = reg.try_get<AnimatorComponent>(e)) {
                    p.Anim = true;
                    p.Clip = an->Clip; p.ActiveClip = an->ActiveClip; p.FadeFrom = an->FadeFrom;
                    p.Time = an->Time; p.FadeFromTime = an->FadeFromTime; p.Fade = an->Fade;
                    p.Layers = an->GraphLayers; p.Params = an->Params;
                }
                s.Poses.push_back(std::move(p));
            }
            R.History[R.Frame] = std::move(s);
            while (R.History.size() > GameSession::ReplayRun::kMaxSamples) R.History.erase(R.History.begin());
        }

        // Show the moment t from the history: the samples either side, placements blended (rotations as Euler angles
        // are blended along the shorter way per axis), animators set as sampled before, then posed with no time passing
        void ShowHistory(GameSession::ReplayRun& R, Scene& scene, double t) {
            if (R.History.empty()) return;
            auto hi = R.History.begin();
            while (hi != R.History.end() && hi->second.Time < t) ++hi;
            auto lo = hi;
            if (hi == R.History.end()) { --hi; lo = hi; }
            else if (hi != R.History.begin() && hi->second.Time > t) --lo;
            const double span = hi->second.Time - lo->second.Time;
            const float k = span > 1e-9 ? (float)std::clamp((t - lo->second.Time) / span, 0.0, 1.0) : 0.0f;
            std::unordered_map<uint64_t, const GameSession::ReplayRun::Pose*> next;
            for (const auto& p : hi->second.Poses) next[p.Id] = &p;
            std::unordered_set<uint64_t> shown;
            for (const auto& a : lo->second.Poses) {
                const entt::entity e = scene.FindByID(a.Id);
                if (e == entt::null) continue;
                shown.insert(a.Id);
                auto n = next.find(a.Id);
                const auto& b = n != next.end() ? *n->second : a;
                auto& tr = scene.Registry().get<TransformComponent>(e);
                tr.Position = glm::mix(a.Position, b.Position, k);
                glm::vec3 d = b.Rotation - a.Rotation;
                for (int i = 0; i < 3; i++) d[i] = std::remainder(d[i], 6.2831853f);
                tr.Rotation = a.Rotation + d * k;
                tr.Scale = glm::mix(a.Scale, b.Scale, k);
                if (auto* an = scene.Registry().try_get<AnimatorComponent>(e); an && a.Anim) {
                    an->Clip = a.Clip; an->ActiveClip = a.ActiveClip; an->FadeFrom = a.FadeFrom;
                    an->Time = a.ActiveClip == b.ActiveClip ? glm::mix(a.Time, b.Time, b.Time >= a.Time ? k : 0.0f) : a.Time;
                    an->FadeFromTime = a.FadeFromTime; an->Fade = a.Fade;
                    an->GraphLayers = a.Layers; an->Params = a.Params;
                }
                if (auto* mr = scene.Registry().try_get<MeshRendererComponent>(e)) mr->Hidden = false;
            }
            // Tracked entities missing from the sample didn't exist yet then (spawned later): hidden
            for (uint64_t id : R.Tracked) {
                if (shown.count(id)) continue;
                const entt::entity e = scene.FindByID(id);
                if (e == entt::null) continue;
                if (auto* mr = scene.Registry().try_get<MeshRendererComponent>(e)) mr->Hidden = true;
            }
            scene.UpdateAnimations(0.0f);
        }
    }

    GameSession::GameSession(Scene& scene, const std::string& assetDir, const std::string& engineDir, const ResourceRegistry& resources)
        : m_Scene(scene) {
        m_Replay = std::make_unique<ReplayRun>();
        m_Physics = std::make_unique<PhysicsWorld>();
        m_Nav = std::make_unique<NavGrid>();
        m_NavMesh = std::make_unique<NavMesh>();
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
        // Vehicle sounds: the engine's rpm and the driver's throttle, and how much the tyres slide or spin
        m_Audio->SetVehicleQuery([this](entt::entity e, AudioVehicleInput& out) {
            if (!m_Running || !m_Scene.Registry().valid(e)) return false;
            const VehicleState s = m_Physics->GetVehicleState(e);
            if (!s.Active) return false;
            const auto& v = m_Scene.Registry().get<VehicleComponent>(e);
            out.Rpm = std::clamp((s.Rpm - s.MinRpm) / std::max(v.MaxRpm - s.MinRpm, 100.0f), 0.0f, 1.0f);
            out.Throttle = std::clamp(std::fabs(v.Throttle), 0.0f, 1.0f);
            // Jolt's slips are a ratio to the ground speed and an angle: as sliding speeds (m/s) they mean the same at any
            // speed (a ratio is huge whenever the car barely moves). Squeal from 1 m/s of sliding, full at 4: sideways, and
            // along only for wheels locked under braking. Not wheelspin: on an open differential one lightly loaded rear
            // wheel spins at the slightest torque in this simulation (at 120 N*m too), which would squeal at every start.
            const float speed = std::fabs(s.Speed);
            const bool braking = (v.Brake > 0.0f || v.Handbrake > 0.0f) && v.Throttle <= 0.0f;
            float skid = 0.0f;
            for (size_t i = 0; i < s.LateralSlip.size(); i++) {
                if (!s.Contact[i]) continue;
                const float lon = braking ? std::min(std::fabs(s.LongitudinalSlip[i]), 1.0f) * speed : 0.0f;
                const float lat = speed * std::sin(std::min(std::fabs(s.LateralSlip[i]), 1.5707963f));
                skid = std::max(skid, std::clamp((std::sqrt(lon * lon + lat * lat) - 1.0f) / 3.0f, 0.0f, 1.0f));
            }
            out.Skid = skid;
            return true;
        });
        m_Scripts->SetResources(resources);
        m_Scripts->SetPrefabs(m_Prefabs.get());
        m_Scripts->SetNavigation(m_Nav.get());
        m_Scripts->SetNavMesh(m_NavMesh.get());
        m_Scripts->SetFog(m_Fog.get());
        m_Scripts->SetHost(this);
        m_Campaign = std::make_unique<Campaign>();
        m_Campaign->AssetDir = assetDir;
        m_Campaign->Resources = resources;
        m_Streams = std::make_unique<LevelStreamer>(m_Scene, assetDir, m_Campaign->Resources, m_Prefabs.get());
        m_Net = std::make_unique<NetSession>();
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
        m_NavMesh->Clear();
        m_MeshPending.clear();
        m_Scripts->SetNavMeshSettings(m_Scene.NavMeshConfig);   // the lazy bake uses the scene's settings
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
        {   // the same rolls (and IDs of spawned entities) when a replay plays this Start again
            const bool seeded = m_Replay->Seeded;
            const uint32_t seed = m_Replay->NextSeed();
            m_Scripts->SetRandomSeed(seed);
            if (seeded) m_Scene.SeedIDs(((uint64_t)seed << 32) ^ 0x9e3779b97f4a7c15ull);
            else m_Scene.UnseedIDs();
        }
        m_Scripts->Start(m_Scene);
        m_Scene.EnsureLightmaps(m_Campaign->AssetDir);   // (lightmapped parts stay out of the merged batches)
        m_Scene.BuildStaticBatches();    // after on_create, which may build or change the level
        if (!m_Scene.Music.Track.empty()) {   // the level's music, on the bar (the same track carries on)
            MusicPlayOptions mo;
            mo.Fade = m_Scene.Music.Fade;
            mo.Intensity = m_Scene.Music.Intensity;
            std::string err;
            if (!m_Audio->PlayMusic(m_Scene.Music.Track, mo, &err) && m_Audio->IsReady())
                ENGINE_WARN("Level music: {}", err);
        }
        m_Running = true;
        NetFromEnvironment();
    }

    void GameSession::Stop() {
        m_Scripts->Stop(m_Scene);        // first: on_destroy still sees the scene and its bodies
        m_Audio->StopAll(!m_LevelChanging);   // music carries on into the next level (and restarts)
        m_Scene.ClearStaticBatches();
        m_Nav->Clear();
        m_NavMesh->Clear();
        *m_Fog = FogOfWar{};
        m_Scene.Fog = FogOfWarState{};
        m_Physics->Reset();
        m_NetPredict.clear();
        m_NetPoses.clear();
        m_Streams->Reset();              // what is streamed in stays in the scene (the caller restores or replaces it)
        m_Scene.GroundRay = nullptr;
        m_Scene.Grounded = nullptr;
        m_Scene.UnseedIDs();             // (Start seeds again while a replay records or plays)
        if (!m_LevelChanging && m_Net) { m_Net->Leave("stopped"); m_Net->TakeEvents(); m_NetAcc = 0.0f; }
        if (!m_LevelChanging) {          // the lobby too (a server this game ran as well)
            if (m_Lobby) m_Lobby->Disconnect();
            if (m_LobbyServer) m_LobbyServer->Stop();
            m_LobbyJoinReq = m_LobbyMatchReq = 0;
        }
        m_Running = false;
    }

    bool GameSession::IsRunning() const { return m_Running; }

    void GameSession::Update(float dt, bool singleStep) {
        if (!m_Running) return;
        ReplayRun& R = *m_Replay;
        Campaign& c = *m_Campaign;
        if (R.M == ReplayRun::Mode::Playing) {
            if (R.FreeCam) UpdateFreeCamera(dt);
            // The replay's frames instead of the player: as many as the speed owes (all up to a seek target), but never
            // past one that asked for a restart / load / level change (ApplyPending must carry it out first; a level
            // change waits for the frame it was entered at when recorded)
            const bool seeking = R.SkipTo > R.Frame;
            if (R.Rewinding && !seeking) {           // going back through the history (nothing runs)
                const double from = R.History.empty() ? R.Time : R.History.begin()->second.Time;
                R.ViewTime = std::max({ from, R.RewindTo, R.ViewTime - (double)dt * R.RewindSpeed });
                ShowHistory(R, m_Scene, R.ViewTime);
                if (R.RewindTo >= 0.0 && R.ViewTime <= R.RewindTo + 1e-9) ReplayCall("rewind", { { "rewinding", false } });
                return;
            }
            if (R.Paused && !seeking) {
                if (R.PauseLeft > 0.0 && (R.PauseLeft -= dt) <= 0.0) { R.Paused = false; R.PauseLeft = 0.0; }
                return;
            }
            if (!seeking) R.Acc += R.Speed;
            int ran = 0;
            const int frames = (int)R.Play.Frames.size();
            while (R.Frame < frames && (seeking ? R.Frame < R.SkipTo && ran < 3000 : R.Acc >= 1.0)) {
                if (c.Pending != PendingKind::None) {
                    const bool levelLater = c.Pending == PendingKind::Level && R.NextLevel < R.Play.LevelFrames.size() &&
                        R.Frame < R.Play.LevelFrames[R.NextLevel];
                    if (!levelLater) break;
                }
                const ReplayFrame& f = R.Play.Frames[R.Frame];
                m_Scripts->SetReplayInput(&f.In);
                StepFrame(f.Dt, f.Single);
                m_Scripts->SetReplayInput(nullptr);
                R.Frame++;
                R.Time += f.Single ? 1.0 / 60.0 : f.Dt;
                if (!seeking) R.Acc -= 1.0;
                ran++;
                SampleHistory(R, m_Scene);
                if (R.Frame % Replay::kCheckEvery == 0) {
                    const size_t i = (size_t)(R.Frame / Replay::kCheckEvery - 1);
                    if (i < R.Play.Checks.size() && R.Desync < 0 && ReplayStateHash(m_Scene) != R.Play.Checks[i]) {
                        R.Desync = R.Frame - 1;
                        ENGINE_WARN("Replay {}: the game went its own way at frame {} ({:.2f} s): the scene differs from the recording",
                                    R.Play.Name, R.Desync, R.Time);
                        m_Scripts->EmitEvent("replay_desync", { { "frame", R.Desync }, { "time", R.Time } });
                    }
                }
                if (!m_Running) break;
            }
            if (seeking && R.Frame >= R.SkipTo) { R.SkipTo = -1; R.Acc = 0.0; }
            if (R.Frame >= frames && c.Pending == PendingKind::None) EndPlayback(false);
            return;
        }
        StepFrame(dt, singleStep);
        if (R.M == ReplayRun::Mode::Recording) {
            R.Rec.Frames.push_back(ReplayFrame{ dt, singleStep, m_Scripts->LastInput() });
            R.Frame++;
            R.Time += singleStep ? 1.0 / 60.0 : dt;
            if (R.Frame % Replay::kCheckEvery == 0) R.Rec.Checks.push_back(ReplayStateHash(m_Scene));
        }
    }

    void GameSession::StepFrame(float dt, bool singleStep) {
        const float realDt = singleStep ? 1.0f / 60.0f : dt;
        m_Campaign->PlayTime += realDt;                    // play time is the player's: unscaled
        // scene.time_scale / scene.hitstop slow animation, scripts and physics alike (a single step stays one step)
        const float scale = m_Scripts->AdvanceTimeScale(realDt);
        const float stepDt = singleStep ? realDt : dt * scale;
        AdvanceTimeOfDay(m_Scene.Sky, stepDt);              // the clock (Scene::Sky; the renderer places the sun)
        { PROFILE_SCOPE("Scene update"); m_Scene.OnUpdate(stepDt); }   // Spin / Orbit / animation
        m_Scripts->DispatchAnimationEvents(m_Scene);       // on_anim_event, "sound:" events
        { PROFILE_SCOPE("Network"); NetReceive(realDt); }   // before the scripts: what others did and where their things are
        { PROFILE_SCOPE("Level streaming"); m_Streams->Update(); }   // before the scripts: what streams in starts this frame
        { PROFILE_SCOPE("Scripts"); m_Scripts->Update(m_Scene, stepDt); }   // Lua on_update
        { PROFILE_SCOPE("Network prediction"); NetPredict(stepDt); }   // host-moved entities: inputs, simulation, corrections
        { PROFILE_SCOPE("Physics"); m_Physics->Step(m_Scene, stepDt, singleStep); }   // physics overrides dynamic transforms
        { PROFILE_SCOPE("Navigation"); UpdateNavigation(realDt); }
        m_Scripts->DispatchCollisions(m_Scene);            // on_collision_* / on_trigger_*
        { PROFILE_SCOPE("Audio"); m_Audio->Update(m_Scene, realDt); }   // entity sounds follow their transforms (occlusion: real time)
        NetRecordHistory();                                // where networked things were (lag compensation)
        NetSendStates(realDt);                             // where this peer's things ended up
        if (m_Scripts->ConsumeRestartRequest()) m_Campaign->Pending = PendingKind::Restart;   // scene.restart(): next frame (a replay plays it too)
    }

    // Level geometry changed (static bodies added, removed or moved; NavObstacle bodies moving): bake those parts of the
    // grid and the navigation mesh again. Changes are gathered and done together at most every RebakeInterval seconds (a
    // door swinging open is a few re-bakes, the last one where it stopped); boxes that touch are merged into one.
    namespace {
        void MergeBoxes(std::vector<std::pair<glm::vec3, glm::vec3>>& boxes, float gap) {
            std::vector<std::pair<glm::vec3, glm::vec3>> merged;
            for (const auto& b : boxes) {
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
            boxes = std::move(merged);
        }
    }

    void GameSession::UpdateNavigation(float dt) {
        std::vector<std::pair<glm::vec3, glm::vec3>> fresh;
        m_Physics->TakeNavChanges(fresh);
        m_NavTimer += dt;
        m_MeshTimer += dt;
        // the grid
        if (!m_Nav->IsBaked() || !m_Nav->Settings().AutoRebake) m_NavPending.clear();   // (a bake sees it all)
        else {
            m_NavPending.insert(m_NavPending.end(), fresh.begin(), fresh.end());
            if (!m_NavPending.empty() && m_NavTimer >= m_Nav->Settings().RebakeInterval) {
                MergeBoxes(m_NavPending, m_Nav->Settings().CellSize * 2.0f);
                for (const auto& b : m_NavPending) m_Nav->Rebake(*m_Physics, b.first, b.second);
                m_NavPending.clear();
                m_NavTimer = 0.0f;
            }
        }
        // the navigation mesh (whole tiles are rebuilt, so boxes within a tile of each other merge)
        if (!m_NavMesh->IsBaked() || !m_NavMesh->Settings().AutoRebake) m_MeshPending.clear();
        else {
            m_MeshPending.insert(m_MeshPending.end(), fresh.begin(), fresh.end());
            if (!m_MeshPending.empty() && m_MeshTimer >= m_NavMesh->Settings().RebakeInterval) {
                const NavMeshSettings& s = m_NavMesh->Settings();
                MergeBoxes(m_MeshPending, s.CellSize * s.TileSize);
                for (const auto& b : m_MeshPending) m_NavMesh->Rebake(*m_Physics, b.first, b.second);
                m_MeshPending.clear();
                m_MeshTimer = 0.0f;
            }
        }
    }

    void GameSession::SetPaused(bool paused) { m_Audio->SetPaused(paused); }

    // ------------------------------------------------------------------ campaign
    void GameSession::NewGame(const std::string& levelFile) {
        Campaign& c = *m_Campaign;
        if (m_Replay->M == ReplayRun::Mode::Recording) FinishRecording();   // (kept: it can still be saved)
        else if (m_Replay->Busy()) EndPlayback(true);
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

    void GameSession::SetSaveDirectory(const std::string& dir) {
        m_Campaign->SaveDir = dir;
        SyncCloudSaves();          // saves made on another computer come down (newer ones of ours go up)
    }

    json GameSession::SyncCloudSaves() {
        const std::string& dir = m_Campaign->SaveDir;
        if (dir.empty() || !Online::CloudSaves() || !Online::CloudAvailable()) return nullptr;
        const Online::SyncResult r = Online::SyncFolder(dir, "saves/", [](const std::string& n) {
            const std::string ext = fs::path(n).extension().string();
            return n != "settings.json" && (ext == ".json" || ext == ".png");   // slots and their pictures
        });
        if (r.Downloaded || r.Uploaded || !r.Errors.empty())
            ENGINE_INFO("Cloud saves: {} down, {} up{}", r.Downloaded, r.Uploaded, r.Errors.empty() ? "" : " (" + r.Errors.front() + ")");
        return { { "downloaded", r.Downloaded }, { "uploaded", r.Uploaded }, { "errors", r.Errors } };
    }
    void GameSession::SetThumbnailSource(ThumbnailSource source) { m_Thumbnail = std::move(source); }

    namespace {
        std::string Utf8(const std::u8string& s) { return std::string(s.begin(), s.end()); }
        constexpr int kSaveVersion = 3;   // 2: levels (file hashes), meta, thumbnails beside the save; 3: gameVersion, PNG thumbnails

        // The engine's own steps from older save formats to kSaveVersion (each one version up). The game's own data is
        // brought up by its scripts afterwards (saves.migration, ScriptEngine::MigrateSave).
        void UpgradeSaveFormat(json& save) {
            int v = save.value("version", 1);
            if (v < 2) {                     // 1 -> 2: no level hashes (never outdated), no meta
                if (!save.contains("levels")) save["levels"] = json::object();
                v = 2;
            }
            if (v < 3) {                     // 2 -> 3: the game's data version (0 = before the game numbered its saves)
                if (!save.contains("gameVersion")) save["gameVersion"] = 0;
                v = 3;
            }
            save["version"] = std::max(v, save.value("version", 1));
        }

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
                if (!hash.is_string() || SceneFileHash(Mounts::File(assetDir, "Scenes/" + level)) != hash.get<std::string>()) out.push_back(level);
            return out;
        }
    }
    const std::string& GameSession::SaveDirectory() const { return m_Campaign->SaveDir; }
    bool GameSession::SceneReplaced() const { return m_Campaign->Replaced; }
    std::string GameSession::CurrentLevel() const { return m_Campaign->Level; }
    std::string GameSession::LevelEntry() const { return m_Campaign->Entry; }
    bool GameSession::Arrived() const { return m_Campaign->Arrived; }
    float GameSession::PlayTime() const { return m_Campaign->PlayTime; }

    void GameSession::RequestRestart() {
        // The app's restart (the pause menu): not part of the recorded play, so it ends a recording or a replay
        if (m_Replay->M == ReplayRun::Mode::Recording) FinishRecording();
        else if (m_Replay->Busy()) EndPlayback(true);
        m_Campaign->Pending = PendingKind::Restart;
    }

    void GameSession::RequestLevel(const std::string& scene, const std::string& entry, const std::vector<uint64_t>& carry) {
        Campaign& c = *m_Campaign;
        // Levels for everyone: a connected client goes where the host goes ("$level"), not where its scripts ask;
        // the host tells everyone where it goes
        if (m_Net && m_Net->GetStatus() == NetSession::Status::Connected && !m_NetFollowing) {
            if (!m_NetWarnedChange) ENGINE_WARN("level.change: a client follows the host's level ('{}' ignored)", scene);
            m_NetWarnedChange = true;
            return;
        }
        if (m_Net && m_Net->IsServer() && !m_Net->Peers().empty())
            m_Net->Send(NetSession::kAll, "$level", { { "s", scene }, { "e", entry } });
        c.Pending = PendingKind::Level;
        c.PendingLevel = scene;
        c.PendingEntry = entry;
        c.PendingCarry = carry;
        c.PendingFile = PreloadLevel(scene) ? Mounts::File(c.AssetDir, "Scenes/" + scene) : std::string();
    }

    // Read a level's files ahead on worker threads (Runtime/AssetPrefetch); level.change waits for it
    bool GameSession::PreloadLevel(const std::string& scene) {
        Campaign& c = *m_Campaign;
        const std::string file = Mounts::File(c.AssetDir, "Scenes/" + scene);
        std::error_code ec;
        if (scene.empty() || !fs::is_regular_file(file, ec)) return false;
        if (AssetPrefetch::Enabled())
            AssetPrefetch::Start(file, AssetPrefetch::SourcesFrom(c.Resources));
        return true;
    }

    bool GameSession::LevelPending() const { return m_Campaign->Pending == PendingKind::Level; }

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
                if (PreloadLevel(level)) c.PendingFile = Mounts::File(c.AssetDir, "Scenes/" + level);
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
                      { "gameVersion", m_Scripts->GameSaveVersion() },
                      { "level", c.Level }, { "entry", c.Entry }, { "game", game },
                      { "current", std::move(current) }, { "visited", c.Visited } };
        if (!meta.is_null()) root["meta"] = meta;
        {   // each level's scene file as it was, so a load can tell when the game was changed since
            json levels = json::object();
            auto note = [&](const std::string& level) {
                if (level.empty() || levels.contains(level)) return;
                const std::string h = SceneFileHash(Mounts::File(c.AssetDir, "Scenes/" + level));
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
            if (!(m_Thumbnail && m_Thumbnail(px, tw, th, 320) && tw > 0 && th > 0 &&
                  WritePng(Utf8(thumb.u8string()), px.data(), (uint32_t)tw, (uint32_t)th)))
                fs::remove(thumb, ec);                   // never keep an older save's picture
            fs::remove(c.OldThumbPath(slot), ec);        // (nor a BMP from before format 3)
        }
        if (Online::CloudSaves() && Online::CloudAvailable()) {   // the cloud gets the same files (Steam Remote Storage)
            bool ok = Online::CloudUpload(Utf8(path.u8string()), "saves/" + slot + ".json");
            const fs::path thumb = c.ThumbPath(slot);
            if (fs::exists(thumb, ec)) ok = Online::CloudUpload(Utf8(thumb.u8string()), "saves/" + slot + ".png") && ok;
            else Online::CloudDelete("saves/" + slot + ".png");
            if (!ok) ENGINE_WARN("Saved the game, but not to the cloud ({})", slot);
        }
        ENGINE_INFO("Saved the game to {} ({})", path.string(), name);
        return true;
    }

    bool GameSession::DeleteSave(const std::string& slot) {
        if (!ValidSlot(slot) || m_Campaign->SaveDir.empty()) return false;
        if (Online::CloudSaves() && Online::CloudAvailable()) {
            Online::CloudDelete("saves/" + slot + ".json");
            Online::CloudDelete("saves/" + slot + ".png");
        }
        std::error_code ec;
        fs::remove(m_Campaign->ThumbPath(slot), ec);
        fs::remove(m_Campaign->OldThumbPath(slot), ec);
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
            const int gameVersion = j.value("gameVersion", 0), current = m_Scripts->GameSaveVersion();
            e["game_version"] = gameVersion;             // the game's data version it was saved with (saves.version)
            e["migrate"] = gameVersion < current;        // older: saves.migration steps run when it loads
            e["newer_game"] = gameVersion > current;     // a newer game's save: won't load
            fs::path thumb = c.ThumbPath(slot);
            int tw = 0, th = 0;
            bool pic = PngSize(Utf8(thumb.u8string()), tw, th);
            if (!pic) { thumb = c.OldThumbPath(slot); pic = BmpSize(Utf8(thumb.u8string()), tw, th); }   // before format 3
            if (pic) {                                    // "file:<path>?<time>": ui.image shows it; the time renews it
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

    json GameSession::ReadSave(const std::string& slot) const {
        json save;
        if (!ValidSlot(slot) || m_Campaign->SaveDir.empty() || !ReadJson(m_Campaign->SlotPath(slot), save)) return nullptr;
        if (save.value("version", 1) <= kSaveVersion) UpgradeSaveFormat(save);
        return save;
    }

    bool GameSession::ApplyPending(SceneSettings& settings) {
        Campaign& c = *m_Campaign;
        // A level change waits until its files are read (the level being left keeps playing meanwhile). A save loads on
        // the next frame as it always did (scripts rely on it), taking what was read so far and reading the rest then.
        ReplayRun& R = *m_Replay;
        if (R.M == ReplayRun::Mode::Playing && c.Pending == PendingKind::Level) {
            // A replay enters a level at the frame the recording did, whatever the files' reading takes
            if (R.NextLevel < R.Play.LevelFrames.size() && R.Frame < R.Play.LevelFrames[R.NextLevel]) return false;
        }
        else if (c.Pending == PendingKind::Level && m_Running && !c.PendingFile.empty() &&
            AssetPrefetch::Progress(c.PendingFile) >= 0.0f && !AssetPrefetch::Ready(c.PendingFile))
            return false;
        const PendingKind what = c.Pending;
        c.Pending = PendingKind::None;
        c.PendingFile.clear();
        if (what == PendingKind::None || !m_Running) return false;

        json enter, pendingOutdated, pendingMigrated;   // a loaded save whose levels changed since / whose data was migrated
        const ReplayRun::Mode starting = R.M;
        if (what == PendingKind::Restart && starting == ReplayRun::Mode::RecordPending) {
            // A recording starts here: the level as it was entered, the levels visited before and a seed for every Start
            enter = c.EntryState;
            R.Rec = Replay{};
            R.Rec.Entry = enter;
            R.Rec.Visited = c.Visited;
            R.Rec.PlayTime = c.PlayTime;
            R.Rec.Level = enter.value("level", std::string());
            R.Rec.Created = NowString();
            R.Rec.Seed = R.Rd();
            R.HasRec = false;
            R.SeedBase = R.Rec.Seed; R.SeedCount = 0; R.Seeded = true;
            m_Scripts->SetDeterministic(true);
        }
        else if (what == PendingKind::Restart && starting == ReplayRun::Mode::PlayPending) {
            enter = R.Play.Entry;             // where the recording started
            c.Visited = R.Play.Visited;
            c.PlayTime = R.Play.PlayTime;
            R.SeedBase = R.Play.Seed; R.SeedCount = 0; R.Seeded = true;
            m_Scripts->SetDeterministic(true);
        }
        else if (what == PendingKind::Restart) {
            enter = c.EntryState;
        }
        else if (what == PendingKind::Level) {
            if (!fs::exists(Mounts::File(c.AssetDir, "Scenes/" + c.PendingLevel))) {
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
            UpgradeSaveFormat(save);
            {   // the game's own data: its scripts' saves.migration steps, run now while the scripts that registered them run
                const int from = save.value("gameVersion", 0), to = m_Scripts->GameSaveVersion();
                if (from > to) {
                    ENGINE_ERROR("Save {} was made by a newer version of the game (its data version {}, this one is {})", c.PendingSlot, from, to);
                    return false;
                }
                if (from < to) {
                    std::string error;
                    if (!m_Scripts->MigrateSave(save, from, error)) {
                        ENGINE_ERROR("Save {} couldn't be brought from version {} to {}: {}", c.PendingSlot, from, to, error);
                        return false;
                    }
                    ENGINE_INFO("Save {}: brought its data from version {} to {}", c.PendingSlot, from, to);
                    pendingMigrated = { { "slot", c.PendingSlot }, { "from", from }, { "to", to } };
                }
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
        if (starting == ReplayRun::Mode::RecordPending && what == PendingKind::Restart) {
            R.M = ReplayRun::Mode::Recording;
            R.Frame = 0; R.Time = 0.0;
            ENGINE_INFO("Recording a replay of {}", R.Rec.Level.empty() ? std::string("(unsaved scene)") : R.Rec.Level);
        }
        else if (starting == ReplayRun::Mode::PlayPending && what == PendingKind::Restart) {
            R.M = ReplayRun::Mode::Playing;
            R.Frame = 0; R.Time = 0.0; R.Acc = 0.0; R.NextLevel = 0; R.Desync = -1;
            ENGINE_INFO("Playing the replay {} ({} frames, {:.1f} s)", R.Play.Name, R.Play.Frames.size(), R.Play.Length());
        }
        else if (what == PendingKind::Level) {
            if (R.M == ReplayRun::Mode::Recording) R.Rec.LevelFrames.push_back(R.Frame);
            else if (R.M == ReplayRun::Mode::Playing) R.NextLevel++;
        }
        if (entered && !pendingOutdated.is_null()) m_Scripts->EmitEvent("save_outdated", pendingOutdated);   // after Start: the new scripts get it
        if (entered && !pendingMigrated.is_null()) m_Scripts->EmitEvent("save_migrated", pendingMigrated);
        return entered;
    }

    // Replace the scene: the level's file, then its saved differences and the carried entities, then
    // Start with the scripts' state to restore. enter = { level, entry, diff, carried, restore, loading }.
    bool GameSession::EnterLevel(const json& enter, SceneSettings& settings) {
        Campaign& c = *m_Campaign;
        const std::string level = enter.value("level", std::string());
        m_LevelChanging = true;
        Stop();
        bool ok = true;
        if (!level.empty())
            ok = SceneSerializer(m_Scene, c.Resources, m_Prefabs.get()).Load(Mounts::File(c.AssetDir, "Scenes/" + level), &settings);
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
        m_LevelChanging = false;
        ENGINE_INFO("Entered level {}{}", level.empty() ? std::string("(unsaved scene)") : level,
            c.Entry.empty() ? std::string() : " at " + c.Entry);
        return ok;
    }

    // ------------------------------------------------------------------ cameras, listener, parts
    void GameSession::UpdateFreeCamera(float dt) {
        ReplayRun& R = *m_Replay;
        dt = std::clamp(dt, 0.0f, 0.1f);
        glm::vec3 move(0.0f);
        glm::vec2 look(0.0f);
        float boost = 1.0f;
        if (R.SimFly) { move = R.FlyMove; look = R.FlyLook * dt; }
        else {
            auto key = [](int k) { return Input::IsKeyDown(k) ? 1.0f : 0.0f; };
            move.z += key(Key::W) - key(Key::S);
            move.x += key(Key::D) - key(Key::A);
            move.y += key(Key::E) - key(Key::Q);
            if (Input::IsKeyDown(Key::LeftShift)) boost = 4.0f;
            const GamepadState& pad = Input::Gamepad();
            if (pad.Connected) {
                auto dz = [](float v) { return std::abs(v) < 0.15f ? 0.0f : v; };
                move.x += dz(pad.Axes[Pad::LeftX]);
                move.z += dz(pad.Axes[Pad::LeftY]);
                move.y += dz(pad.Axes[Pad::RT]) - dz(pad.Axes[Pad::LT]);
                look += glm::vec2(-dz(pad.Axes[Pad::RightX]), dz(pad.Axes[Pad::RightY])) * 2.0f * dt;
                if (pad.Buttons[Pad::LS]) boost = 4.0f;
            }
            const auto [mx, my] = Input::GetMousePosition();
            if (Input::IsMouseButtonDown(Mouse::Right)) {      // right-drag looks round
                if (R.MouseLooking) look += glm::vec2(-(mx - R.LastMouse.x), -(my - R.LastMouse.y)) * 0.003f;
                R.MouseLooking = true;
            }
            else R.MouseLooking = false;
            R.LastMouse = glm::vec2(mx, my);
        }
        R.CamYaw += look.x;
        R.CamPitch = std::clamp(R.CamPitch + look.y, -1.55f, 1.55f);
        const glm::quat q = R.CamRotation();
        R.CamPos += (q * glm::vec3(1, 0, 0) * move.x + glm::vec3(0, 1, 0) * move.y + q * glm::vec3(0, 0, -1) * move.z) * (6.0f * boost * dt);
    }

    GameSession::ReplayView GameSession::GetReplayView() const {
        const ReplayRun& R = *m_Replay;
        ReplayView v;
        v.Active = R.M == ReplayRun::Mode::Playing || R.M == ReplayRun::Mode::PlayPending;
        if (!v.Active) return v;
        v.Paused = R.Paused; v.Rewinding = R.Rewinding; v.FreeCamera = R.FreeCam;
        v.Seeking = R.SkipTo > R.Frame || R.M == ReplayRun::Mode::PlayPending;
        v.Time = R.Rewinding ? R.ViewTime : R.Time;
        v.Length = R.Play.Length();
        v.HistoryFrom = R.History.empty() ? R.Time : R.History.begin()->second.Time;
        v.Speed = R.Speed;
        v.Name = R.Play.Name;
        return v;
    }

    bool GameSession::UpdateGameCamera(Camera& camera, float aspect) const {
        const ReplayRun& R = *m_Replay;
        if (R.FreeCam && (R.M == ReplayRun::Mode::Playing || R.M == ReplayRun::Mode::PlayPending)) {
            camera.SetAspect(aspect);
            camera.SetLens(R.CamFov, 0.1f, 2000.0f);
            camera.SetPose(R.CamPos, R.CamRotation());
            return true;
        }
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
    NavMesh& GameSession::NavigationMesh() { return *m_NavMesh; }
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

    // ------------------------------------------------------------------ replays
    void GameSession::FinishRecording() {
        ReplayRun& R = *m_Replay;
        if (R.M != ReplayRun::Mode::Recording && R.M != ReplayRun::Mode::RecordPending) return;
        const bool had = R.M == ReplayRun::Mode::Recording;
        R.M = ReplayRun::Mode::Off;
        R.Seeded = false;
        m_Scripts->SetDeterministic(false);
        R.HasRec = had;
        m_Scene.UnseedIDs();
        if (had) ENGINE_INFO("Recorded a replay: {} frames, {:.1f} s", R.Rec.Frames.size(), R.Rec.Length());
    }

    void GameSession::EndPlayback(bool stopped) {
        ReplayRun& R = *m_Replay;
        if (R.M != ReplayRun::Mode::Playing && R.M != ReplayRun::Mode::PlayPending) return;
        const bool played = R.M == ReplayRun::Mode::Playing;
        R.M = ReplayRun::Mode::Off;
        R.Seeded = false;
        R.SkipTo = -1;
        R.Paused = R.Rewinding = R.FreeCam = R.SimFly = false;
        R.ClearHistory();
        m_Scripts->SetReplayInput(nullptr);
        m_Scene.UnseedIDs();
        m_Scripts->SetDeterministic(false);
        if (!played) return;
        ENGINE_INFO("Replay {} {} at frame {}{}", R.Play.Name, stopped ? "stopped" : "ended", R.Frame,
                    R.Desync >= 0 ? " (it went its own way at frame " + std::to_string(R.Desync) + ")" : std::string());
        m_Scripts->EmitEvent("replay_ended", { { "name", R.Play.Name }, { "frames", R.Frame }, { "desync", R.Desync }, { "stopped", stopped } });
    }

    json GameSession::ReplayCall(const std::string& op, const json& args) {
        ReplayRun& R = *m_Replay;
        Campaign& c = *m_Campaign;
        using Mode = ReplayRun::Mode;
        const fs::path dir = fs::path(c.SaveDir) / "Replays";
        auto pathOf = [&](const std::string& name) { return dir / (name + ".mdbreplay"); };
        auto save = [&](const json& a) -> json {
            const std::string name = a.value("save", std::string());
            if (!ValidSlot(name)) return { { "error", "a replay name is 1..40 letters, digits, _ or -" } };
            if (!R.HasRec) return { { "error", "no recording to save" } };
            if (c.SaveDir.empty()) return { { "error", "no save directory" } };
            R.Rec.Name = name;
            if (a.contains("meta")) R.Rec.Meta = a["meta"];
            std::error_code ec;
            fs::create_directories(dir, ec);
            const fs::path file = pathOf(name), tmp = file.string() + ".tmp";
            {
                std::ofstream out(tmp, std::ios::binary);
                if (!out) return { { "error", "can't write " + file.string() } };
                out << R.Rec.ToJson().dump();
            }
            fs::rename(tmp, file, ec);
            if (ec) { fs::remove(tmp, ec); return { { "error", "can't replace " + file.string() } }; }
            ENGINE_INFO("Saved the replay {} ({} frames)", file.string(), R.Rec.Frames.size());
            return { { "path", file.generic_string() } };
        };

        if (op == "state") {
            const bool rec = R.M == Mode::Recording || R.M == Mode::RecordPending;
            const Replay& r = rec ? R.Rec : R.Play;
            const char* mode = R.M == Mode::Recording ? "recording" : R.M == Mode::Playing ? "playing" : R.M == Mode::Off ? "off" : "starting";
            json s = { { "mode", mode }, { "frame", R.Frame }, { "time", R.Rewinding ? R.ViewTime : R.Time }, { "speed", R.Speed }, { "desync", R.Desync },
                       { "recorded", R.HasRec ? (int)R.Rec.Frames.size() : 0 }, { "seeking", R.SkipTo > R.Frame },
                       { "paused", R.Paused }, { "rewinding", R.Rewinding }, { "free_camera", R.FreeCam }, { "rewinds", R.Rewinds },
                       { "history_from", R.History.empty() ? R.Time : R.History.begin()->second.Time }, { "samples", (int)R.History.size() } };
            if (R.M != Mode::Off) {
                s["frames"] = (int)r.Frames.size();
                s["length"] = rec ? R.Time : (double)r.Length();
                s["name"] = r.Name; s["level"] = r.Level; s["created"] = r.Created; s["meta"] = r.Meta; s["tag"] = rec ? "" : R.Tag;
            }
            else { s["frames"] = 0; s["length"] = 0.0; }
            return s;
        }
        if (op == "record") {               // (on_create may ask, before the session counts as running: the restart comes later)
            if (R.Busy()) return { { "error", R.M == Mode::Recording ? "already recording" : "a replay is playing" } };
            R.M = Mode::RecordPending;
            c.Pending = PendingKind::Restart;     // records from the level's start (next frame)
            return json::object();
        }
        if (op == "stop_record") {
            if (R.M != Mode::Recording && R.M != Mode::RecordPending) return { { "error", "not recording" } };
            FinishRecording();
            json r = { { "frames", (int)R.Rec.Frames.size() }, { "length", R.Rec.Length() } };
            if (args.contains("save")) {
                json s = save(args);
                if (s.contains("error")) return s;
                r["path"] = s["path"];
            }
            else if (args.contains("meta")) R.Rec.Meta = args["meta"];
            return r;
        }
        if (op == "save") return save(args);
        if (op == "play") {
            if (R.M == Mode::Recording || R.M == Mode::RecordPending) return { { "error", "recording: stop it first" } };
            const std::string name = args.value("name", std::string());
            if (!ValidSlot(name)) return { { "error", "a replay name is 1..40 letters, digits, _ or -" } };
            json j;
            if (!ReadJson(pathOf(name), j)) return { { "error", "can't read " + pathOf(name).generic_string() } };
            Replay rp;
            std::string err;
            if (!rp.FromJson(j, err)) return { { "error", name + ": " + err } };
            rp.Name = name;
            R.Play = std::move(rp);
            R.ClearHistory();
            R.Paused = R.Rewinding = false;
            R.Rewinds = 0; R.RewindTo = -1.0; R.PauseLeft = 0.0;
            R.Speed = std::clamp(args.value("speed", 1.0f), 0.05f, 16.0f);
            R.Tag = args.value("tag", std::string());
            R.SkipTo = -1;
            if (args.contains("from")) {
                const double to = args["from"].get<double>();
                double t = 0.0;
                int f = 0;
                while (f < (int)R.Play.Frames.size() && t < to) { t += R.Play.Frames[f].Single ? 1.0 / 60.0 : R.Play.Frames[f].Dt; f++; }
                R.SkipTo = f;
            }
            R.M = Mode::PlayPending;
            c.Pending = PendingKind::Restart;
            return json::object();
        }
        if (op == "stop") {
            if (R.M == Mode::Playing || R.M == Mode::PlayPending) EndPlayback(true);
            return json::object();
        }
        if (op == "seek") {
            if (R.M != Mode::Playing) return { { "error", "no replay is playing" } };
            const double to = args.value("time", 0.0);
            double t = 0.0;
            int f = 0;
            while (f < (int)R.Play.Frames.size() && t < to) { t += R.Play.Frames[f].Single ? 1.0 / 60.0 : R.Play.Frames[f].Dt; f++; }
            R.SkipTo = f;                         // from the start again, then fast up to there
            R.M = Mode::PlayPending;
            c.Pending = PendingKind::Restart;
            m_Scripts->SetReplayInput(nullptr);
            return json::object();
        }
        if (op == "speed") {
            if (args.contains("speed")) R.Speed = std::clamp(args["speed"].get<float>(), 0.05f, 16.0f);
            return { { "speed", R.Speed } };
        }
        if (op == "pause") {                      // { paused }: hold the replay where it is (rewinding stops too)
            if (R.M != Mode::Playing && R.M != Mode::PlayPending) return { { "error", "no replay is playing" } };
            const bool want = args.value("paused", true);
            if (!want && R.Rewinding) return ReplayCall("rewind", { { "rewinding", false } });
            R.Paused = want;
            R.PauseLeft = want ? std::max(0.0, args.value("for", 0.0)) : 0.0;
            return { { "paused", R.Paused } };
        }
        if (op == "rewind") {                     // { rewinding, speed }: go back through what was seen; off = play on from there
            if (R.M != Mode::Playing) return { { "error", "no replay is playing" } };
            if (args.contains("speed")) R.RewindSpeed = std::clamp(args["speed"].get<float>(), 0.05f, 16.0f);
            const bool want = args.value("rewinding", true);
            if (want && !R.Rewinding) {
                R.Rewinding = true; R.ViewTime = R.Time;
                R.RewindTo = args.contains("by") ? std::max(0.0, R.Time - args["by"].get<double>()) : -1.0;
            }
            else if (!want && R.Rewinding) {
                R.Rewinding = false;
                R.RewindTo = -1.0;
                R.Rewinds++;
                const double to = R.ViewTime;
                if (to < R.Time - 1e-6) {             // play on from the moment shown: the level again, fast to there
                    double t = 0.0;
                    int f = 0;
                    while (f < (int)R.Play.Frames.size() && t < to - 1e-9) { t += R.Play.Frames[f].Single ? 1.0 / 60.0 : R.Play.Frames[f].Dt; f++; }
                    R.SkipTo = f;
                    R.M = Mode::PlayPending;
                    c.Pending = PendingKind::Restart;
                    m_Scripts->SetReplayInput(nullptr);
                }
            }
            return { { "rewinding", R.Rewinding }, { "time", R.Rewinding ? R.ViewTime : R.Time } };
        }
        if (op == "free_camera") {                // { on, position, yaw, pitch, fov }: a camera of the watcher's own
            if (args.contains("on")) {
                const bool on = args["on"].get<bool>();
                if (on && (R.M != Mode::Playing && R.M != Mode::PlayPending)) return { { "error", "no replay is playing" } };
                if (on && !R.FreeCam) {             // starts where the game camera is
                    Camera cam;
                    if (UpdateGameCamera(cam, 16.0f / 9.0f)) {
                        R.CamPos = cam.Position;
                        const glm::vec3 f = cam.GetFront();
                        R.CamYaw = std::atan2(-f.x, -f.z);
                        R.CamPitch = std::asin(std::clamp(f.y, -1.0f, 1.0f));
                    }
                }
                R.FreeCam = on;
                if (!on) R.SimFly = false;
            }
            if (args.contains("position")) { const auto& p = args["position"]; R.CamPos = glm::vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>()); }
            if (args.contains("yaw")) R.CamYaw = args["yaw"].get<float>();
            if (args.contains("pitch")) R.CamPitch = std::clamp(args["pitch"].get<float>(), -1.55f, 1.55f);
            if (args.contains("fov")) R.CamFov = std::clamp(args["fov"].get<float>(), 10.0f, 120.0f);
            return { { "on", R.FreeCam }, { "position", { R.CamPos.x, R.CamPos.y, R.CamPos.z } }, { "yaw", R.CamYaw },
                     { "pitch", R.CamPitch }, { "fov", R.CamFov } };
        }
        if (op == "fly") {                        // { move = [right, up, forward], look = [yaw, pitch] a second } or {} = the devices
            if (args.empty()) { R.SimFly = false; return json::object(); }
            R.SimFly = true;
            R.FlyMove = glm::vec3(0.0f); R.FlyLook = glm::vec2(0.0f);
            if (args.contains("move")) { const auto& m = args["move"]; R.FlyMove = glm::vec3(m[0].get<float>(), m[1].get<float>(), m[2].get<float>()); }
            if (args.contains("look")) { const auto& l = args["look"]; R.FlyLook = glm::vec2(l[0].get<float>(), l[1].get<float>()); }
            return json::object();
        }
        if (op == "list") {
            json list = json::array();
            std::vector<std::pair<fs::file_time_type, json>> found;
            std::error_code ec;
            if (fs::is_directory(dir, ec))
                for (const auto& e : fs::directory_iterator(dir, ec)) {
                    if (e.path().extension() != ".mdbreplay") continue;
                    json j;
                    if (!ReadJson(e.path(), j) || j.value("format", std::string()) != "mdb-replay") continue;
                    found.emplace_back(e.last_write_time(ec), json{ { "name", e.path().stem().string() }, { "level", j.value("level", std::string()) },
                        { "length", j.value("length", 0.0) }, { "frames", j.contains("frames") ? (int)j["frames"].size() : 0 },
                        { "created", j.value("created", std::string()) }, { "meta", j.value("meta", json::object()) } });
                }
            std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            for (auto& f : found) list.push_back(std::move(f.second));
            return { { "replays", list } };
        }
        if (op == "delete") {
            const std::string name = args.value("name", std::string());
            if (!ValidSlot(name)) return { { "deleted", false } };
            std::error_code ec;
            return { { "deleted", fs::remove(pathOf(name), ec) } };
        }
        return { { "error", "unknown operation " + op } };
    }

} // namespace Engine
