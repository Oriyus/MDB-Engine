#include "Scripting/ScriptEngine.h"
#include "Core/Mounts.h"
#include "Scripting/ScriptDebugger.h"
#include "Core/Profiler.h"
#include "Scene/Scene.h"
#include "Scene/Entity.h"
#include "Runtime/Sequence.h"
#include "Scene/Components.h"
#include "Scene/Terrain.h"
#include "Animation/AnimGraph.h"
#include "AI/BehaviorTree.h"
#include "AI/Perception.h"
#include "Scene/SceneSerializer.h"
#include "Physics/PhysicsWorld.h"
#include "Audio/AudioEngine.h"
#include "Scene/Prefab.h"
#include "Renderer/Model.h"
#include "Scene/Ragdoll.h"
#include "Renderer/RenderStats.h"
#include "Renderer/Texture.h"
#include "Renderer/TextureCompress.h"
#include "Renderer/Impostor.h"
#include "Renderer/LightClusters.h"
#include "Renderer/OcclusionCulling.h"
#include "Renderer/GpuScene.h"
#include "Scene/Particles.h"
#include "Renderer/GpuParticles.h"
#include "Navigation/NavGrid.h"
#include "Navigation/NavMesh.h"
#include "Navigation/FogOfWar.h"
#include "Runtime/LevelStreaming.h"
#include "Scene/EntityJson.h"          // glm <-> json
#include "Renderer/MaterialAsset.h"
#include "Renderer/ShaderGraph.h"
#include "Runtime/UILayout.h"
#include "Runtime/Localization.h"
#include "Runtime/UIDocument.h"
#include "Runtime/GameDatabase.h"
#include "Runtime/Characters.h"
#include "Runtime/Quests.h"
#include "Scene/Cloth.h"
#include "Core/Input.h"
#include "Core/Rumble.h"
#include "Core/InputMap.h"
#include "Core/SettingsFile.h"
#include "Core/Log.h"
#include "Core/CrashHandler.h"
#include "Runtime/Subtitles.h"
#include "Runtime/Online.h"

#define SOL_ALL_SAFETIES_ON 1
#define SOL_PRINT_ERRORS 0          // errors are reported through the engine log instead
#include <optional>
#include <tuple>
#include <cmath>
#include <sol/sol.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include "Runtime/GameUI.h"
#include <fstream>
#include <array>
#include <random>
#include <set>
#include <stdexcept>
#include "Network/NetSession.h"
#include "Renderer/LightProbeVolumes.h"
#include "Scene/Water.h"
#include "Scene/Spline.h"
#include "Renderer/Mesh.h"
#include "Runtime/TextShaping.h"
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Engine {

    namespace {
        // A bus name from a script; an unknown one is a script error naming the choices
        AudioBus LuaAudioBus(const std::string& name) {
            AudioBus b;
            if (!AudioBusFromName(name, b)) throw std::runtime_error("unknown audio bus '" + name + "' (sfx, music, voice, ui, ambience; master for volumes)");
            return b;
        }

        // A lip sync visemes table { A = { closed = 1 }, D = { open = 0.9 } } (unknown visemes / bad values = errors)
        std::vector<LipSyncViseme> LuaVisemes(const sol::table& t) {
            std::vector<LipSyncViseme> out;
            for (auto& [k, v] : t) {
                const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                if (key.size() != 1 || !LipSync::IsViseme(key[0]))
                    throw std::runtime_error("visemes: unknown viseme '" + key + "' (A, B, C, D, E, F, G, H, X)");
                if (!v.is<sol::table>()) throw std::runtime_error("visemes." + key + " must be a table of shape = weight");
                LipSyncViseme lv;
                lv.Viseme = key[0];
                for (auto& [sk, sv] : v.as<sol::table>()) {
                    if (!sk.is<std::string>() || sv.get_type() != sol::type::number)
                        throw std::runtime_error("visemes." + key + ": entries are shape = weight");
                    lv.Shapes.emplace_back(sk.as<std::string>(), sv.as<float>());
                }
                std::sort(lv.Shapes.begin(), lv.Shapes.end());
                out.push_back(std::move(lv));
            }
            std::sort(out.begin(), out.end(), [](const LipSyncViseme& a, const LipSyncViseme& b) { return a.Viseme < b.Viseme; });
            return out;
        }
        // The model target a viseme shape names: the first of its '|' alternatives the model has (-1: none)
        int LipShapeTarget(const Model& model, const std::string& names) {
            size_t at = 0;
            while (at <= names.size()) {
                const size_t bar = names.find('|', at);
                const std::string one = names.substr(at, bar == std::string::npos ? std::string::npos : bar - at);
                if (const int i = model.FindMorph(one); i >= 0) return i;
                if (bar == std::string::npos) break;
                at = bar + 1;
            }
            return -1;
        }
        const std::vector<std::pair<std::string, float>>& LipShapesOf(const LipSyncComponent& ls, char viseme) {
            for (const auto& v : ls.Visemes) if (v.Viseme == viseme) return v.Shapes;
            return LipSync::DefaultShapes(viseme);
        }

        // What a script sees as an entity. Just a handle: components are looked up on every
        // access, so it can never dangle.
        struct NetTestPeer {                // net.test_peer: a second network peer driven by a script
            std::string Name;
            std::unique_ptr<NetSession> S;
            std::vector<NetEvent> Events;
        };

        struct ScriptEntity {
            entt::entity Handle = entt::null;
            Scene* Owner = nullptr;

            bool Valid() const { return Owner && Owner->Registry().valid(Handle); }

            template<typename T>
            T& Get() const {
                if (!Valid()) throw std::runtime_error("entity no longer exists");
                if (T* c = Owner->Registry().try_get<T>(Handle)) return *c;
                throw std::runtime_error(std::string("entity has no ") + typeid(T).name());
            }
            template<typename T>
            bool Has() const { return Valid() && Owner->Registry().all_of<T>(Handle); }
        };

        // Component views handed out by e.mesh / e.light / e.body
        struct MeshRef  { ScriptEntity E; };

        const char* AlphaModeToString(AlphaMode m) {
            return m == AlphaMode::Cutout ? "cutout" : m == AlphaMode::Blend ? "blend" : "opaque";
        }
        AlphaMode AlphaModeFromString(const std::string& s) {
            if (s == "cutout") return AlphaMode::Cutout;
            if (s == "blend") return AlphaMode::Blend;
            if (s != "opaque") throw std::runtime_error("alpha_mode must be \"opaque\", \"cutout\" or \"blend\"");
            return AlphaMode::Opaque;
        }
        struct LightRef { ScriptEntity E; };
        struct BodyRef  { ScriptEntity E; };
        struct CharRef  { ScriptEntity E; };
        struct CameraRef { ScriptEntity E; };
        struct ProbeRef { ScriptEntity E; };
        struct LightVolumeRef { ScriptEntity E; };
        struct ReverbZoneRef { ScriptEntity E; };
        struct PerceptionRef { ScriptEntity E; };
        struct LipSyncRef { ScriptEntity E; };
        struct WaterRef { ScriptEntity E; };
        struct SplineRef { ScriptEntity E; };
        struct RoadRef { ScriptEntity E; };
        struct NavLinkRef { ScriptEntity E; };
        struct MapMarkerRef { ScriptEntity E; };
        struct DecalRef { ScriptEntity E; };
        struct JointRef { ScriptEntity E; };
        struct RagdollRef { ScriptEntity E; };
        struct AudioRef  { ScriptEntity E; };
        struct AnimatorRef { ScriptEntity E; };
        struct ParticlesRef { ScriptEntity E; };
        struct NpcRef { ScriptEntity E; };
        struct BehaviorRef { ScriptEntity E; };
        struct VehicleRef { ScriptEntity E; };
        struct ClothRef { ScriptEntity E; };
        struct TrailRef { ScriptEntity E; };

        // Six-axis joints: axis names, and one axis's setting from Lua ("locked", "free" or { min, max })
        const char* kSixAxisNames[6] = { "move_x", "move_y", "move_z", "turn_x", "turn_y", "turn_z" };
        void SetSixAxis(JointComponent& jc, int i, const sol::object& v) {
            if (v.is<std::string>()) {
                const std::string m = v.as<std::string>();
                if (m == "locked") jc.SixMode[i] = JointAxisMode::Locked;
                else if (m == "free") jc.SixMode[i] = JointAxisMode::Free;
                else throw std::runtime_error("joint axis " + std::string(kSixAxisNames[i]) + ": '" + m + "' (locked, free or { min, max })");
            }
            else if (v.is<sol::table>()) {
                sol::table t = v.as<sol::table>();
                jc.SixMode[i] = JointAxisMode::Limited;
                jc.SixMin[i] = t.get<sol::optional<float>>(1).value_or(jc.SixMin[i]);
                jc.SixMax[i] = t.get<sol::optional<float>>(2).value_or(jc.SixMax[i]);
            }
            else throw std::runtime_error("joint axis " + std::string(kSixAxisNames[i]) + ": locked, free or { min, max }");
        }
        void SetSixAxes(JointComponent& jc, const sol::table& t) {
            for (auto& [k, v] : t) {
                int i = -1;
                if (k.is<int>()) i = k.as<int>() - 1;
                else if (k.is<std::string>())
                    for (int n = 0; n < 6; n++) if (k.as<std::string>() == kSixAxisNames[n]) i = n;
                if (i < 0 || i > 5) throw std::runtime_error("joint axes: unknown axis (move_x, move_y, move_z, turn_x, turn_y, turn_z)");
                SetSixAxis(jc, i, v);
            }
        }

        // A wheel from Lua: { position, radius, width, suspension = { min, max }, frequency, damping, steer, drive, handbrake, visual }
        VehicleWheel WheelFromLua(const sol::table& t) {
            static const std::set<std::string> known = { "position", "radius", "width", "suspension", "frequency", "damping",
                                                         "steer", "drive", "handbrake", "visual" };
            for (auto& [k, v] : t)
                if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                    throw std::runtime_error("vehicle wheel: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
            VehicleWheel w;
            w.Position = t.get<sol::optional<glm::vec3>>("position").value_or(w.Position);
            w.Radius = std::max(t.get<sol::optional<float>>("radius").value_or(w.Radius), 0.02f);
            w.Width = std::max(t.get<sol::optional<float>>("width").value_or(w.Width), 0.01f);
            if (auto s = t.get<sol::optional<sol::table>>("suspension")) {
                w.SuspensionMin = std::max(s->get<sol::optional<float>>(1).value_or(w.SuspensionMin), 0.0f);
                w.SuspensionMax = std::max(s->get<sol::optional<float>>(2).value_or(w.SuspensionMax), w.SuspensionMin);
            }
            w.SuspensionFrequency = std::max(t.get<sol::optional<float>>("frequency").value_or(w.SuspensionFrequency), 0.1f);
            w.SuspensionDamping = std::max(t.get<sol::optional<float>>("damping").value_or(w.SuspensionDamping), 0.0f);
            w.Steer = t.get<sol::optional<bool>>("steer").value_or(w.Steer);
            w.Drive = t.get<sol::optional<bool>>("drive").value_or(w.Drive);
            w.Handbrake = t.get<sol::optional<bool>>("handbrake").value_or(w.Handbrake);
            if (auto v = t.get<sol::optional<ScriptEntity>>("visual")) {
                if (!v->Valid()) throw std::runtime_error("vehicle wheel: the visual entity no longer exists");
                if (const auto* id = v->Owner->Registry().try_get<IDComponent>(v->Handle)) w.Visual = id->ID;
            }
            return w;
        }

        constexpr int kKeyFirst = 32, kKeyCount = 349;   // GLFW_KEY_SPACE .. GLFW_KEY_LAST
        constexpr int kMouseCount = 8;

        BodyType ParseBodyType(const std::string& s) {
            if (s == "static") return BodyType::Static;
            if (s == "kinematic") return BodyType::Kinematic;
            if (s == "dynamic") return BodyType::Dynamic;
            throw std::runtime_error("unknown body type '" + s + "' (static, dynamic, kinematic)");
        }
        const char* BodyTypeName(BodyType t) {
            return t == BodyType::Static ? "static" : t == BodyType::Kinematic ? "kinematic" : "dynamic";
        }

    } // namespace

    struct ScriptInstance {
        std::string Path;
        sol::environment Env;
        sol::object Self;
        sol::protected_function OnUpdate, OnDestroy;
        sol::protected_function OnCollisionBegin, OnCollisionEnd, OnTriggerEnter, OnTriggerExit, OnAnimEvent;
        sol::protected_function OnSave, OnLoad, OnEvent;
        bool Enabled = true;
    };

    // The explored part of a map (minimap.reveal): kExploredRes x kExploredRes cells over the map picture, 0..255; saved
    // as base64 text in game["$explored"][picture]
    constexpr int kExploredRes = 128;
    static std::string ExploredToText(const std::vector<uint8_t>& cells) {
        static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((cells.size() + 2) / 3 * 4);
        for (size_t i = 0; i < cells.size(); i += 3) {
            const uint32_t b0 = cells[i], b1 = i + 1 < cells.size() ? cells[i + 1] : 0, b2 = i + 2 < cells.size() ? cells[i + 2] : 0;
            const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
            out += k[(v >> 18) & 63]; out += k[(v >> 12) & 63];
            out += i + 1 < cells.size() ? k[(v >> 6) & 63] : '=';
            out += i + 2 < cells.size() ? k[v & 63] : '=';
        }
        return out;
    }
    static std::vector<uint8_t> ExploredFromText(const std::string& s) {
        auto val = [](char c) -> int {
            if (c >= 'A' && c <= 'Z') return c - 'A';
            if (c >= 'a' && c <= 'z') return c - 'a' + 26;
            if (c >= '0' && c <= '9') return c - '0' + 52;
            if (c == '+') return 62;
            if (c == '/') return 63;
            return -1;
        };
        std::vector<uint8_t> out;
        uint32_t acc = 0;
        int bits = 0;
        for (char c : s) {
            const int v = val(c);
            if (v < 0) continue;
            acc = (acc << 6) | (uint32_t)v;
            bits += 6;
            if (bits >= 8) { bits -= 8; out.push_back((uint8_t)((acc >> bits) & 255)); }
        }
        out.resize((size_t)kExploredRes * kExploredRes, 0);
        return out;
    }

    struct ScriptEngine::Impl {
        std::string AssetDir;                   // the project's Assets
        std::string EngineDir;                  // the engine's files (Scripts/Lib)
        PhysicsWorld* Physics = nullptr;
        AudioEngine* Audio = nullptr;
        PrefabLibrary* Prefabs = nullptr;
        NavGrid* Nav = nullptr;
        FogOfWar* Fog = nullptr;
        LevelStreamer* Streams = nullptr;
        nlohmann::json LaterRestore = nlohmann::json::object();     // AddScriptRestore: uid -> on_load data, until used
        ScriptHost* Host = nullptr;
        VideoHost* Video = nullptr;                       // video.* (the Game app; none in the editor)
        std::string SettingsFile;                         // prefs.* are kept in its "prefs" key ("" = in memory only)
        nlohmann::json Prefs = nlohmann::json::object();
        nlohmann::json PendingRestore;                    // SetRestore: applied by the next Start
        bool HasPendingRestore = false, PendingLoading = false;
        nlohmann::json RestoreScripts = nlohmann::json::object();   // uid -> on_load data, during Start
        bool Loading = false;                             // scene.is_loading()
        NavSettings NavConfig;                            // the last nav.bake settings (lazy bakes use them)
        NavMesh* NavM = nullptr;                             // navmesh.*
        NavMeshSettings MeshConfig;                       // lazy navmesh bakes (the scene's settings, or the last navmesh.bake)
        NavMeshSettings SceneMeshConfig;                  // SetNavMeshSettings (Stop goes back to it)
        bool MeshTried = false;                           // a lazy navmesh bake ran
        bool EnsureNavMesh();                             // baked (lazily) and its links in step with the scene
        void GatherNavLinks(std::vector<NavLinkDef>& links, uint64_t& hash);   // the scene's NavLinkComponents
        void BindNavMesh();                               // navmesh.*
        std::unordered_map<uint32_t, float> NavUnits;     // nav.add_unit: entities counted as units for unit avoidance (radius)
        void SyncNavLinks();                              // the scene's NavLinkComponents into the grid (when they changed)
        // Door links (NavLinkComponent::Door): walkers waiting this frame, auto-opening and closing, open / closed events
        struct DoorState {
            float AskedAt = -1.0f;                        // NavClock when a walker asked an auto-open door to open
            float LastUse = -1e9f;                        // a walker waiting at or crossing it
            bool AutoOpened = false;                      // opened by itself (so it closes by itself)
            bool WasOpen = false, Seen = false;           // for the events
            int Waiting = 0, WaitingNow = 0;              // walkers waiting this frame / last frame
        };
        std::unordered_map<entt::entity, DoorState> Doors;
        float NavClock = 0.0f;
        void DoorWaiting(entt::entity link);              // a walker waits at it (asks it to open if it opens itself)
        void DoorUsed(entt::entity link);                 // a walker crosses it (keeps an auto-opened door open)
        void UpdateDoors(float dt);
        // Cells other units stand on (characters, living NPCs, nav.add_unit ones; not `self` nor its subtree), or the
        // given list of entities / points
        void UnitCells(entt::entity self, const sol::object& list, float radius, std::vector<int>& out);
        // find_path / reachable options avoid_units (true = cost 4, a number = that cost), block_units, self, units, unit_radius:
        // fills the cells and the cost (0 = blocked); false when not avoiding
        bool UnitAvoidance(const sol::table& t, std::vector<int>& cells, float& cost);
        bool NavTried = false;                            // a lazy bake ran (and may have failed): don't retry every call
        float ViewAspect = 16.0f / 9.0f;                  // this frame's (RawInput::Aspect)
        float DevAspect = 16.0f / 9.0f;                   // as the app set it (SetViewAspect)
        ResourceRegistry Resources;
        Scene* ActiveScene = nullptr;
        float Time = 0.0f;                                // game time (scaled)
        float FrameDt = 0.0f;                             // this frame's (scaled) dt
        uint64_t UpdateCount = 0;                         // ScriptEngine::Update calls (screen_color caches its pixels per frame)
        std::vector<uint8_t> ScreenCache;
        int ScreenCacheW = 0, ScreenCacheH = 0;
        uint64_t ScreenCacheFrame = ~0ull;
        Subtitles Subs;                                   // subtitles and sound captions (Runtime/Subtitles)
        AccessibilitySettings Access;                     // the player's (kept across Start / Stop: the app sets it)
        uint32_t AccessRevision = 0;
        float HangBefore = -1.0f;                         // crash.hang_seconds: the watchdog's limit before a script changed it (Stop puts it back)
        float RealTime = 0.0f, RealDt = 0.0f;             // unscaled: since Play, and this frame
        float TimeScale = 1.0f;                           // scene.time_scale
        float HitStopLeft = 0.0f, HitStopScale = 1.0f;    // scene.hitstop: real seconds left, and its speed

        // Declared before Instances so the instances (which hold Lua references) die first
        std::unique_ptr<sol::state> Lua;
        std::unordered_map<entt::entity, ScriptInstance> Instances;
        std::unordered_set<entt::entity> Failed;          // failed to load: don't retry every frame
        std::vector<entt::entity> PendingDestroy;         // e:destroy() requests, handled when nothing iterates
        std::vector<entt::entity> PendingRestart;         // e:add_script() on an entity that may already run one
        std::vector<std::string> Errors;
        struct QueuedEvent { std::string Name; sol::object Data; };
        std::vector<QueuedEvent> Events;                  // events.emit, delivered after this frame's on_update
        void DispatchEvents();
        void BindMusic(sol::state& lua);
        void LoadLibraries();
        // ---- cinematic sequences (Runtime/Sequence, Lua sequence.*)
        SequencePlayer Sequences;
        std::unordered_map<std::string, std::shared_ptr<const Sequence>> SequenceOverrides;   // the editor's unsaved copies
        std::shared_ptr<const Sequence> LoadSequence(const std::string& path);
        // Sub-sequences (sequence tracks): the editor's copy, else the file cached by its write time; a broken one warns once
        struct CachedSub { std::filesystem::file_time_type Time; std::shared_ptr<const Sequence> Seq; };
        std::unordered_map<std::string, CachedSub> SubSequences;
        std::set<std::string> SubWarned;
        std::shared_ptr<const Sequence> SubSequence(const std::string& path);
        int PlaySequence(std::shared_ptr<const Sequence> seq, const std::string& name, const SequencePlayer::Options& o);
        void UpdateSequences(Scene& scene, float dt);
        std::map<int, SequenceRecorder> Recorders;        // sequence.record / the Sequencer's Record (sampled after physics)
        int NextRecorder = 1;
        int StartRecording(const std::vector<entt::entity>& entities, float rate);
        // ---- behaviour trees (AI/BehaviorTree, BehaviorTreeComponent, Lua e.behavior; BindBehaviors)
        struct BehaviorRun {
            std::string Path;                              // the tree this runs (a file, or "inline:<n>")
            BTInstance Run;
            sol::table Blackboard;
            sol::table Env;                                // what its Lua code sees: self, bb, dt, then the entity's script
            const void* EnvOwner = nullptr;                // the script instance Env falls back to
            std::unordered_map<int, sol::table> Mem;       // action leaves' mem, by node index
            struct Move {                                  // a running move_to
                NavPath Path; size_t Next = 1; glm::vec3 Goal{ 0.0f }; float Offset = 0.0f, Repath = 0.0f;
                float Stuck = 0.0f; glm::vec3 LastPos{ 0.0f };
                // crossing a nav link: from -> to over HopTime seconds (an arc for jumps and drops; teleports at once)
                bool Hopping = false; float HopT = 0.0f, HopTime = 0.0f, HopHeight = 0.0f; glm::vec3 HopFrom{ 0.0f }, HopTo{ 0.0f };
                // at a closed door link: waiting for it to open (WaitLink = its entity, Waited seconds so far)
                entt::entity WaitLink = entt::null; int WaitIndex = -1; float Waited = 0.0f;
                entt::entity HopLink = entt::null;
            };
            std::unordered_map<int, Move> Moves;
        };
        std::unordered_map<entt::entity, BehaviorRun> Behaviors;
        std::unordered_map<std::string, std::shared_ptr<const BehaviorTree>> BehaviorOverrides;   // the editor's copies, inline trees
        struct CachedTree { std::shared_ptr<const BehaviorTree> Tree; std::filesystem::file_time_type Stamp; float Checked = -1.0f; };
        std::unordered_map<std::string, CachedTree> BehaviorFiles;
        std::unordered_set<std::string> BehaviorFailed;    // reported once (path, or path#node)
        std::unordered_map<std::string, sol::protected_function> BehaviorCode;   // "e:" / "s:" + code
        int InlineTrees = 0;
        // A file as read (or the editor's copy), then resolved: its sub-tree files copied in (ResolveBehaviorTree),
        // done again when it or a tree it uses changes (each dep's resolved pointer is kept)
        std::shared_ptr<const BehaviorTree> LoadRawBehaviorTree(const std::string& path, std::string* error);
        struct ResolvedTree {
            std::shared_ptr<const BehaviorTree> Raw, Tree;
            std::vector<std::pair<std::string, std::shared_ptr<const BehaviorTree>>> Deps;
        };
        std::unordered_map<std::string, ResolvedTree> BehaviorResolved;
        std::vector<std::string> BehaviorResolving;         // the files being resolved now (loops, depth)
        std::shared_ptr<const BehaviorTree> LoadBehaviorTree(const std::string& path, std::string* error);
        // Save games: "bt:<uid>" entries of the restored scripts (CaptureState), used when that entity's run is made
        nlohmann::json RestoreBehaviors = nlohmann::json::object();
        void RestoreBehavior(entt::entity h, BehaviorRun& run);
        BehaviorRun* BehaviorOf(entt::entity h);           // made (or moved to a changed tree) as needed; null if it can't run
        sol::table BehaviorEnv(entt::entity h, BehaviorRun& run);
        void UpdateBehaviors(Scene& scene, float dt);
        // AI perception (PerceptionComponent): sight and hearing, before the trees; events perception_*
        PerceptionSystem Percept;
        std::vector<PerceptionEvent> PerceptOut;
        PerceptionSystem::RayClear PerceptRay(Scene& scene) {
            if (!Physics) return {};
            return [this, &scene](const glm::vec3& a, const glm::vec3& b, entt::entity self, entt::entity target) {
                const glm::vec3 d = b - a;
                const float len = glm::length(d);
                if (len < 1e-4f) return true;
                RayHit hit;
                if (!Physics->Raycast(a, d, len, hit, self)) return true;
                if (hit.Distance >= len - 0.05f) return true;
                for (entt::entity x = hit.Entity; x != entt::null; x = scene.GetParent(x))
                    if (x == target || x == self) return true;   // the target (or its parts), or a part of the looker
                return false;
            };
        }
        void UpdatePerception(Scene& scene, float dt) {
            PerceptOut.clear();
            Percept.Update(scene, dt, PerceptRay(scene), PerceptOut);
            auto& reg = scene.Registry();
            auto ent = [&](entt::entity h) { return (h != entt::null && reg.valid(h)) ? MakeEntity(h) : sol::make_object(*Lua, sol::lua_nil); };
            for (const PerceptionEvent& ev : PerceptOut) {
                if (Events.size() >= 1024) break;
                sol::table d = Lua->create_table();
                d["entity"] = ent(ev.Entity);
                d["position"] = ev.Position;
                if (ev.What == PerceptionEvent::Type::Heard) {
                    d["source"] = ent(ev.Target);
                    d["kind"] = ev.Kind;
                    if (!ev.Clip.empty()) d["clip"] = ev.Clip;
                    Events.push_back({ "perception_heard", d });
                }
                else {
                    d["target"] = ent(ev.Target);
                    if (ev.What == PerceptionEvent::Type::Noticed) { d["sense"] = ev.Sense; Events.push_back({ "perception_noticed", d }); }
                    else Events.push_back({ "perception_lost", d });
                }
            }
        }
        // Lip sync (LipSyncComponent): each frame the viseme of the line followed, eased into the mouth blend shapes
        void UpdateLipSync(Scene& scene, float dt);
        std::shared_ptr<const std::vector<LipSyncCue>> LipCuesFor(const std::string& clip, bool analyze, bool fileFirst = true);
        std::unordered_map<std::string, std::shared_ptr<const std::vector<LipSyncCue>>> LipCues;   // by "f:" / "a:" + clip
        void StopBehavior(entt::entity h, BehaviorRun& run);   // running leaves stopped (moves, animator speed)
        void BindBehaviors();
        // ---- the game database and its NPCs (BindDatabase; Runtime/Characters)
        std::shared_ptr<const GameDatabase> Db;
        nlohmann::json DbJson;                            // Db as JSON (records handed to Lua as tables)
        std::mt19937 Rng{ std::random_device{}() };
        void BindDatabase();
        void RefreshDatabase();                           // the current database (the editor may have changed it)
        const GameDatabase& DB() { if (!Db) RefreshDatabase(); return *Db; }
        NpcComponent& Npc(const ScriptEntity& e);       // brought to life first if needed
        void PrepareNpcs(Scene& scene);
        void TickNpcs(Scene& scene, float dt);
        void Kill(entt::entity h);                        // dies: drops, "npc_died", removed (deferred)
        // ---- quests (BindQuests; Runtime/Quests): the definitions (Assets/Data/quests.json, or quest.define for one
        // Play) and the player's log (saved with `game`: CaptureState writes it as game["$quests"])
        QuestLog Quests;
        std::shared_ptr<const QuestBook> QuestFile;
        std::map<std::string, QuestDef> InlineQuests;
        std::unordered_map<std::string, sol::protected_function> QuestCode;   // "e:" / "s:" + code
        std::set<std::string> QuestCodeFailed;
        float QuestCheckTimer = 0.0f;
        void BindQuests();
        const QuestDef* QuestDefOf(const std::string& id);
        void QuestApply(std::vector<QuestChange>& changes);     // events, onStart / onComplete / onFail, next quests
        void QuestOnEvent(const std::string& name, const sol::object& data);   // event / kill objectives
        void UpdateQuests(float dt);                             // play time, check objectives
        sol::object QuestRun(const std::string& code, bool expression, const std::string& where);
        sol::table QuestTable(const QuestDef& def);
        std::vector<const QuestDef*> AllQuestDefs();
        void Outcome(entt::entity h, const std::string& item, const Characters::Outcome& o);
        sol::object Record(const char* table, const std::string& id);   // a database record as a Lua table
        std::vector<ScriptUIItem> UI;                     // ui.* calls of the current frame
        // Replays (Runtime/Replay.h): this frame's raw input (gathered from the devices and test hooks, or the replay's)
        RawInput LastRaw;
        const RawInput* ReplayIn = nullptr;               // SetReplayInput: play this frame from it
        bool Deterministic = false;                       // Start samples no held input (records and replays start alike)
        int SaveVersion = 0;                              // saves.version: the game's save data version (kept across Start / Stop)
        std::map<int, sol::protected_function> Migrations;   // saves.migration(from, fn): from -> from + 1 (this Lua state's)
        bool RawEntities = false;                         // FromJson keeps { "$entity": uid } as a table (migrations: the level isn't loaded)
        // The script data of a save file (game, meta, the current and visited levels' shared / scripts) after the steps
        // from `from` up to SaveVersion: { version, game, meta, levels = { [scene] = { shared, scripts } } }
        bool MigrateView(const nlohmann::json& save, int from, nlohmann::json& view, std::string& error);
        bool HasSeed = false; uint32_t Seed = 0;          // SetRandomSeed: math.random and Rng at the next Start
        float DevPtrX = 0.0f, DevPtrY = 0.0f, DevWheel = 0.0f;   // SetPointer, as the app gave it
        bool DevPtrInside = false, DevPtrDown = false, DevPtrRight = false;
        RawInput GatherRaw();                             // devices + input.simulate_* / ui.simulate_* (consumes SimText)
        float PtrX = 0.0f, PtrY = 0.0f;                   // pointer over the game view, 0..1
        bool PtrInside = false, PtrDown = false, PtrClicked = false;
        float PtrWheel = 0.0f;
        bool PtrRightDown = false;
        UIContext UIC;                                    // laid-out ui (panels, labels, slots...)
        sol::object DragPayload;                          // the value of the slot being dragged (after Lua: dies first)
        // ui.show: compiled layout expressions ("e:" / "s:" + code), the ones that failed (reported once), and the
        // helper that makes each call's environment (vars over the calling script's globals)
        std::unordered_map<std::string, sol::protected_function> UICode;
        std::unordered_set<std::string> UICodeFailed;
        sol::protected_function UIProxy;
        void BindUIDocuments();
        bool SimPointer = false;                          // ui.simulate_pointer is on
        UIPointerState Sim;
        bool UIWarned = false;
        bool QuitRequested = false;
        bool RestartRequested = false;

        std::array<bool, kKeyCount> KeyNow{}, KeyPrev{};
        std::array<bool, kMouseCount> MouseNow{}, MousePrev{};
        // Input actions (Assets/Data/input.json, read at Start) and the gamepad with its dead zones applied
        InputMap Actions;                                 // BaseActions + the player's overrides
        InputMap BaseActions;                             // as the project defines them (input.json + ui_* defaults)
        nlohmann::json InputOverrides = nlohmann::json::object();   // SetInputOverrides / input.set_bindings
        void ApplyInputOverrides();                       // Actions = BaseActions + InputOverrides, keeping action states
        GamepadState PadNow, PadPrev;
        bool SimPad = false;                              // input.simulate_gamepad is on
        GamepadState SimPadState;
        std::array<bool, kKeyCount> SimKeys{};            // input.simulate_key
        std::array<bool, kKeyCount> KeyMasked{};          // held when a text field took or let go of the keyboard: up until released
        bool KeyboardAllowed = true;                      // SetKeyboard: typing reaches text fields
        // Mouse look: input.lock_mouse hides and holds the cursor while the app allows it (playing, not paused, the view
        // focused); input.mouse_delta is how far it moved this frame
        bool MouseLockWanted = false, MouseLockAllowed = false, MouseLockApplied = false;
        bool MousePrevValid = false;
        float MousePrevX = 0.0f, MousePrevY = 0.0f, MouseDX = 0.0f, MouseDY = 0.0f;
        bool SimMouse = false; float SimMouseDX = 0.0f, SimMouseDY = 0.0f;   // input.simulate_mouse_delta, next frame
        void ApplyMouseLock() {
            const bool lock = MouseLockWanted && MouseLockAllowed;
            if (lock == MouseLockApplied) return;
            Input::SetCursorLocked(lock);
            MouseLockApplied = lock;
            MousePrevValid = false;                       // no jump from where the free cursor was
        }
        std::vector<TextEvent> SimText;                   // ui.simulate_type / simulate_key, for the next frame
        std::string SimPreedit;                           // ui.simulate_preedit (kept until ended)
        int SimPreeditCursor = 0;
        bool SimPreeditOn = false;
        std::string LastDevice = "keyboard";
        void LoadInputMap();

        void BindApi();
        void BindNavigation();
        void BindSaves();
        void BindNet();
        std::vector<std::shared_ptr<NetTestPeer>> TestPeers;   // net.test_peer
        nlohmann::json ToJson(const sol::object& o, int depth = 0);
        sol::object FromJson(const nlohmann::json& j);
        bool EnsureNav();
        bool ScreenRay(float x, float y, glm::vec3& origin, glm::vec3& dir) const;
        void SampleInput(const RawInput& raw);
        UINavInput NavInput() const {         // the ui_* actions as UI navigation
            auto down = [this](const char* name) { const InputAction* a = Actions.Find(name); return a && a->Down; };
            UINavInput n;
            n.Up = down("ui_up"); n.Down = down("ui_down"); n.Left = down("ui_left"); n.Right = down("ui_right");
            n.Confirm = down("ui_confirm"); n.Back = down("ui_back"); n.Secondary = down("ui_secondary");
            n.Gamepad = LastDevice == "gamepad";
            return n;
        }
        void StartInstance(entt::entity handle, const std::string& path);
        void DestroyInstance(entt::entity handle, bool callOnDestroy);
        void StartNewInstances(entt::registry& reg);
        void FlushDestroys(Scene& scene);
        bool Check(const sol::protected_function_result& r, ScriptInstance& inst, const char* what);
        void ReportError(const std::string& msg);

        ScriptEntity Wrap(entt::entity h) const { return ScriptEntity{ h, ActiveScene }; }
        ScriptEngine::MapBaker Baker;                     // minimap.bake{} (the app's; null = not available)
        // The explored part of each map picture (MapSettings::Fog; minimap.reveal), drawn over ui.map{ explored = true }
        // as the UI image "dyn:explored:<picture>" (dark, alpha = unexplored; rows bottom-up = south first)
        struct ExploredMask { std::vector<uint8_t> Cells; uint64_t Revision = 0; };
        std::map<std::string, ExploredMask> Explored;
        void PublishExplored(const std::string& file, ExploredMask& mask) {
            const int n = kExploredRes;
            if (mask.Cells.size() != (size_t)n * n) mask.Cells.assign((size_t)n * n, 0);
            std::vector<uint8_t> rgba((size_t)n * n * 4);
            for (int row = 0; row < n; row++)
                for (int x = 0; x < n; x++) {
                    const uint8_t c = mask.Cells[(size_t)(n - 1 - row) * n + x];   // GL rows go up: the last cell row (south) first
                    uint8_t* p = &rgba[((size_t)row * n + x) * 4];
                    p[0] = 10; p[1] = 12; p[2] = 16;
                    p[3] = (uint8_t)(255 - c);
                }
            SetUIDynamicTexture("explored:" + file, n, n, std::move(rgba), ++mask.Revision);
        }
        void ClearExplored() {
            for (auto& [file, mask] : Explored) SetUIDynamicTexture("explored:" + file, 0, 0, {}, 0);
            Explored.clear();
        }
        // Uncover the cells within radius m of p on the current map (soft over the last 1.5 cells); true if anything changed
        bool RevealMap(const glm::vec3& p, float radius) {
            const auto& m = ActiveScene->Map;
            if (m.Size <= 0.0f || m.Image.empty() || radius <= 0.0f) return false;
            auto& mask = Explored[m.Image];
            const int n = kExploredRes;
            const bool fresh = mask.Cells.size() != (size_t)n * n;
            if (fresh) mask.Cells.assign((size_t)n * n, 0);
            const float cell = m.Size / n;
            const float u = (p.x - m.Center.x) / m.Size + 0.5f, v = (p.z - m.Center.y) / m.Size + 0.5f;
            const float cx = u * n, cy = v * n, rc = radius / cell, soft = 1.5f;
            const int x0 = std::max(0, (int)std::floor(cx - rc - 1)), x1 = std::min(n - 1, (int)std::ceil(cx + rc + 1));
            const int y0 = std::max(0, (int)std::floor(cy - rc - 1)), y1 = std::min(n - 1, (int)std::ceil(cy + rc + 1));
            bool changed = fresh;
            for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++) {
                    const float d = std::hypot(x + 0.5f - cx, y + 0.5f - cy);
                    const float k = std::clamp((rc - d) / soft, 0.0f, 1.0f);
                    const uint8_t val = (uint8_t)std::lround(k * 255.0f);
                    uint8_t& c = mask.Cells[(size_t)y * n + x];
                    if (val > c) { c = val; changed = true; }
                }
            if (changed) PublishExplored(m.Image, mask);
            return changed;
        }
        // 0..1: how explored the map is at p (the cell under it); 1 without a map or fog
        float ExploredAt(const glm::vec3& p) const {
            const auto& m = ActiveScene->Map;
            if (m.Size <= 0.0f || m.Image.empty()) return 1.0f;
            auto it = Explored.find(m.Image);
            if (it == Explored.end() || it->second.Cells.empty()) return 0.0f;
            const int n = kExploredRes;
            const int x = (int)std::floor(((p.x - m.Center.x) / m.Size + 0.5f) * n), y = (int)std::floor(((p.z - m.Center.y) / m.Size + 0.5f) * n);
            if (x < 0 || y < 0 || x >= n || y >= n) return 0.0f;
            return it->second.Cells[(size_t)y * n + x] / 255.0f;
        }
        // A quest marker's target: an entity name, or "x, y, z"; false if neither is found
        bool MarkerTarget(const std::string& m, glm::vec3& pos, entt::entity& entity) const;
        // Decal components from Lua: a shape name (an unknown one is an error), an image under Assets (a missing one too)
        static Decal::Shape LuaDecalShape(const std::string& s) {
            if (s == "circle") return Decal::Shape::Circle;
            if (s == "square") return Decal::Shape::Square;
            if (s == "texture") return Decal::Shape::Texture;
            throw std::runtime_error("decal shape is \"circle\", \"square\" or \"texture\", not \"" + s + "\"");
        }
        std::shared_ptr<Texture2D> LuaDecalTexture(const std::string& path) const {
            std::string name = path;
            if (name.rfind("texture:", 0) != 0 && name != "checker") name = "texture:" + name;
            auto t = Resources.FindTexture ? Resources.FindTexture(name) : nullptr;
            if (!t) throw std::runtime_error("can't load decal texture " + path);
            return t;
        }
        // A decal's normal map: an image under Assets read as linear data ("normal:<path>"); a missing one is an error
        std::shared_ptr<Texture2D> LuaDecalNormal(const std::string& path) const {
            std::string name = path;
            if (name.rfind("normal:", 0) != 0) name = "normal:" + (name.rfind("texture:", 0) == 0 ? name.substr(8) : name);
            auto t = Resources.FindTexture ? Resources.FindTexture(name) : nullptr;
            if (!t) throw std::runtime_error("can't load decal normal map " + path);
            return t;
        }
        std::string DecalNormalName(const std::shared_ptr<Texture2D>& t) const {
            std::string n = t && Resources.TextureName ? Resources.TextureName(t) : std::string();
            return n.rfind("normal:", 0) == 0 ? n.substr(7) : n;
        }
        // A physics query hit as a Lua table: entity, point, normal, distance, and bone (a ragdoll part's, else nil)
        sol::table HitTable(const RayHit& h) const {
            sol::table t = Lua->create_table_with("entity", Wrap(h.Entity), "point", h.Point, "normal", h.Normal, "distance", h.Distance);
            if (!h.Bone.empty()) t["bone"] = h.Bone;
            return t;
        }
        // Ragdoll parts <-> Lua: { { bone, shape, radius, length, mass, swing, twist = { min, max }, strength }, ... }
        sol::table RagdollPartsTable(const RagdollComponent& rc) const {
            sol::table out = Lua->create_table((int)rc.Parts.size(), 0);
            int i = 1;
            for (const auto& p : rc.Parts)
                out[i++] = Lua->create_table_with("bone", p.Bone, "shape", std::string(RagdollShapeName(p.Shape)),
                    "radius", p.Radius, "length", p.Length, "mass", p.Mass, "swing", p.SwingLimit,
                    "twist", Lua->create_table_with(1, p.TwistMin, 2, p.TwistMax), "strength", p.Strength);
            return out;
        }
        static std::vector<RagdollPart> RagdollPartsFrom(const sol::table& t) {
            std::vector<RagdollPart> parts;
            for (size_t i = 1; i <= t.size(); i++) {
                const sol::optional<sol::table> e = t.get<sol::optional<sol::table>>(i);
                if (!e) throw std::runtime_error("ragdoll parts: each part is a table { bone = ..., ... }");
                RagdollPart p;
                p.Bone = e->get<sol::optional<std::string>>("bone").value_or("");
                if (p.Bone.empty()) throw std::runtime_error("ragdoll parts: a part without a bone");
                if (auto s = e->get<sol::optional<std::string>>("shape"))
                    if (!RagdollShapeFromName(*s, p.Shape)) throw std::runtime_error("ragdoll parts: unknown shape '" + *s + "' (capsule, box, sphere)");
                p.Radius = std::max(e->get<sol::optional<float>>("radius").value_or(p.Radius), 0.005f);
                p.Length = std::max(e->get<sol::optional<float>>("length").value_or(p.Length), 0.0f);
                p.Mass = std::max(e->get<sol::optional<float>>("mass").value_or(p.Mass), 0.0f);
                p.SwingLimit = std::clamp(e->get<sol::optional<float>>("swing").value_or(p.SwingLimit), 0.0f, 175.0f);
                if (auto tw = e->get<sol::optional<sol::table>>("twist")) {
                    p.TwistMin = std::clamp(tw->get<sol::optional<float>>(1).value_or(p.TwistMin), -175.0f, 0.0f);
                    p.TwistMax = std::clamp(tw->get<sol::optional<float>>(2).value_or(p.TwistMax), 0.0f, 175.0f);
                }
                p.Strength = std::max(e->get<sol::optional<float>>("strength").value_or(p.Strength), 0.0f);
                parts.push_back(p);
            }
            return parts;
        }
        sol::object MakeEntity(entt::entity h) const { return sol::make_object(*Lua, Wrap(h)); }

        // e.mesh.lods / add_mesh{ lods }: { { geometry = name, distance = metres }, ... }, sorted nearest first
        std::vector<MeshLod> ParseLods(const sol::table& t) const {
            std::vector<MeshLod> out;
            for (size_t i = 1; i <= t.size(); i++) {
                const sol::optional<sol::table> entry = t.get<sol::optional<sol::table>>(i);
                if (!entry) throw std::runtime_error("lods: entry " + std::to_string(i) + " is not a table");
                const std::string geo = entry->get<sol::optional<std::string>>("geometry").value_or("");
                MeshLod l;
                l.Geometry = Resources.FindGeometry ? Resources.FindGeometry(geo) : nullptr;
                if (!l.Geometry) throw std::runtime_error("lods: unknown geometry '" + geo + "'");
                l.Distance = std::max(entry->get<sol::optional<float>>("distance").value_or(l.Distance), 0.0f);
                out.push_back(std::move(l));
            }
            std::stable_sort(out.begin(), out.end(), [](const MeshLod& a, const MeshLod& b) { return a.Distance < b.Distance; });
            return out;
        }

        // Generated levels of detail (e.mesh:generate_lods, add_mesh{ generate_lods }): { levels = 3, ratio = 0.5 } or true;
        // the main geometry must be a model file. Replaces Lods.
        void GenerateLods(MeshRendererComponent& mr, const sol::object& spec) const {
            int levels = 3; float ratio = 0.5f;
            if (spec.is<sol::table>()) {
                for (const auto& [k, v] : spec.as<sol::table>()) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                    if (key == "levels") levels = v.as<int>();
                    else if (key == "ratio") ratio = v.as<float>();
                    else throw std::runtime_error("generate_lods: unknown key '" + key + "' (levels, ratio)");
                }
            } else if (!spec.is<bool>()) throw std::runtime_error("generate_lods: expected true or { levels, ratio }");
            if (levels < 1 || levels > 6) throw std::runtime_error("generate_lods: levels must be 1..6");
            if (ratio <= 0.0f || ratio >= 1.0f) throw std::runtime_error("generate_lods: ratio must be between 0 and 1");
            const std::string name = Resources.GeometryName ? Resources.GeometryName(mr.Geometry) : std::string();
            if (name.rfind("model:", 0) != 0 || name.find('#') != std::string::npos)
                throw std::runtime_error("generate_lods: the geometry must be a model file (it is '" + name + "')");
            std::vector<std::shared_ptr<Renderable>> made;
            for (int p : GeneratedLodPercents(levels, ratio))
                if (auto g = Resources.FindGeometry(name + "#simplify" + std::to_string(p))) made.push_back(g);
            AssignGeneratedLods(mr, *mr.Geometry, made);
        }

        // A material file for a slot; a script error if there is no such file
        MaterialSlot MaterialSlotFor(const std::string& path) const {
            MaterialSlot s;
            s.Path = path;
            if (path.empty()) return s;
            s.Asset = Resources.LoadMaterial ? Resources.LoadMaterial(path) : nullptr;
            if (!s.Asset || s.Asset->Missing) throw std::runtime_error("no material file '" + path + "'");
            return s;
        }
        // e.mesh.materials / add_mesh{ materials }: { "Materials/a.mat", "", ... } (one per part)
        std::vector<MaterialSlot> ParseMaterialSlots(const sol::table& t) const {
            std::vector<MaterialSlot> out;
            for (size_t i = 1; i <= t.size(); i++) {
                const sol::optional<std::string> p = t.get<sol::optional<std::string>>(i);
                if (!p) throw std::runtime_error("materials: entry " + std::to_string(i) + " is not a string");
                out.push_back(MaterialSlotFor(*p));
            }
            while (!out.empty() && out.back().Path.empty()) out.pop_back();
            return out;
        }
        // material.set: each changed file's contents before Play changed it (put back by Stop)
        std::unordered_map<std::string, nlohmann::json> MaterialOriginals;
        void BindMaterials();
    };

    // ---------------------------------------------------------------- API
    void ScriptEngine::Impl::BindApi() {
        sol::state& lua = *Lua;
        lua.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table);

        // ---- vec3 (a copy: `local p = self.position; p.y = 2; self.position = p`)
        lua.new_usertype<glm::vec3>("vec3",
            sol::call_constructor, sol::constructors<glm::vec3(), glm::vec3(float), glm::vec3(float, float, float)>(),
            "x", &glm::vec3::x,
            "y", &glm::vec3::y,
            "z", &glm::vec3::z,
            "length", [](const glm::vec3& v) { return glm::length(v); },
            "normalize", [](const glm::vec3& v) { float l = glm::length(v); return l > 0.0f ? v / l : glm::vec3(0.0f); },
            "dot", [](const glm::vec3& a, const glm::vec3& b) { return glm::dot(a, b); },
            "cross", [](const glm::vec3& a, const glm::vec3& b) { return glm::cross(a, b); },
            sol::meta_function::addition, [](const glm::vec3& a, const glm::vec3& b) { return a + b; },
            sol::meta_function::subtraction, [](const glm::vec3& a, const glm::vec3& b) { return a - b; },
            sol::meta_function::unary_minus, [](const glm::vec3& a) { return -a; },
            sol::meta_function::multiplication, sol::overload(
                [](const glm::vec3& a, float s) { return a * s; },
                [](float s, const glm::vec3& a) { return a * s; },
                [](const glm::vec3& a, const glm::vec3& b) { return a * b; }),
            sol::meta_function::division, [](const glm::vec3& a, float s) { return a / s; },
            sol::meta_function::equal_to, [](const glm::vec3& a, const glm::vec3& b) { return a == b; },
            sol::meta_function::to_string, [](const glm::vec3& v) {
                return "vec3(" + std::to_string(v.x) + ", " + std::to_string(v.y) + ", " + std::to_string(v.z) + ")";
            });

        // ---- component views
        lua.new_usertype<MeshRef>("Mesh", sol::no_constructor,
            // Per-object overrides of the material's values (MeshOverrides): reading gives the override, else the first
            // part's material value; clear_overrides() puts the material's back
            "color", sol::property(
                [](const MeshRef& m) { auto& mr = m.E.Get<MeshRendererComponent>(); return mr.Overrides.Color.value_or(PartMaterialOf(mr).Color); },
                [](const MeshRef& m, const glm::vec3& v) { m.E.Get<MeshRendererComponent>().Overrides.Color = v; }),
            "emissive", sol::property(
                [](const MeshRef& m) { auto& mr = m.E.Get<MeshRendererComponent>(); return mr.Overrides.Emissive.value_or(PartMaterialOf(mr).EmissiveColor); },
                [](const MeshRef& m, const glm::vec3& v) { m.E.Get<MeshRendererComponent>().Overrides.Emissive = v; }),
            "metallic", sol::property(
                [](const MeshRef& m) { auto& mr = m.E.Get<MeshRendererComponent>(); return mr.Overrides.Metallic.value_or(PartMaterialOf(mr).Metallic); },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().Overrides.Metallic = std::clamp(v, 0.0f, 1.0f); }),
            "roughness", sol::property(
                [](const MeshRef& m) { auto& mr = m.E.Get<MeshRendererComponent>(); return mr.Overrides.Roughness.value_or(PartMaterialOf(mr).Roughness); },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().Overrides.Roughness = std::clamp(v, 0.0f, 1.0f); }),
            "clear_overrides", [](const MeshRef& m) { m.E.Get<MeshRendererComponent>().Overrides = {}; },
            // opacity below 1 on an opaque mesh makes it see-through (alpha_mode "blend")
            "opacity", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().Opacity; },
                [](const MeshRef& m, float v) {
                    auto& mr = m.E.Get<MeshRendererComponent>();
                    mr.Opacity = std::clamp(v, 0.0f, 1.0f);
                    if (mr.Opacity < 1.0f && mr.Alpha == AlphaMode::Opaque) mr.Alpha = AlphaMode::Blend;
                }),
            "alpha_mode", sol::property(
                [](const MeshRef& m) { return std::string(AlphaModeToString(m.E.Get<MeshRendererComponent>().Alpha)); },
                [](const MeshRef& m, const std::string& v) { m.E.Get<MeshRendererComponent>().Alpha = AlphaModeFromString(v); }),
            "alpha_cutoff", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().AlphaCutoff; },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().AlphaCutoff = v; }),
            // static: merged with other static parts of the same material when Play starts (set it before Play)
            "static", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().Static; },
                [](const MeshRef& m, bool v) { m.E.Get<MeshRendererComponent>().Static = v; }),
            "wind", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().Wind; },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().Wind = std::max(v, 0.0f); }),
            "specular", sol::readonly_property(  // the material's (change it in the material file)
                [](const MeshRef& m) { return PartMaterialOf(m.E.Get<MeshRendererComponent>()).Specular; }),
            "double_sided", sol::property(       // back faces drawn too (a plane seen from behind)
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().DoubleSided; },
                [](const MeshRef& m, bool v) { m.E.Get<MeshRendererComponent>().DoubleSided = v; }),
            "cast_shadows", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().CastShadows; },
                [](const MeshRef& m, bool v) { m.E.Get<MeshRendererComponent>().CastShadows = v; }),
            "unlit", sol::readonly_property(     // the material's
                [](const MeshRef& m) { return PartMaterialOf(m.E.Get<MeshRendererComponent>()).Unlit; }),
            "geometry", sol::property(
                [this](const MeshRef& m) {
                    const auto& g = m.E.Get<MeshRendererComponent>().Geometry;
                    return Resources.GeometryName ? Resources.GeometryName(g) : std::string();
                },
                [this](const MeshRef& m, const std::string& name) {
                    auto g = Resources.FindGeometry ? Resources.FindGeometry(name) : nullptr;
                    if (!g) throw std::runtime_error("unknown geometry '" + name + "'");
                    m.E.Get<MeshRendererComponent>().Geometry = g;
                }),
            // Levels of detail: { { geometry = name, distance = metres }, ... } (a copy; assign a whole list)
            "lods", sol::property(
                [this](const MeshRef& m) {
                    sol::table t = Lua->create_table();
                    int i = 1;
                    for (const MeshLod& l : m.E.Get<MeshRendererComponent>().Lods)
                        t[i++] = Lua->create_table_with("geometry", Resources.GeometryName ? Resources.GeometryName(l.Geometry) : std::string(),
                            "distance", l.Distance);
                    return t;
                },
                [this](const MeshRef& m, sol::table t) {
                    auto& mr = m.E.Get<MeshRendererComponent>();
                    mr.Lods = ParseLods(t);
                    mr.LodLevel = 0;
                }),
            // Simplified levels made from the model file: { levels = 3, ratio = 0.5 } (each keeps `ratio` of the
            // triangles of the one before); returns the new lods list
            "generate_lods", [this](const MeshRef& m, sol::optional<sol::object> spec) {
                auto& mr = m.E.Get<MeshRendererComponent>();
                GenerateLods(mr, spec ? *spec : sol::make_object(*Lua, true));
                sol::table t = Lua->create_table();
                int i = 1;
                for (const MeshLod& l : mr.Lods)
                {
                    const Model* lm = dynamic_cast<const Model*>(l.Geometry.get());
                    t[i++] = Lua->create_table_with("geometry", Resources.GeometryName(l.Geometry), "distance", l.Distance,
                        "triangles", l.Geometry ? l.Geometry->TriangleCount() : 0u, "cached", lm && lm->SimplifiedFromCache());
                }
                return t;
            },
            // Triangles of a level (0 = the main geometry, default; 1.. = Lods)
            "triangles", [](const MeshRef& m, sol::optional<int> level) {
                const auto& mr = m.E.Get<MeshRendererComponent>();
                const int k = level.value_or(0);
                if (k < 0 || k > (int)mr.Lods.size()) throw std::runtime_error("triangles: no level " + std::to_string(k));
                const auto& g = k == 0 ? mr.Geometry : mr.Lods[k - 1].Geometry;
                return g ? g->TriangleCount() : 0u;
            },
            "cull_distance", sol::property(      // metres; 0 = drawn at any distance
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().CullDistance; },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().CullDistance = std::max(v, 0.0f); }),
            "impostor_distance", sol::property(  // metres (scaled like the levels); 0 = never an impostor
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().ImpostorDistance; },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().ImpostorDistance = std::max(v, 0.0f); }),
            "impostor", sol::readonly_property(  // drawn as its impostor card last frame
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().ImpostorShown; }),
            // Blend shapes (morph targets of the model): their names
            "blend_shapes", sol::readonly_property([this](const MeshRef& m) {
                sol::table t = Lua->create_table();
                if (const Model* model = dynamic_cast<const Model*>(m.E.Get<MeshRendererComponent>().Geometry.get()))
                    for (size_t i = 0; i < model->MorphNames().size(); i++) t[i + 1] = model->MorphNames()[i];
                return t;
            }),
            // A blend shape's weight now (0..1: the animation's or the file's default, + what was set, + lip sync)
            "blend_shape", [](const MeshRef& m, const std::string& name) {
                const auto& mr = m.E.Get<MeshRendererComponent>();
                const Model* model = dynamic_cast<const Model*>(mr.Geometry.get());
                const int i = model ? model->FindMorph(name) : -1;
                if (i < 0) throw std::runtime_error("blend_shape: no blend shape '" + name + "'");
                std::vector<float> w;
                m.E.Owner->BlendShapeWeights(m.E.Handle, mr, w);
                return w[i];
            },
            // Set the weight added to a blend shape (saved with the entity; 0 removes it)
            "set_blend_shape", [](const MeshRef& m, const std::string& name, float weight) {
                auto& mr = m.E.Get<MeshRendererComponent>();
                const Model* model = dynamic_cast<const Model*>(mr.Geometry.get());
                if (!model || model->FindMorph(name) < 0) throw std::runtime_error("set_blend_shape: no blend shape '" + name + "'");
                auto it = std::find_if(mr.BlendShapes.begin(), mr.BlendShapes.end(), [&](const auto& p) { return p.first == name; });
                if (weight == 0.0f) { if (it != mr.BlendShapes.end()) mr.BlendShapes.erase(it); }
                else if (it != mr.BlendShapes.end()) it->second = weight;
                else mr.BlendShapes.emplace_back(name, weight);
            },
            // The weight set on a blend shape (0 when none)
            "blend_shape_set", [](const MeshRef& m, const std::string& name) {
                for (const auto& [n, w] : m.E.Get<MeshRendererComponent>().BlendShapes) if (n == name) return w;
                return 0.0f;
            },
            "clear_blend_shapes", [](const MeshRef& m) { m.E.Get<MeshRendererComponent>().BlendShapes.clear(); },
            // Material files ("Materials/x.mat"): material = the first part's (setting it gives every part that one),
            // materials = one per part (a copy; assign a whole list, "" = the part's own values)
            "material", sol::property(
                [](const MeshRef& m) {
                    const auto& mats = m.E.Get<MeshRendererComponent>().Materials;
                    return mats.empty() ? std::string() : mats[0].Path;
                },
                [this](const MeshRef& m, const std::string& path) {
                    auto& mr = m.E.Get<MeshRendererComponent>();
                    const size_t parts = mr.Geometry ? std::max<size_t>(mr.Geometry->SubmeshCount(), 1) : 1;
                    const MaterialSlot slot = MaterialSlotFor(path);      // first: a missing file changes nothing
                    mr.Materials.clear();
                    if (!path.empty()) mr.Materials.assign(parts, slot);
                }),
            "materials", sol::property(
                [this](const MeshRef& m) {
                    sol::table t = Lua->create_table();
                    int i = 1;
                    for (const MaterialSlot& s : m.E.Get<MeshRendererComponent>().Materials) t[i++] = s.Path;
                    return t;
                },
                [this](const MeshRef& m, sol::table t) {
                    auto& mr = m.E.Get<MeshRendererComponent>();
                    mr.Materials = ParseMaterialSlots(t);
                }),
            "lod", sol::readonly_property(       // the level drawn last frame: 0 = geometry, #lods + 1 = culled
                [](const MeshRef& m) { return (int)m.E.Get<MeshRendererComponent>().LodLevel; }));

        lua.new_usertype<LightRef>("Light", sol::no_constructor,
            "color", sol::property(
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Color; },
                [](const LightRef& l, const glm::vec3& v) { l.E.Get<PointLightComponent>().Color = v; }),
            "intensity", sol::property(
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Intensity; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Intensity = v; }),
            "shadows", sol::property(
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CastShadows; },
                [](const LightRef& l, bool v) { l.E.Get<PointLightComponent>().CastShadows = v; }),
            "range", sol::property(              // metres; 0 = automatic (from the brightness)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Range; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Range = std::max(v, 0.0f); }),
            "radius", sol::property(             // the light's size in metres (0 = a point): wider highlights, softer shadows
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Radius; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Radius = std::clamp(v, 0.0f, 5.0f); }),
            "shape", sol::property(              // "sphere" (a point or ball), "tube" (along local X), "rect" (local X by Y, shining along -Z)
                [](const LightRef& l) {
                    const LightShape s = l.E.Get<PointLightComponent>().Shape;
                    return std::string(s == LightShape::Tube ? "tube" : s == LightShape::Rect ? "rect" : "sphere");
                },
                [](const LightRef& l, const std::string& v) {
                    if (v != "sphere" && v != "tube" && v != "rect") throw std::runtime_error("light.shape: \"sphere\", \"tube\" or \"rect\"");
                    l.E.Get<PointLightComponent>().Shape = v == "tube" ? LightShape::Tube : v == "rect" ? LightShape::Rect : LightShape::Sphere;
                }),
            "width", sol::property(              // an area light's width (a tube's length), metres before the entity's scale
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Size.x; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Size.x = std::clamp(v, 0.0f, 100.0f); }),
            "height", sol::property(             // a rect light's height
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Size.y; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Size.y = std::clamp(v, 0.0f, 100.0f); }),
            "contact_shadows", sol::property(    // a short screen-space ray darkens what shadow maps miss
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().ContactShadows; },
                [](const LightRef& l, bool v) { l.E.Get<PointLightComponent>().ContactShadows = v; }),
            "baked_shadows", sol::property(      // lightmap bakes keep its shadows (a shadowmask channel)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().BakedShadows; },
                [](const LightRef& l, bool v) { l.E.Get<PointLightComponent>().BakedShadows = v; }),
            "spot_angle", sol::property(         // the cone's full angle in degrees along local -Z; 0 = a point light
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().SpotAngle; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().SpotAngle = std::clamp(v, 0.0f, 179.0f); }),
            "spot_blend", sol::property(         // the share of the cone's edge that fades (0..1)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().SpotBlend; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().SpotBlend = std::clamp(v, 0.0f, 1.0f); }),
            "cookie", sol::property(             // an image under Assets the light shines through ("" = none): spots project it, points wrap it round as a panorama
                [this](const LightRef& l) {
                    const auto& c = l.E.Get<PointLightComponent>().Cookie;
                    std::string n = c && Resources.TextureName ? Resources.TextureName(c) : std::string();
                    return n.rfind("texture:", 0) == 0 ? n.substr(8) : n;
                },
                [this](const LightRef& l, const std::string& path) {
                    auto& p = l.E.Get<PointLightComponent>();
                    if (path.empty()) { p.Cookie = nullptr; return; }
                    auto t = Resources.FindTexture ? Resources.FindTexture("texture:" + path) : nullptr;
                    if (!t || !t->GetID()) throw std::runtime_error("light.cookie: no image '" + path + "'");
                    p.Cookie = t;
                }),
            "profile", sol::property(            // an IES profile under Assets (".ies"; "" = none): brightness by direction, 0 degrees along local -Z
                [this](const LightRef& l) {
                    const auto& c = l.E.Get<PointLightComponent>().Profile;
                    std::string n = c && Resources.TextureName ? Resources.TextureName(c) : std::string();
                    return n.rfind("texture:", 0) == 0 ? n.substr(8) : n;
                },
                [this](const LightRef& l, const std::string& path) {
                    auto& p = l.E.Get<PointLightComponent>();
                    if (path.empty()) { p.Profile = nullptr; return; }
                    auto t = Resources.FindTexture ? Resources.FindTexture("texture:" + path) : nullptr;
                    if (!t || !t->GetID()) throw std::runtime_error("light.profile: no profile '" + path + "'");
                    p.Profile = t;
                }),
            "cookie_columns", sol::property(     // a flipbook cookie: frames across (1..64)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CookieColumns; },
                [](const LightRef& l, int v) { l.E.Get<PointLightComponent>().CookieColumns = std::clamp(v, 1, 64); }),
            "cookie_rows", sol::property(        // frames down (1..64)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CookieRows; },
                [](const LightRef& l, int v) { l.E.Get<PointLightComponent>().CookieRows = std::clamp(v, 1, 64); }),
            "cookie_fps", sol::property(         // frames a second (0 = hold cookie_frame)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CookieFps; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().CookieFps = std::clamp(v, 0.0f, 240.0f); }),
            "cookie_frame", sol::property(       // the frame shown (0 = the first; with a rate, where it starts)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CookieFrame; },
                [](const LightRef& l, int v) { l.E.Get<PointLightComponent>().CookieFrame = std::max(v, 0); }),
            "reach", sol::readonly_property(     // the range in use: Range, or the automatic one
                [](const LightRef& l) { const auto& p = l.E.Get<PointLightComponent>(); return p.Range > 0.0f ? p.Range : AutoPointLightRange(p.Color * p.Intensity); }));

        // A character controller (CharacterControllerComponent, PhysicsWorld): walking, jumping, ground state
        auto charPhys = [this](const CharRef& c) -> PhysicsWorld& {
            c.E.Get<CharacterControllerComponent>();          // throws if the entity or component is gone
            if (!Physics) throw std::runtime_error("no physics here");
            return *Physics;
        };
        auto charComp = [](const CharRef& c) -> CharacterControllerComponent& { return c.E.Get<CharacterControllerComponent>(); };
        lua.new_usertype<CharRef>("Character", sol::no_constructor,
            "move", [charPhys](const CharRef& c, const glm::vec3& v) { charPhys(c).SetCharacterMove(c.E.Handle, v); },
            "wanted", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterMove(c.E.Handle); }),
            "jump", [charPhys](const CharRef& c, float speed) { return charPhys(c).CharacterJump(c.E.Handle, speed); },
            "velocity", sol::property(
                [charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).Velocity; },
                [charPhys](const CharRef& c, const glm::vec3& v) { charPhys(c).SetCharacterVelocity(c.E.Handle, v); }),
            "grounded", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).Grounded; }),
            "on_steep_ground", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).OnSteepGround; }),
            "ground_normal", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).GroundNormal; }),
            "ground_velocity", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).GroundVelocity; }),
            "ground_point", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).GroundPoint; }),
            "ground_entity", sol::readonly_property([this, charPhys](const CharRef& c) -> sol::object {
                const entt::entity g = charPhys(c).GetCharacterState(c.E.Handle).GroundEntity;
                return g == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(g);
            }),
            // Crouch / stand up: a new height (and radius) with the feet kept where they are. False if there is no room.
            "set_size", [charPhys, charComp](const CharRef& c, float height, sol::optional<float> radius) {
                const auto& cc = charComp(c);
                const float r = radius.value_or(cc.Radius);
                glm::vec3 center = cc.Center;
                center.y += 0.5f * (height - cc.Height);       // the bottom stays put
                return charPhys(c).SetCharacterShape(c.E.Handle, height, r, center);
            },
            "radius", sol::readonly_property([charComp](const CharRef& c) { return charComp(c).Radius; }),
            "height", sol::readonly_property([charComp](const CharRef& c) { return charComp(c).Height; }),
            "center", sol::readonly_property([charComp](const CharRef& c) { return charComp(c).Center; }),
            "max_slope", sol::property([charComp](const CharRef& c) { return charComp(c).MaxSlope; },
                [charComp](const CharRef& c, float v) { charComp(c).MaxSlope = v; }),
            "step_height", sol::property([charComp](const CharRef& c) { return charComp(c).StepHeight; },
                [charComp](const CharRef& c, float v) { charComp(c).StepHeight = v; }),
            "stick_down", sol::property([charComp](const CharRef& c) { return charComp(c).StickDown; },
                [charComp](const CharRef& c, float v) { charComp(c).StickDown = v; }),
            "mass", sol::property([charComp](const CharRef& c) { return charComp(c).Mass; },
                [charComp](const CharRef& c, float v) { charComp(c).Mass = v; }),
            "push_strength", sol::property([charComp](const CharRef& c) { return charComp(c).PushStrength; },
                [charComp](const CharRef& c, float v) { charComp(c).PushStrength = v; }),
            "gravity_scale", sol::property([charComp](const CharRef& c) { return charComp(c).GravityScale; },
                [charComp](const CharRef& c, float v) { charComp(c).GravityScale = v; }),
            "pushable", sol::property([charComp](const CharRef& c) { return charComp(c).Pushable; },
                [charComp](const CharRef& c, bool v) { charComp(c).Pushable = v; }),
            "avoid", sol::property([charComp](const CharRef& c) { return charComp(c).Avoid; },
                [charComp](const CharRef& c, bool v) { charComp(c).Avoid = v; }),
            "avoid_priority", sol::property([charComp](const CharRef& c) { return charComp(c).AvoidPriority; },
                [charComp](const CharRef& c, float v) { charComp(c).AvoidPriority = v; }),
            "avoid_horizon", sol::property([charComp](const CharRef& c) { return charComp(c).AvoidHorizon; },
                [charComp](const CharRef& c, float v) { charComp(c).AvoidHorizon = v; }),
            "avoid_yield", sol::property([charComp](const CharRef& c) { return charComp(c).AvoidYield; },
                [charComp](const CharRef& c, float v) { charComp(c).AvoidYield = v; }),
            "steer", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).Steer; }),
            // water: swim (on / off), swim_depth (m of water over the feet), swim_speed (x the move); read-only swimming,
            // water_depth, water (the entity or nil)
            "swim", sol::property([charComp](const CharRef& c) { return charComp(c).Swim; },
                [charComp](const CharRef& c, bool v) { charComp(c).Swim = v; }),
            "swim_depth", sol::property([charComp](const CharRef& c) { return charComp(c).SwimDepth; },
                [charComp](const CharRef& c, float v) { charComp(c).SwimDepth = std::max(v, 0.05f); }),
            "swim_speed", sol::property([charComp](const CharRef& c) { return charComp(c).SwimSpeed; },
                [charComp](const CharRef& c, float v) { charComp(c).SwimSpeed = std::max(v, 0.0f); }),
            "swimming", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).Swimming; }),
            "water_depth", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).WaterDepth; }),
            "water", sol::readonly_property([this, charPhys](const CharRef& c) -> sol::object {
                const entt::entity w = charPhys(c).GetCharacterState(c.E.Handle).Water;
                return w == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(w);
            }));

        lua.new_usertype<BodyRef>("Body", sol::no_constructor,
            "velocity", sol::property(
                [this](const BodyRef& b) { b.E.Get<RigidBodyComponent>(); return Physics->GetLinearVelocity(b.E.Handle); },
                [this](const BodyRef& b, const glm::vec3& v) { b.E.Get<RigidBodyComponent>(); Physics->SetLinearVelocity(b.E.Handle, v); }),
            "angular_velocity", sol::property(
                [this](const BodyRef& b) { b.E.Get<RigidBodyComponent>(); return Physics->GetAngularVelocity(b.E.Handle); },
                [this](const BodyRef& b, const glm::vec3& v) { b.E.Get<RigidBodyComponent>(); Physics->SetAngularVelocity(b.E.Handle, v); }),
            "type", sol::readonly_property([](const BodyRef& b) { return std::string(BodyTypeName(b.E.Get<RigidBodyComponent>().Type)); }),
            "trigger", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().IsTrigger; }),
            "lock_rotation", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().LockRotation; }),
            "nav_obstacle", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().NavObstacle; }),
            // a trigger also reports kinematic / static bodies (add_body{ trigger = true, detect_kinematic, detect_static })
            "detect_kinematic", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().DetectKinematic; }),
            "detect_static", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().DetectStatic; }),
            "buoyancy", sol::property(
                [](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().Buoyancy; },
                [](const BodyRef& b, float v) { b.E.Get<RigidBodyComponent>().Buoyancy = std::max(v, 0.0f); }),
            // how much of its box is under water (0..1) and which water (nil when dry); last physics step
            "submerged", sol::readonly_property([this](const BodyRef& b) { WaterState s; return Physics && Physics->GetWaterState(b.E.Handle, s) ? s.Submerged : 0.0f; }),
            "water", sol::readonly_property([this](const BodyRef& b) -> sol::object {
                WaterState s;
                if (!Physics || !Physics->GetWaterState(b.E.Handle, s) || !b.E.Owner->Registry().valid(s.Water)) return sol::make_object(*Lua, sol::lua_nil);
                return MakeEntity(s.Water);
            }),
            "mass", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().Mass; }),
            "add_force", [this](const BodyRef& b, const glm::vec3& f) { b.E.Get<RigidBodyComponent>(); Physics->AddForce(b.E.Handle, f); },
            "add_impulse", [this](const BodyRef& b, const glm::vec3& i) { b.E.Get<RigidBodyComponent>(); Physics->AddImpulse(b.E.Handle, i); });

        // ---- Entity
        // World-space direction of a local axis (parents included)
        auto dirOf = [](const ScriptEntity& e, const glm::vec3& local) {
            e.Get<TransformComponent>();                     // throws if the entity is gone
            glm::vec3 p, s;
            glm::quat q;
            Scene::Decompose(e.Owner->GetWorldMatrix(e.Handle), p, q, s);
            return glm::normalize(q * local);
        };

        lua.new_usertype<ScriptEntity>("Entity", sol::no_constructor,
            "valid", &ScriptEntity::Valid,
            "id", sol::readonly_property([](const ScriptEntity& e) { return (uint32_t)entt::to_integral(e.Handle); }),
            "uid", sol::readonly_property([](const ScriptEntity& e) { return (int64_t)e.Owner->GetID(e.Handle); }),
            "transient", sol::property(
                [](const ScriptEntity& e) { return e.Has<TransientComponent>(); },
                [](const ScriptEntity& e, bool v) {
                    if (!e.Valid()) return;
                    if (v) e.Owner->Registry().emplace_or_replace<TransientComponent>(e.Handle);
                    else e.Owner->Registry().remove<TransientComponent>(e.Handle);
                }),
            "name", sol::property(
                [](const ScriptEntity& e) { return e.Get<TagComponent>().Tag; },
                [](const ScriptEntity& e, const std::string& s) { e.Get<TagComponent>().Tag = s; }),
            "position", sol::property(
                [](const ScriptEntity& e) { return e.Get<TransformComponent>().Position; },
                [](const ScriptEntity& e, const glm::vec3& v) { e.Get<TransformComponent>().Position = v; }),
            "rotation", sol::property(
                [](const ScriptEntity& e) { return e.Get<TransformComponent>().Rotation; },
                [](const ScriptEntity& e, const glm::vec3& v) { e.Get<TransformComponent>().Rotation = v; }),
            "scale", sol::property(
                [](const ScriptEntity& e) { return e.Get<TransformComponent>().Scale; },
                [](const ScriptEntity& e, const glm::vec3& v) { e.Get<TransformComponent>().Scale = v; }),
            "forward", sol::readonly_property([dirOf](const ScriptEntity& e) { return dirOf(e, { 0.0f, 0.0f, -1.0f }); }),
            "right", sol::readonly_property([dirOf](const ScriptEntity& e) { return dirOf(e, { 1.0f, 0.0f, 0.0f }); }),
            "up", sol::readonly_property([dirOf](const ScriptEntity& e) { return dirOf(e, { 0.0f, 1.0f, 0.0f }); }),

            // ---- hierarchy: position/rotation/scale above are local to the parent
            "world_position", sol::property(
                [](const ScriptEntity& e) { e.Get<TransformComponent>(); return glm::vec3(e.Owner->GetWorldMatrix(e.Handle)[3]); },
                [](const ScriptEntity& e, const glm::vec3& v) { e.Get<TransformComponent>(); e.Owner->SetWorldPosition(e.Handle, v); }),
            "parent", sol::property(
                [this](const ScriptEntity& e) -> sol::optional<ScriptEntity> {
                    e.Get<TransformComponent>();
                    const entt::entity p = e.Owner->GetParent(e.Handle);
                    if (p == entt::null) return sol::nullopt;
                    return Wrap(p);
                },
                [](const ScriptEntity& e, sol::object parent) {   // nil = no parent; keeps the world placement
                    e.Get<TransformComponent>();
                    entt::entity p = entt::null;
                    if (parent.is<ScriptEntity>()) {
                        p = parent.as<ScriptEntity>().Handle;
                        if (!e.Owner->Registry().valid(p)) throw std::runtime_error("parent entity no longer exists");
                    }
                    else if (parent.valid() && parent.get_type() != sol::type::lua_nil) {
                        throw std::runtime_error("parent must be an entity or nil");
                    }
                    if (!e.Owner->SetParent(e.Handle, p, true)) throw std::runtime_error("that would make a loop of parents");
                }),
            // the bone of the parent's animated model this entity rides (nil / "": none). Its local transform stays
            // what it is at the model's rest pose; the bone's move from rest carries it.
            "parent_bone", sol::property(
                [](const ScriptEntity& e) -> sol::optional<std::string> {
                    e.Get<TransformComponent>();
                    const auto* s = e.Owner->Registry().try_get<BoneSocketComponent>(e.Handle);
                    if (!s || s->Bone.empty()) return sol::nullopt;
                    return s->Bone;
                },
                [](const ScriptEntity& e, sol::object bone) {
                    e.Get<TransformComponent>();
                    auto& reg = e.Owner->Registry();
                    if (!bone.valid() || bone.get_type() == sol::type::lua_nil || (bone.is<std::string>() && bone.as<std::string>().empty())) {
                        reg.remove<BoneSocketComponent>(e.Handle);
                        return;
                    }
                    if (!bone.is<std::string>()) throw std::runtime_error("parent_bone must be a bone name or nil");
                    BoneSocketComponent s;
                    s.Bone = bone.as<std::string>();
                    reg.emplace_or_replace<BoneSocketComponent>(e.Handle, s);
                }),
            "children", [this](const ScriptEntity& e) {
                e.Get<TransformComponent>();
                sol::table out = Lua->create_table();
                int n = 1;
                for (auto c : e.Owner->GetChildren(e.Handle)) out[n++] = Wrap(c);
                return out;
            },

            "mesh", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<MeshRef> {
                if (e.Has<MeshRendererComponent>()) return MeshRef{ e };
                return sol::nullopt;
            }),
            "light", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<LightRef> {
                if (e.Has<PointLightComponent>()) return LightRef{ e };
                return sol::nullopt;
            }),
            "character", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<CharRef> {
                if (e.Has<CharacterControllerComponent>()) return CharRef{ e };
                return sol::nullopt;
            }),
            "add_character", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                CharacterControllerComponent c;
                if (opts) {
                    c.Radius = opts->get<sol::optional<float>>("radius").value_or(c.Radius);
                    c.Height = opts->get<sol::optional<float>>("height").value_or(c.Height);
                    c.Center = opts->get<sol::optional<glm::vec3>>("center").value_or(c.Center);
                    c.MaxSlope = opts->get<sol::optional<float>>("max_slope").value_or(c.MaxSlope);
                    c.StepHeight = opts->get<sol::optional<float>>("step_height").value_or(c.StepHeight);
                    c.StickDown = opts->get<sol::optional<float>>("stick_down").value_or(c.StickDown);
                    c.Mass = opts->get<sol::optional<float>>("mass").value_or(c.Mass);
                    c.PushStrength = opts->get<sol::optional<float>>("push_strength").value_or(c.PushStrength);
                    c.GravityScale = opts->get<sol::optional<float>>("gravity_scale").value_or(c.GravityScale);
                    c.Pushable = opts->get<sol::optional<bool>>("pushable").value_or(c.Pushable);
                    c.Avoid = opts->get<sol::optional<bool>>("avoid").value_or(c.Avoid);
                    c.AvoidPriority = opts->get<sol::optional<float>>("avoid_priority").value_or(c.AvoidPriority);
                    c.AvoidHorizon = opts->get<sol::optional<float>>("avoid_horizon").value_or(c.AvoidHorizon);
                    c.AvoidYield = opts->get<sol::optional<float>>("avoid_yield").value_or(c.AvoidYield);
                    c.Swim = opts->get<sol::optional<bool>>("swim").value_or(c.Swim);
                    c.SwimDepth = std::max(opts->get<sol::optional<float>>("swim_depth").value_or(c.SwimDepth), 0.05f);
                    c.SwimSpeed = std::max(opts->get<sol::optional<float>>("swim_speed").value_or(c.SwimSpeed), 0.0f);
                }
                e.Owner->Registry().emplace_or_replace<CharacterControllerComponent>(e.Handle, c);
                if (Physics) Physics->Invalidate(e.Handle);    // a rigid body of its own is dropped (the character is its body)
                return CharRef{ e };
            },
            "body", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<BodyRef> {
                if (e.Has<RigidBodyComponent>()) return BodyRef{ e };
                return sol::nullopt;
            }),
            "joint", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<JointRef> {
                if (e.Has<JointComponent>()) return JointRef{ e };
                return sol::nullopt;
            }),
            // add_joint{ type = "hinge", connected = other (nil: the world), anchor, axis, connected_anchor,
            //            limits = { min, max }, motor = "velocity", target, force, friction, spring, damping,
            //            break_force, collide_connected }
            "add_joint", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                JointComponent jc;
                if (opts) {
                    const sol::table& o = *opts;
                    const std::string type = o.get<sol::optional<std::string>>("type").value_or("hinge");
                    if (type == "fixed") jc.Type = JointType::Fixed;
                    else if (type == "point") jc.Type = JointType::Point;
                    else if (type == "hinge") jc.Type = JointType::Hinge;
                    else if (type == "slider") jc.Type = JointType::Slider;
                    else if (type == "distance") jc.Type = JointType::Distance;
                    else if (type == "six_axis") jc.Type = JointType::SixAxis;
                    else throw std::runtime_error("add_joint: unknown type '" + type + "' (fixed, point, hinge, slider, distance, six_axis)");
                    if (auto axes = o.get<sol::optional<sol::table>>("axes")) SetSixAxes(jc, *axes);
                    if (auto other = o.get<sol::optional<ScriptEntity>>("connected")) {
                        if (!other->Valid()) throw std::runtime_error("add_joint: the connected entity no longer exists");
                        if (const auto* id = other->Owner->Registry().try_get<IDComponent>(other->Handle)) jc.ConnectedID = id->ID;
                    }
                    jc.Anchor = o.get<sol::optional<glm::vec3>>("anchor").value_or(jc.Anchor);
                    jc.ConnectedAnchor = o.get<sol::optional<glm::vec3>>("connected_anchor").value_or(jc.ConnectedAnchor);
                    jc.Axis = o.get<sol::optional<glm::vec3>>("axis").value_or(jc.Axis);
                    if (auto lim = o.get<sol::optional<sol::table>>("limits")) {
                        jc.Limits = true;
                        jc.LimitMin = lim->get<sol::optional<float>>(1).value_or(jc.LimitMin);
                        jc.LimitMax = lim->get<sol::optional<float>>(2).value_or(jc.LimitMax);
                    }
                    if (auto m = o.get<sol::optional<std::string>>("motor")) {
                        if (*m == "velocity") jc.Motor = JointMotor::Velocity;
                        else if (*m == "position") jc.Motor = JointMotor::Position;
                        else if (*m == "off") jc.Motor = JointMotor::Off;
                        else throw std::runtime_error("add_joint: unknown motor '" + *m + "' (off, velocity, position)");
                    }
                    jc.MotorTarget = o.get<sol::optional<float>>("target").value_or(jc.MotorTarget);
                    jc.MotorForce = std::max(o.get<sol::optional<float>>("force").value_or(jc.MotorForce), 0.0f);
                    jc.Friction = std::max(o.get<sol::optional<float>>("friction").value_or(jc.Friction), 0.0f);
                    jc.Spring = std::max(o.get<sol::optional<float>>("spring").value_or(jc.Spring), 0.0f);
                    jc.Damping = std::max(o.get<sol::optional<float>>("damping").value_or(jc.Damping), 0.0f);
                    jc.BreakForce = std::max(o.get<sol::optional<float>>("break_force").value_or(jc.BreakForce), 0.0f);
                    jc.CollideConnected = o.get<sol::optional<bool>>("collide_connected").value_or(false);
                }
                e.Owner->Registry().emplace_or_replace<JointComponent>(e.Handle, jc);
                return JointRef{ e };
            },
            "vehicle", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<VehicleRef> {
                if (e.Has<VehicleComponent>()) return VehicleRef{ e };
                return sol::nullopt;
            }),
            // add_vehicle{ wheels = { {...}, ... }, max_steer, engine_torque, max_rpm, brake_torque, handbrake_torque,
            //              grip, anti_roll, max_tilt } on an entity with a dynamic Rigid Body
            "add_vehicle", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                VehicleComponent v;
                if (opts) {
                    static const std::set<std::string> known = { "wheels", "max_steer", "engine_torque", "max_rpm", "brake_torque",
                                                                 "handbrake_torque", "grip", "anti_roll", "max_tilt",
                                                                 "engine_sound", "skid_sound", "engine_volume", "idle_pitch", "max_pitch", "skid_volume" };
                    for (auto& [k, val] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_vehicle: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    if (auto w = opts->get<sol::optional<sol::table>>("wheels"))
                        for (size_t i = 1; i <= w->size(); i++) v.Wheels.push_back(WheelFromLua(w->get<sol::table>(i)));
                    v.MaxSteer = opts->get<sol::optional<float>>("max_steer").value_or(v.MaxSteer);
                    v.EngineTorque = std::max(opts->get<sol::optional<float>>("engine_torque").value_or(v.EngineTorque), 0.0f);
                    v.MaxRpm = std::max(opts->get<sol::optional<float>>("max_rpm").value_or(v.MaxRpm), 1100.0f);
                    v.BrakeTorque = std::max(opts->get<sol::optional<float>>("brake_torque").value_or(v.BrakeTorque), 0.0f);
                    v.HandbrakeTorque = std::max(opts->get<sol::optional<float>>("handbrake_torque").value_or(v.HandbrakeTorque), 0.0f);
                    v.Grip = std::max(opts->get<sol::optional<float>>("grip").value_or(v.Grip), 0.0f);
                    v.AntiRoll = std::max(opts->get<sol::optional<float>>("anti_roll").value_or(v.AntiRoll), 0.0f);
                    v.MaxTilt = std::clamp(opts->get<sol::optional<float>>("max_tilt").value_or(v.MaxTilt), 1.0f, 180.0f);
                    v.EngineSound = opts->get<sol::optional<std::string>>("engine_sound").value_or("");
                    v.SkidSound = opts->get<sol::optional<std::string>>("skid_sound").value_or("");
                    v.EngineVolume = std::max(opts->get<sol::optional<float>>("engine_volume").value_or(v.EngineVolume), 0.0f);
                    v.IdlePitch = std::clamp(opts->get<sol::optional<float>>("idle_pitch").value_or(v.IdlePitch), 0.05f, 8.0f);
                    v.MaxPitch = std::clamp(opts->get<sol::optional<float>>("max_pitch").value_or(v.MaxPitch), 0.05f, 8.0f);
                    v.SkidVolume = std::max(opts->get<sol::optional<float>>("skid_volume").value_or(v.SkidVolume), 0.0f);
                }
                e.Owner->Registry().emplace_or_replace<VehicleComponent>(e.Handle, v);
                return VehicleRef{ e };
            },
            "trail", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<TrailRef> {
                if (e.Has<TrailComponent>()) return TrailRef{ e };
                return sol::nullopt;
            }),
            // add_trail{ time, width, end_width, color, end_color, alpha, end_alpha, emission, min_distance, texture, additive,
            // align = "camera" | "local", emitting }: unknown keys are errors
            "add_trail", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                TrailComponent t;
                if (opts) {
                    static const std::set<std::string> known = { "time", "width", "end_width", "color", "end_color", "alpha", "end_alpha",
                        "emission", "min_distance", "texture", "additive", "align", "emitting" };
                    for (auto& [k, val] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_trail: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    t.Time = std::max(opts->get<sol::optional<float>>("time").value_or(t.Time), 0.01f);
                    t.Width = std::max(opts->get<sol::optional<float>>("width").value_or(t.Width), 0.0f);
                    t.EndWidth = std::max(opts->get<sol::optional<float>>("end_width").value_or(t.EndWidth), 0.0f);
                    if (auto c = opts->get<sol::optional<glm::vec3>>("color")) t.StartColor = glm::vec4(*c, t.StartColor.a);
                    if (auto c = opts->get<sol::optional<glm::vec3>>("end_color")) t.EndColor = glm::vec4(*c, t.EndColor.a);
                    t.StartColor.a = opts->get<sol::optional<float>>("alpha").value_or(t.StartColor.a);
                    t.EndColor.a = opts->get<sol::optional<float>>("end_alpha").value_or(t.EndColor.a);
                    t.Emission = std::max(opts->get<sol::optional<float>>("emission").value_or(t.Emission), 0.0f);
                    t.MinDistance = std::max(opts->get<sol::optional<float>>("min_distance").value_or(t.MinDistance), 0.001f);
                    if (auto tex = opts->get<sol::optional<std::string>>("texture"); tex && !tex->empty()) t.Texture = LuaDecalTexture(*tex);
                    t.Additive = opts->get<sol::optional<bool>>("additive").value_or(t.Additive);
                    if (auto a = opts->get<sol::optional<std::string>>("align")) {
                        if (*a == "camera") t.Align = TrailAlign::Camera;
                        else if (*a == "local") t.Align = TrailAlign::Local;
                        else throw std::runtime_error("add_trail: align \"camera\" or \"local\"");
                    }
                    t.Emitting = opts->get<sol::optional<bool>>("emitting").value_or(t.Emitting);
                }
                e.Owner->Registry().emplace_or_replace<TrailComponent>(e.Handle, t);
                return TrailRef{ e };
            },
            "cloth", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<ClothRef> {
                if (e.Has<ClothComponent>()) return ClothRef{ e };
                return sol::nullopt;
            }),
            // add_cloth{ shape = "cloth"|"ball", width, height, segments, mass, stiffness, bend, damping, friction, pressure,
            //            thickness, wind, gravity_scale, tear, pin = "none"|"top"|"top_corners"|"corners"|"left" } (a Mesh Renderer too)
            "add_cloth", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ClothComponent c;
                if (opts) {
                    static const std::set<std::string> known = { "shape", "width", "height", "segments", "mass", "stiffness", "bend",
                        "damping", "friction", "pressure", "thickness", "wind", "gravity_scale", "pin", "tear", "buoyancy" };
                    for (auto& [k, val] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_cloth: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    if (auto s = opts->get<sol::optional<std::string>>("shape"))
                        if (!ClothShapeFromName(*s, c.Shape)) throw std::runtime_error("add_cloth: shape \"cloth\" or \"ball\"");
                    if (c.Shape == ClothShape::Ball) c.Size = glm::vec2(1.0f), c.Pin = ClothPin::None;
                    if (auto p = opts->get<sol::optional<std::string>>("pin"))
                        if (!ClothPinFromName(*p, c.Pin)) throw std::runtime_error("add_cloth: pin none, top, top_corners, corners or left");
                    c.Size.x = std::max(opts->get<sol::optional<float>>("width").value_or(c.Size.x), 0.01f);
                    c.Size.y = std::max(opts->get<sol::optional<float>>("height").value_or(c.Size.y), 0.01f);
                    c.Segments = std::clamp(opts->get<sol::optional<int>>("segments").value_or((int)c.Segments), 2, 64);
                    c.Mass = std::max(opts->get<sol::optional<float>>("mass").value_or(c.Mass), 0.001f);
                    c.Stiffness = std::clamp(opts->get<sol::optional<float>>("stiffness").value_or(c.Stiffness), 0.0f, 1.0f);
                    c.Bend = std::clamp(opts->get<sol::optional<float>>("bend").value_or(c.Bend), 0.0f, 1.0f);
                    c.Damping = std::max(opts->get<sol::optional<float>>("damping").value_or(c.Damping), 0.0f);
                    c.Friction = std::max(opts->get<sol::optional<float>>("friction").value_or(c.Friction), 0.0f);
                    c.Pressure = std::max(opts->get<sol::optional<float>>("pressure").value_or(c.Pressure), 0.0f);
                    c.Thickness = std::max(opts->get<sol::optional<float>>("thickness").value_or(c.Thickness), 0.0f);
                    c.Wind = opts->get<sol::optional<float>>("wind").value_or(c.Wind);
                    c.GravityScale = opts->get<sol::optional<float>>("gravity_scale").value_or(c.GravityScale);
                    c.Tear = std::max(opts->get<sol::optional<float>>("tear").value_or(c.Tear), 0.0f);
                    c.Buoyancy = std::max(opts->get<sol::optional<float>>("buoyancy").value_or(c.Buoyancy), 0.0f);
                }
                auto& reg = e.Owner->Registry();
                reg.emplace_or_replace<ClothComponent>(e.Handle, c);
                if (!reg.all_of<MeshRendererComponent>(e.Handle)) reg.emplace<MeshRendererComponent>(e.Handle).DoubleSided = c.Shape == ClothShape::Cloth;
                return ClothRef{ e };
            },
            "probe", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<ProbeRef> {
                if (e.Has<ReflectionProbeComponent>()) return ProbeRef{ e };
                return sol::nullopt;
            }),
            "add_probe", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ReflectionProbeComponent p;
                if (opts) {
                    p.Size = glm::max(opts->get<sol::optional<glm::vec3>>("size").value_or(p.Size), glm::vec3(0.01f));
                    p.BlendDistance = std::max(opts->get_or<float>("blend_distance", p.BlendDistance), 0.0f);
                    p.BoxProjection = opts->get_or<bool>("box_projection", p.BoxProjection);
                    p.Intensity = std::max(opts->get_or<float>("intensity", p.Intensity), 0.0f);
                    p.Diffuse = opts->get_or<bool>("diffuse", p.Diffuse);
                    p.Realtime = opts->get_or<bool>("realtime", p.Realtime);
                    p.FacesPerFrame = std::clamp(opts->get_or<int>("faces_per_frame", p.FacesPerFrame), 1, 6);
                    p.Interval = std::max(opts->get_or<float>("interval", p.Interval), 0.0f);
                }
                e.Owner->Registry().emplace_or_replace<ReflectionProbeComponent>(e.Handle, p);
                return ProbeRef{ e };
            },
            "light_volume", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<LightVolumeRef> {
                if (e.Has<LightProbeVolumeComponent>()) return LightVolumeRef{ e };
                return sol::nullopt;
            }),
            "add_light_volume", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                LightProbeVolumeComponent v;
                if (opts) {
                    for (auto& [k, val] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        if (key != "size" && key != "spacing" && key != "blend_distance" && key != "intensity" && key != "validity" &&
                            key != "ignore_moving")
                            throw std::runtime_error("add_light_volume: unknown key '" + key + "'");
                    }
                    v.Size = glm::max(opts->get<sol::optional<glm::vec3>>("size").value_or(v.Size), glm::vec3(0.1f));
                    v.Spacing = std::max(opts->get<sol::optional<float>>("spacing").value_or(v.Spacing), 0.1f);
                    v.BlendDistance = std::max(opts->get<sol::optional<float>>("blend_distance").value_or(v.BlendDistance), 0.0f);
                    v.Intensity = std::max(opts->get<sol::optional<float>>("intensity").value_or(v.Intensity), 0.0f);
                    v.Validity = std::clamp(opts->get<sol::optional<float>>("validity").value_or(v.Validity), 0.0f, 1.0f);
                    v.IgnoreMoving = opts->get<sol::optional<bool>>("ignore_moving").value_or(v.IgnoreMoving);
                }
                e.Owner->Registry().emplace_or_replace<LightProbeVolumeComponent>(e.Handle, v);
                return LightVolumeRef{ e };
            },
            "decal", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<DecalRef> {
                if (e.Has<DecalComponent>()) return DecalRef{ e };
                return sol::nullopt;
            }),
            "add_decal", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                DecalComponent d;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "size", "shape", "texture", "color", "alpha", "thickness", "fill", "softness", "emission", "visible",
                                                       "normal_map", "normal_strength", "on_glass" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                            throw std::runtime_error("add_decal: unknown key '" + key + "'");
                    }
                    d.Size = glm::max(opts->get<sol::optional<glm::vec3>>("size").value_or(d.Size), glm::vec3(0.001f));
                    if (auto s = opts->get<sol::optional<std::string>>("shape")) d.Shape = LuaDecalShape(*s);
                    if (auto t = opts->get<sol::optional<std::string>>("texture")) { d.Texture = LuaDecalTexture(*t); if (d.Texture) d.Shape = Decal::Shape::Texture; }
                    d.Color = opts->get<sol::optional<glm::vec3>>("color").value_or(d.Color);
                    d.Alpha = std::clamp(opts->get<sol::optional<float>>("alpha").value_or(d.Alpha), 0.0f, 1.0f);
                    d.Thickness = std::clamp(opts->get<sol::optional<float>>("thickness").value_or(d.Thickness), 0.0f, 1.0f);
                    d.Fill = std::clamp(opts->get<sol::optional<float>>("fill").value_or(d.Fill), 0.0f, 1.0f);
                    d.Softness = std::clamp(opts->get<sol::optional<float>>("softness").value_or(d.Softness), 0.0f, 1.0f);
                    d.Emission = std::max(opts->get<sol::optional<float>>("emission").value_or(d.Emission), 0.0f);
                    d.Visible = opts->get<sol::optional<bool>>("visible").value_or(true);
                    if (auto nm = opts->get<sol::optional<std::string>>("normal_map")) d.NormalMap = nm->empty() ? nullptr : LuaDecalNormal(*nm);
                    d.NormalStrength = std::clamp(opts->get<sol::optional<float>>("normal_strength").value_or(d.NormalStrength), 0.0f, 4.0f);
                    d.OnGlass = opts->get<sol::optional<bool>>("on_glass").value_or(false);
                }
                e.Owner->Registry().emplace_or_replace<DecalComponent>(e.Handle, d);
                return DecalRef{ e };
            },
            "water", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<WaterRef> {
                if (e.Has<WaterComponent>()) return WaterRef{ e };
                return sol::nullopt;
            }),
            // e:add_water{ width, length, depth, density, drag, angular_drag, current, follow_material, wave_direction,
            //              wavelength, wave_height, wave_speed, caustics, caustic_size, caustic_speed, splashes,
            //              splash_speed, splash_sound } (unknown keys are errors)
            "add_water", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                WaterComponent w;
                if (opts) {
                    static const std::set<std::string> known = { "width", "length", "depth", "density", "drag", "angular_drag",
                        "current", "follow_material", "wave_direction", "wavelength", "wave_height", "wave_speed", "caustics",
                        "caustic_size", "caustic_speed", "splashes", "splash_speed", "splash_sound" };
                    for (auto& [k, v] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_water: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    w.Size.x = std::max(opts->get<sol::optional<float>>("width").value_or(w.Size.x), 0.01f);
                    w.Size.y = std::max(opts->get<sol::optional<float>>("length").value_or(w.Size.y), 0.01f);
                    w.Depth = std::max(opts->get<sol::optional<float>>("depth").value_or(w.Depth), 0.01f);
                    w.Density = std::max(opts->get<sol::optional<float>>("density").value_or(w.Density), 0.0f);
                    w.Drag = std::max(opts->get<sol::optional<float>>("drag").value_or(w.Drag), 0.0f);
                    w.AngularDrag = std::max(opts->get<sol::optional<float>>("angular_drag").value_or(w.AngularDrag), 0.0f);
                    w.Current = opts->get<sol::optional<glm::vec3>>("current").value_or(w.Current);
                    w.FollowMaterial = opts->get<sol::optional<bool>>("follow_material").value_or(w.FollowMaterial);
                    if (auto d = opts->get<sol::optional<glm::vec3>>("wave_direction")) w.WaveDirection = { d->x, d->z };
                    w.Wavelength = std::max(opts->get<sol::optional<float>>("wavelength").value_or(w.Wavelength), 0.01f);
                    w.WaveHeight = std::max(opts->get<sol::optional<float>>("wave_height").value_or(w.WaveHeight), 0.0f);
                    w.WaveSpeed = opts->get<sol::optional<float>>("wave_speed").value_or(w.WaveSpeed);
                    w.Caustics = std::max(opts->get<sol::optional<float>>("caustics").value_or(w.Caustics), 0.0f);
                    w.CausticSize = std::max(opts->get<sol::optional<float>>("caustic_size").value_or(w.CausticSize), 0.05f);
                    w.CausticSpeed = opts->get<sol::optional<float>>("caustic_speed").value_or(w.CausticSpeed);
                    w.Splashes = opts->get<sol::optional<bool>>("splashes").value_or(w.Splashes);
                    w.SplashSpeed = std::max(opts->get<sol::optional<float>>("splash_speed").value_or(w.SplashSpeed), 0.0f);
                    w.SplashSound = opts->get<sol::optional<std::string>>("splash_sound").value_or(w.SplashSound);
                }
                e.Owner->Registry().emplace_or_replace<WaterComponent>(e.Handle, w);
                return WaterRef{ e };
            },
            "spline", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<SplineRef> {
                if (e.Has<SplineComponent>()) return SplineRef{ e };
                return sol::nullopt;
            }),
            // e:add_spline{ points = { vec3, ... } (the entity's space), closed } (unknown keys are errors)
            "add_spline", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                SplineComponent s;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        if (key != "points" && key != "closed") throw std::runtime_error("add_spline: unknown key '" + key + "'");
                    }
                    if (auto pts = opts->get<sol::optional<sol::table>>("points")) {
                        s.Points.clear();
                        for (size_t i = 1; i <= pts->size(); i++) {
                            auto p = pts->get<sol::optional<glm::vec3>>(i);
                            if (!p) throw std::runtime_error("add_spline: point " + std::to_string(i) + " is not a vec3");
                            s.Points.push_back(*p);
                        }
                    }
                    s.Closed = opts->get<sol::optional<bool>>("closed").value_or(false);
                }
                e.Owner->Registry().emplace_or_replace<SplineComponent>(e.Handle, s);
                return SplineRef{ e };
            },
            "road", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<RoadRef> {
                if (e.Has<RoadComponent>()) return RoadRef{ e };
                return sol::nullopt;
            }),
            // e:add_road{ kind = "road" | "river", width, lift, conform, step, uv_length, falloff, depth, flow, material }:
            // also a spline if it has none, a Mesh Renderer (material: the given one, else Materials/road.mat or, for a
            // river, Materials/water.mat) and, for a river, Water (so it floats things). Unknown keys / kinds are errors.
            "add_road", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                RoadComponent r;
                std::string material;
                if (opts) {
                    static const std::set<std::string> known = { "kind", "width", "lift", "conform", "step", "uv_length",
                        "falloff", "depth", "flow", "material" };
                    for (auto& [k, v] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_road: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    if (auto kind = opts->get<sol::optional<std::string>>("kind"))
                        if (!RoadKindFromName(*kind, r.Kind)) throw std::runtime_error("add_road: unknown kind '" + *kind + "' (road, river)");
                    r.Width = std::max(opts->get<sol::optional<float>>("width").value_or(r.Width), 0.01f);
                    r.Lift = opts->get<sol::optional<float>>("lift").value_or(r.Lift);
                    r.Conform = opts->get<sol::optional<bool>>("conform").value_or(r.Conform);
                    r.Step = std::clamp(opts->get<sol::optional<float>>("step").value_or(r.Step), 0.25f, 10.0f);
                    r.UVLength = std::max(opts->get<sol::optional<float>>("uv_length").value_or(r.UVLength), 0.01f);
                    r.Falloff = std::max(opts->get<sol::optional<float>>("falloff").value_or(r.Falloff), 0.0f);
                    r.Depth = std::max(opts->get<sol::optional<float>>("depth").value_or(r.Depth), 0.01f);
                    r.Flow = opts->get<sol::optional<float>>("flow").value_or(r.Flow);
                    material = opts->get<sol::optional<std::string>>("material").value_or("");
                }
                auto& reg = e.Owner->Registry();
                if (!reg.all_of<SplineComponent>(e.Handle)) reg.emplace<SplineComponent>(e.Handle);
                const bool river = r.Kind == RoadKind::River;
                if (material.empty() && !reg.all_of<MeshRendererComponent>(e.Handle)) material = river ? "Materials/water.mat" : "Materials/road.mat";
                auto& mr = reg.get_or_emplace<MeshRendererComponent>(e.Handle);
                if (!material.empty()) mr.Materials = { MaterialSlotFor(material) };
                if (river) { mr.Alpha = AlphaMode::Blend; mr.CastShadows = false; }   // see-through water
                if (river && !reg.all_of<WaterComponent>(e.Handle)) reg.emplace<WaterComponent>(e.Handle);
                reg.emplace_or_replace<RoadComponent>(e.Handle, r);
                return RoadRef{ e };
            },
            "reverb_zone", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<ReverbZoneRef> {
                if (e.Has<ReverbZoneComponent>()) return ReverbZoneRef{ e };
                return sol::nullopt;
            }),
            "add_reverb_zone", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ReverbZoneComponent z;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "size", "blend_distance", "wet", "room", "damping", "echo_wet", "echo_delay", "echo_decay" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                            throw std::runtime_error("add_reverb_zone: unknown key '" + key + "'");
                    }
                    z.Size = glm::max(opts->get<sol::optional<glm::vec3>>("size").value_or(z.Size), glm::vec3(0.01f));
                    z.BlendDistance = std::max(opts->get<sol::optional<float>>("blend_distance").value_or(z.BlendDistance), 0.0f);
                    z.Wet = std::clamp(opts->get<sol::optional<float>>("wet").value_or(z.Wet), 0.0f, 1.0f);
                    z.Room = std::clamp(opts->get<sol::optional<float>>("room").value_or(z.Room), 0.0f, 1.0f);
                    z.Damping = std::clamp(opts->get<sol::optional<float>>("damping").value_or(z.Damping), 0.0f, 1.0f);
                    z.EchoWet = std::clamp(opts->get<sol::optional<float>>("echo_wet").value_or(z.EchoWet), 0.0f, 1.0f);
                    z.EchoDelay = std::clamp(opts->get<sol::optional<float>>("echo_delay").value_or(z.EchoDelay), 0.01f, 2.0f);
                    z.EchoDecay = std::clamp(opts->get<sol::optional<float>>("echo_decay").value_or(z.EchoDecay), 0.0f, 0.95f);
                }
                e.Owner->Registry().emplace_or_replace<ReverbZoneComponent>(e.Handle, z);
                return ReverbZoneRef{ e };
            },
            "perception", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<PerceptionRef> {
                if (e.Has<PerceptionComponent>()) return PerceptionRef{ e };
                return sol::nullopt;
            }),
            // add_perception{ team, sight, sight_range, sight_angle, near_range, eye_height, target_height, notice,
            //                 hearing, hearing_scale, memory, enabled } (unknown key = error)
            "add_perception", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                PerceptionComponent p;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "team", "sight", "sight_range", "sight_angle", "near_range", "eye_height",
                                                       "target_height", "notice", "hearing", "hearing_scale", "memory", "enabled" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                            throw std::runtime_error("add_perception: unknown key '" + key + "'");
                    }
                    p.Team = opts->get<sol::optional<std::string>>("team").value_or(p.Team);
                    p.Sight = opts->get<sol::optional<bool>>("sight").value_or(p.Sight);
                    p.SightRange = std::max(opts->get<sol::optional<float>>("sight_range").value_or(p.SightRange), 0.0f);
                    p.SightAngle = std::clamp(opts->get<sol::optional<float>>("sight_angle").value_or(p.SightAngle), 0.0f, 360.0f);
                    p.NearRange = std::max(opts->get<sol::optional<float>>("near_range").value_or(p.NearRange), 0.0f);
                    p.EyeHeight = opts->get<sol::optional<float>>("eye_height").value_or(p.EyeHeight);
                    p.TargetHeight = std::max(opts->get<sol::optional<float>>("target_height").value_or(p.TargetHeight), 0.0f);
                    p.Notice = std::max(opts->get<sol::optional<float>>("notice").value_or(p.Notice), 0.01f);
                    p.Hearing = opts->get<sol::optional<bool>>("hearing").value_or(p.Hearing);
                    p.HearingScale = std::max(opts->get<sol::optional<float>>("hearing_scale").value_or(p.HearingScale), 0.0f);
                    p.Memory = std::max(opts->get<sol::optional<float>>("memory").value_or(p.Memory), 0.0f);
                    p.Enabled = opts->get<sol::optional<bool>>("enabled").value_or(p.Enabled);
                }
                e.Owner->Registry().emplace_or_replace<PerceptionComponent>(e.Handle, p);
                return PerceptionRef{ e };
            },
            "lip_sync", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<LipSyncRef> {
                if (e.Has<LipSyncComponent>()) return LipSyncRef{ e };
                return sol::nullopt;
            }),
            // add_lip_sync{ source = "Speaker", strength = 1, smoothing = 0.05, auto = true, visemes = { A = { closed = 1 } } }
            "add_lip_sync", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                LipSyncComponent l;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "source", "strength", "smoothing", "auto", "visemes" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                            throw std::runtime_error("add_lip_sync: unknown key '" + key + "'");
                    }
                    l.Source = opts->get<sol::optional<std::string>>("source").value_or("");
                    l.Strength = std::clamp(opts->get<sol::optional<float>>("strength").value_or(l.Strength), 0.0f, 4.0f);
                    l.Smoothing = std::clamp(opts->get<sol::optional<float>>("smoothing").value_or(l.Smoothing), 0.0f, 1.0f);
                    l.Auto = opts->get<sol::optional<bool>>("auto").value_or(true);
                    if (auto t = opts->get<sol::optional<sol::table>>("visemes")) l.Visemes = LuaVisemes(*t);
                }
                e.Owner->Registry().emplace_or_replace<LipSyncComponent>(e.Handle, l);
                return LipSyncRef{ e };
            },
            "map_marker", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<MapMarkerRef> {
                if (e.Has<MapMarkerComponent>()) return MapMarkerRef{ e };
                return sol::nullopt;
            }),
            "add_map_marker", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                MapMarkerComponent m;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "icon", "color", "label", "size", "world", "map", "height", "range", "edge", "visible" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* x) { return key == x; }) == std::end(known))
                            throw std::runtime_error("add_map_marker: unknown key '" + key + "'");
                    }
                    m.Icon = opts->get<sol::optional<std::string>>("icon").value_or(m.Icon);
                    m.Color = opts->get<sol::optional<glm::vec3>>("color").value_or(m.Color);
                    m.Label = opts->get<sol::optional<std::string>>("label").value_or("");
                    m.Size = std::clamp(opts->get<sol::optional<float>>("size").value_or(1.0f), 0.05f, 20.0f);
                    m.World = opts->get<sol::optional<bool>>("world").value_or(true);
                    m.Map = opts->get<sol::optional<bool>>("map").value_or(true);
                    m.Height = opts->get<sol::optional<float>>("height").value_or(m.Height);
                    m.Range = std::max(opts->get<sol::optional<float>>("range").value_or(0.0f), 0.0f);
                    m.Edge = opts->get<sol::optional<bool>>("edge").value_or(false);
                    m.Visible = opts->get<sol::optional<bool>>("visible").value_or(true);
                }
                e.Owner->Registry().emplace_or_replace<MapMarkerComponent>(e.Handle, m);
                return MapMarkerRef{ e };
            },
            "nav_link", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<NavLinkRef> {
                if (e.Has<NavLinkComponent>()) return NavLinkRef{ e };
                return sol::nullopt;
            }),
            "add_nav_link", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                NavLinkComponent n;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "to", "end", "bidirectional", "cost", "kind", "enabled", "door", "auto_open", "open_delay", "hold_open" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* x) { return key == x; }) == std::end(known))
                            throw std::runtime_error("add_nav_link: unknown key '" + key + "'");
                    }
                    if (auto to = opts->get<sol::optional<glm::vec3>>("to"))   // a world point
                        n.End = glm::vec3(glm::inverse(e.Owner->GetWorldMatrix(e.Handle)) * glm::vec4(*to, 1.0f));
                    n.End = opts->get<sol::optional<glm::vec3>>("end").value_or(n.End);
                    n.Bidirectional = opts->get<sol::optional<bool>>("bidirectional").value_or(true);
                    n.Cost = std::max(opts->get<sol::optional<float>>("cost").value_or(0.0f), 0.0f);
                    n.Kind = opts->get<sol::optional<std::string>>("kind").value_or(n.Kind);
                    n.Enabled = opts->get<sol::optional<bool>>("enabled").value_or(true);
                    n.Door = opts->get<sol::optional<bool>>("door").value_or(false);
                    n.AutoOpen = opts->get<sol::optional<bool>>("auto_open").value_or(false);
                    n.OpenDelay = std::max(opts->get<sol::optional<float>>("open_delay").value_or(0.5f), 0.0f);
                    n.HoldOpen = std::max(opts->get<sol::optional<float>>("hold_open").value_or(2.0f), 0.0f);
                    if (n.AutoOpen) n.Door = true;
                }
                e.Owner->Registry().emplace_or_replace<NavLinkComponent>(e.Handle, n);
                return NavLinkRef{ e };
            },
            "ragdoll", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<RagdollRef> {
                if (e.Has<RagdollComponent>()) return RagdollRef{ e };
                return sol::nullopt;
            }),
            // add_ragdoll{ mass, friction, joint_friction, blend_out, hitboxes, active, motor, motor_frequency, hold,
            //   parts = { { bone, ... }, ... } }:
            // without parts they are fitted to the skeleton. Needs a skinned model; adds an Animator if there is none.
            "add_ragdoll", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                auto& reg = e.Owner->Registry();
                const auto* mr = reg.try_get<MeshRendererComponent>(e.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (!model || !model->IsSkinned()) throw std::runtime_error("add_ragdoll: the entity needs a skinned model (a mesh with bones)");
                RagdollComponent rc;
                if (opts && opts->get<sol::optional<sol::table>>("parts")) rc.Parts = RagdollPartsFrom(opts->get<sol::table>("parts"));
                else if (FitRagdoll(*model, mr->LocalOffset, rc) == 0) throw std::runtime_error("add_ragdoll: no bones to fit parts to");
                if (opts) {
                    rc.Mass = std::max(opts->get<sol::optional<float>>("mass").value_or(rc.Mass), 0.1f);
                    rc.Friction = std::max(opts->get<sol::optional<float>>("friction").value_or(rc.Friction), 0.0f);
                    rc.JointFriction = std::max(opts->get<sol::optional<float>>("joint_friction").value_or(rc.JointFriction), 0.0f);
                    rc.BlendOut = std::max(opts->get<sol::optional<float>>("blend_out").value_or(rc.BlendOut), 0.0f);
                    rc.Hitboxes = opts->get<sol::optional<bool>>("hitboxes").value_or(false);
                    rc.Active = opts->get<sol::optional<bool>>("active").value_or(false);
                    rc.Motor = std::clamp(opts->get<sol::optional<float>>("motor").value_or(rc.Motor), 0.0f, 1.0f);
                    rc.MotorFrequency = std::clamp(opts->get<sol::optional<float>>("motor_frequency").value_or(rc.MotorFrequency), 0.5f, 30.0f);
                    rc.Hold = std::clamp(opts->get<sol::optional<float>>("hold").value_or(rc.Hold), 0.0f, 1.0f);
                    rc.Balance = std::clamp(opts->get<sol::optional<float>>("balance").value_or(rc.Balance), 0.0f, 1.0f);
                    rc.BalanceLimit = std::max(opts->get<sol::optional<float>>("balance_limit").value_or(rc.BalanceLimit), 0.01f);
                    rc.Stepping = opts->get<sol::optional<bool>>("stepping").value_or(false);
                    rc.StepTrigger = std::max(opts->get<sol::optional<float>>("step_trigger").value_or(rc.StepTrigger), 0.005f);
                    rc.StepLength = std::max(opts->get<sol::optional<float>>("step_length").value_or(rc.StepLength), 0.01f);
                    rc.StepTime = std::max(opts->get<sol::optional<float>>("step_time").value_or(rc.StepTime), 0.05f);
                    rc.StepHeight = std::max(opts->get<sol::optional<float>>("step_height").value_or(rc.StepHeight), 0.0f);
                    rc.Buoyancy = std::max(opts->get<sol::optional<float>>("buoyancy").value_or(rc.Buoyancy), 0.0f);
                }
                if (!reg.all_of<AnimatorComponent>(e.Handle)) reg.emplace<AnimatorComponent>(e.Handle);
                reg.emplace_or_replace<RagdollComponent>(e.Handle, rc);
                return RagdollRef{ e };
            },
            "camera", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<CameraRef> {
                if (e.Has<CameraComponent>()) return CameraRef{ e };
                return sol::nullopt;
            }),
            "add_camera", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                CameraComponent c;
                if (opts) {
                    c.FOV = opts->get_or<float>("fov", c.FOV);
                    c.Near = opts->get_or<float>("near", c.Near);
                    c.Far = opts->get_or<float>("far", c.Far);
                    c.Primary = opts->get_or<bool>("primary", c.Primary);
                    c.SmallObjects = std::max(opts->get_or<float>("small_objects", c.SmallObjects), 0.0f);
                    c.GrassDistance = std::max(opts->get_or<float>("grass_distance", c.GrassDistance), 0.0f);
                }
                e.Owner->Registry().emplace_or_replace<CameraComponent>(e.Handle, c);
                return CameraRef{ e };
            },
            // Turn so local -Z (forward) points at target. `up` defaults to world up.
            // Shown or hidden (runtime, not saved): the entity and every mesh below it; hidden ones cast no shadow.
            // Reading it says whether the entity's own mesh (or, without one, its first child's) is shown.
            "visible", sol::property(
                [](const ScriptEntity& e) {
                    if (!e.Valid()) return false;
                    std::vector<entt::entity> todo{ e.Handle };
                    for (size_t i = 0; i < todo.size(); i++) {
                        if (auto* mr = e.Owner->Registry().try_get<MeshRendererComponent>(todo[i])) return !mr->Hidden;
                        for (entt::entity child : e.Owner->GetChildren(todo[i])) todo.push_back(child);
                    }
                    return true;
                },
                [](const ScriptEntity& e, bool v) {
                    if (!e.Valid()) return;
                    std::vector<entt::entity> todo{ e.Handle };
                    for (size_t i = 0; i < todo.size(); i++) {
                        if (auto* mr = e.Owner->Registry().try_get<MeshRendererComponent>(todo[i])) mr->Hidden = !v;
                        for (entt::entity child : e.Owner->GetChildren(todo[i])) todo.push_back(child);
                    }
                }),
            // A hit flash: the entity and every mesh below it glow `color` and fade back over `seconds`
            "flash", [](const ScriptEntity& e, sol::optional<glm::vec3> color, sol::optional<float> seconds, sol::optional<float> strength) {
                if (!e.Valid()) return;
                const glm::vec3 c = glm::pow(glm::clamp(color.value_or(glm::vec3(1.0f)), glm::vec3(0.0f), glm::vec3(1.0f)), glm::vec3(2.2f))
                    * std::max(0.0f, strength.value_or(3.0f));
                const float t = std::max(0.01f, seconds.value_or(0.25f));
                std::vector<entt::entity> todo{ e.Handle };
                for (size_t i = 0; i < todo.size(); i++) {
                    if (auto* mr = e.Owner->Registry().try_get<MeshRendererComponent>(todo[i])) {
                        mr->FlashColor = c;
                        mr->FlashTime = mr->FlashDuration = t;
                    }
                    for (entt::entity child : e.Owner->GetChildren(todo[i])) todo.push_back(child);
                }
            },
            "look_at", [](const ScriptEntity& e, const glm::vec3& target, sol::optional<glm::vec3> up) {
                e.Get<TransformComponent>();
                const glm::vec3 d = target - glm::vec3(e.Owner->GetWorldMatrix(e.Handle)[3]);   // in world space
                if (glm::dot(d, d) < 1e-10f) return;
                const glm::vec3 dir = glm::normalize(d);
                glm::vec3 u = up ? glm::normalize(*up) : glm::vec3(0.0f, 1.0f, 0.0f);
                if (std::abs(glm::dot(dir, u)) > 0.999f) u = glm::vec3(0.0f, 0.0f, 1.0f);   // looking straight up/down
                e.Owner->SetWorldRotation(e.Handle, glm::quatLookAt(dir, u));
            },
            "particles", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<ParticlesRef> {
                if (e.Has<ParticleEmitterComponent>()) return ParticlesRef{ e };
                return sol::nullopt;
            }),
            // add_particles("Fire") or add_particles{ preset = "Fire", rate, burst, texture, additive, emitting }
            "add_particles", [this](const ScriptEntity& e, sol::object opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ParticleEmitterComponent pe;
                if (opts.is<std::string>()) {
                    if (!ApplyParticlePreset(pe, opts.as<std::string>())) throw std::runtime_error("unknown particle preset");
                }
                else if (opts.is<sol::table>()) {
                    sol::table t = opts.as<sol::table>();
                    if (auto pr = t.get<sol::optional<std::string>>("preset"); pr && !ApplyParticlePreset(pe, *pr))
                        throw std::runtime_error("unknown particle preset \"" + *pr + "\"");
                    pe.Rate = t.get<sol::optional<float>>("rate").value_or(pe.Rate);
                    pe.Burst = t.get<sol::optional<int>>("burst").value_or(pe.Burst);
                    pe.Emitting = t.get<sol::optional<bool>>("emitting").value_or(pe.Emitting);
                    pe.Additive = t.get<sol::optional<bool>>("additive").value_or(pe.Additive);
                    pe.Gpu = t.get<sol::optional<bool>>("gpu").value_or(pe.Gpu);
                    pe.MaxParticles = std::max(1, t.get<sol::optional<int>>("max_particles").value_or(pe.MaxParticles));
                    pe.Turbulence = t.get<sol::optional<float>>("turbulence").value_or(pe.Turbulence);
                    pe.TurbulenceScale = std::max(0.01f, t.get<sol::optional<float>>("turbulence_scale").value_or(pe.TurbulenceScale));
                    pe.Stretch = std::max(0.0f, t.get<sol::optional<float>>("stretch").value_or(pe.Stretch));
                    pe.Collide = t.get<sol::optional<bool>>("collide").value_or(pe.Collide);
                    pe.Bounce = std::clamp(t.get<sol::optional<float>>("bounce").value_or(pe.Bounce), 0.0f, 1.0f);
                    if (sol::object lit = t["lit"]; lit.valid())     // a number 0..1, or true / false
                        pe.Lit = lit.is<bool>() ? (lit.as<bool>() ? 1.0f : 0.0f) : std::clamp(lit.as<float>(), 0.0f, 1.0f);
                    pe.GpuSort = t.get<sol::optional<bool>>("sort").value_or(pe.GpuSort);
                    pe.PerPixel = t.get<sol::optional<bool>>("lit_per_pixel").value_or(pe.PerPixel);
                    pe.CastShadows = t.get<sol::optional<bool>>("cast_shadows").value_or(pe.CastShadows);
                    pe.ShadowDensity = std::clamp(t.get<sol::optional<float>>("shadow_density").value_or(pe.ShadowDensity), 0.0f, 4.0f);
                    // ranges: { min, max } or one number
                    auto range = [&](const char* key, glm::vec2& out) {
                        sol::object o = t[key];
                        if (o.is<float>()) out = glm::vec2(o.as<float>());
                        else if (o.is<sol::table>()) {
                            sol::table r = o.as<sol::table>();
                            out = glm::vec2(r.get_or(1, out.x), r.get_or(2, r.get_or(1, out.y)));
                        }
                    };
                    range("lifetime", pe.Lifetime);
                    range("speed", pe.Speed);
                    if (auto v = t.get<sol::optional<glm::vec3>>("direction")) pe.Direction = *v;
                    pe.Spread = t.get<sol::optional<float>>("spread").value_or(pe.Spread);
                    pe.GravityScale = t.get<sol::optional<float>>("gravity_scale").value_or(pe.GravityScale);
                    pe.Drag = t.get<sol::optional<float>>("drag").value_or(pe.Drag);
                    range("size", pe.Size);
                    if (auto s = t.get<sol::optional<std::string>>("shape")) {
                        if (*s == "point") pe.Shape = EmitShape::Point;
                        else if (*s == "sphere") pe.Shape = EmitShape::Sphere;
                        else if (*s == "box") pe.Shape = EmitShape::Box;
                        else throw std::runtime_error("add_particles: shape \"point\", \"sphere\" or \"box\"");
                    }
                    if (auto v = t.get<sol::optional<glm::vec3>>("shape_size")) pe.ShapeSize = *v;
                    else if (auto r = t.get<sol::optional<float>>("shape_size")) pe.ShapeSize = glm::vec3(*r);
                    if (auto tex = t.get<sol::optional<std::string>>("texture"))
                        pe.Texture = Resources.FindTexture ? Resources.FindTexture(*tex) : nullptr;
                }
                e.Owner->Registry().emplace_or_replace<ParticleEmitterComponent>(e.Handle, pe);
                return ParticlesRef{ e };
            },
            "animator", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<AnimatorRef> {
                if (e.Has<AnimatorComponent>()) return AnimatorRef{ e };
                return sol::nullopt;
            }),
            "add_animator", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                AnimatorComponent a;
                if (opts) {
                    a.Clip = opts->get_or<std::string>("clip", a.Clip);
                    a.Speed = opts->get_or<float>("speed", a.Speed);
                    a.Loop = opts->get_or<bool>("loop", a.Loop);
                    a.BlendTime = opts->get_or<float>("blend", a.BlendTime);
                    a.Graph = opts->get_or<std::string>("graph", a.Graph);   // an animation graph instead of a clip
                    if (!a.Graph.empty()) {
                        a.GraphData = Resources.LoadAnimGraph ? Resources.LoadAnimGraph(a.Graph) : nullptr;
                        if (!a.GraphData) throw std::runtime_error("can't load the animation graph \"" + a.Graph + "\"");
                    }
                }
                e.Owner->Registry().emplace_or_replace<AnimatorComponent>(e.Handle, a);
                return AnimatorRef{ e };
            },
            "audio", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<AudioRef> {
                if (e.Has<AudioSourceComponent>()) return AudioRef{ e };
                return sol::nullopt;
            }),
            "add_audio", [this](const ScriptEntity& e, const std::string& clip, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                AudioSourceComponent a;
                a.Clip = clip;
                if (opts) {
                    a.Volume = opts->get_or<float>("volume", a.Volume);
                    a.Pitch = opts->get_or<float>("pitch", a.Pitch);
                    a.Loop = opts->get_or<bool>("loop", a.Loop);
                    a.Spatial = opts->get_or<bool>("spatial", a.Spatial);
                    a.PlayOnStart = opts->get_or<bool>("play", a.PlayOnStart);
                    a.MinDistance = opts->get_or<float>("min_distance", a.MinDistance);
                    a.MaxDistance = opts->get_or<float>("max_distance", a.MaxDistance);
                    if (auto bus = opts->get<sol::optional<std::string>>("bus")) a.Bus = LuaAudioBus(*bus);
                    a.Occlusion = std::clamp(opts->get<sol::optional<float>>("occlusion").value_or(a.Occlusion), 0.0f, 1.0f);
                    a.Reverb = std::clamp(opts->get<sol::optional<float>>("reverb").value_or(a.Reverb), 0.0f, 1.0f);
                    a.Around = opts->get<sol::optional<bool>>("around").value_or(a.Around);
                }
                e.Owner->Registry().emplace_or_replace<AudioSourceComponent>(e.Handle, a);
                if (Audio && a.PlayOnStart) Audio->PlaySource(e.Handle);   // also restarts a replaced source
                return AudioRef{ e };
            },

            "has", [](const ScriptEntity& e, const std::string& kind) {
                if (!e.Valid()) return false;
                if (kind == "mesh")   return e.Has<MeshRendererComponent>();
                if (kind == "body")   return e.Has<RigidBodyComponent>();
                if (kind == "character") return e.Has<CharacterControllerComponent>();
                if (kind == "light")  return e.Has<PointLightComponent>();
                if (kind == "sun")    return e.Has<DirectionalLightComponent>();
                if (kind == "script") return e.Has<ScriptComponent>();
                if (kind == "spin")   return e.Has<SpinComponent>();
                if (kind == "orbit")  return e.Has<OrbitComponent>();
                if (kind == "camera") return e.Has<CameraComponent>();
                if (kind == "audio")  return e.Has<AudioSourceComponent>();
                if (kind == "collider") return e.Has<ColliderComponent>();
                if (kind == "animator") return e.Has<AnimatorComponent>();
                if (kind == "particles") return e.Has<ParticleEmitterComponent>();
                if (kind == "probe") return e.Has<ReflectionProbeComponent>();
                if (kind == "light_volume") return e.Has<LightProbeVolumeComponent>();
                if (kind == "reverb_zone") return e.Has<ReverbZoneComponent>();
                if (kind == "perception") return e.Has<PerceptionComponent>();
                if (kind == "lip_sync") return e.Has<LipSyncComponent>();
                if (kind == "water") return e.Has<WaterComponent>();
                if (kind == "spline") return e.Has<SplineComponent>();
                if (kind == "road") return e.Has<RoadComponent>();
                if (kind == "nav_link") return e.Has<NavLinkComponent>();
                if (kind == "map_marker") return e.Has<MapMarkerComponent>();
                if (kind == "decal") return e.Has<DecalComponent>();
                if (kind == "behavior") return e.Has<BehaviorTreeComponent>();
                if (kind == "joint") return e.Has<JointComponent>();
                if (kind == "vehicle") return e.Has<VehicleComponent>();
                if (kind == "cloth") return e.Has<ClothComponent>();
                if (kind == "trail") return e.Has<TrailComponent>();
                if (kind == "ragdoll") return e.Has<RagdollComponent>();
                throw std::runtime_error("unknown component kind '" + kind + "'");
            },
            "remove", [](const ScriptEntity& e, const std::string& kind) {
                if (!e.Valid()) return;
                auto& reg = e.Owner->Registry();
                if (kind == "mesh")        reg.remove<MeshRendererComponent>(e.Handle);
                else if (kind == "body")   reg.remove<RigidBodyComponent>(e.Handle);
                else if (kind == "character") reg.remove<CharacterControllerComponent>(e.Handle);
                else if (kind == "light")  reg.remove<PointLightComponent>(e.Handle);
                else if (kind == "sun")    reg.remove<DirectionalLightComponent>(e.Handle);
                else if (kind == "script") reg.remove<ScriptComponent>(e.Handle);
                else if (kind == "spin")   reg.remove<SpinComponent>(e.Handle);
                else if (kind == "orbit")  reg.remove<OrbitComponent>(e.Handle);
                else if (kind == "camera") reg.remove<CameraComponent>(e.Handle);
                else if (kind == "audio")  reg.remove<AudioSourceComponent>(e.Handle);
                else if (kind == "collider") reg.remove<ColliderComponent>(e.Handle);
                else if (kind == "animator") reg.remove<AnimatorComponent>(e.Handle);
                else if (kind == "particles") reg.remove<ParticleEmitterComponent>(e.Handle);
                else if (kind == "probe") reg.remove<ReflectionProbeComponent>(e.Handle);
                else if (kind == "light_volume") reg.remove<LightProbeVolumeComponent>(e.Handle);
                else if (kind == "reverb_zone") reg.remove<ReverbZoneComponent>(e.Handle);
                else if (kind == "perception") reg.remove<PerceptionComponent>(e.Handle);
                else if (kind == "lip_sync") reg.remove<LipSyncComponent>(e.Handle);
                else if (kind == "water") reg.remove<WaterComponent>(e.Handle);
                else if (kind == "spline") reg.remove<SplineComponent>(e.Handle);
                else if (kind == "road") reg.remove<RoadComponent>(e.Handle);
                else if (kind == "nav_link") reg.remove<NavLinkComponent>(e.Handle);
                else if (kind == "map_marker") reg.remove<MapMarkerComponent>(e.Handle);
                else if (kind == "decal") reg.remove<DecalComponent>(e.Handle);
                else if (kind == "behavior") reg.remove<BehaviorTreeComponent>(e.Handle);   // UpdateBehaviors stops the run
                else if (kind == "joint") reg.remove<JointComponent>(e.Handle);
                else if (kind == "vehicle") reg.remove<VehicleComponent>(e.Handle);
                else if (kind == "trail") reg.remove<TrailComponent>(e.Handle);
                else if (kind == "cloth") reg.remove<ClothComponent>(e.Handle);   // (the Mesh Renderer stays, with the last shape)
                else if (kind == "ragdoll") reg.remove<RagdollComponent>(e.Handle);
                else throw std::runtime_error("unknown component kind '" + kind + "'");
            },

            "add_mesh", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                MeshRendererComponent mr;
                const std::string geo = opts ? opts->get_or<std::string>("geometry", "cube") : "cube";
                mr.Geometry = Resources.FindGeometry ? Resources.FindGeometry(geo) : nullptr;
                if (!mr.Geometry) throw std::runtime_error("unknown geometry '" + geo + "'");
                if (opts) {
                    // The look lives in material files now; these went with it
                    for (const char* moved : { "texture", "unlit", "specular" })
                        if (opts->get<sol::object>(moved).valid())
                            throw std::runtime_error(std::string("add_mesh: '") + moved + "' is a material value now: give a material file (material = \"Materials/x.mat\")");
                    // Per-object overrides of the material's values
                    if (const auto v = opts->get<sol::optional<glm::vec3>>("color")) mr.Overrides.Color = *v;
                    if (const auto v = opts->get<sol::optional<glm::vec3>>("emissive")) mr.Overrides.Emissive = *v;
                    if (const auto v = opts->get<sol::optional<float>>("metallic")) mr.Overrides.Metallic = std::clamp(*v, 0.0f, 1.0f);
                    if (const auto v = opts->get<sol::optional<float>>("roughness")) mr.Overrides.Roughness = std::clamp(*v, 0.0f, 1.0f);
                    if (const auto am = opts->get<sol::optional<std::string>>("alpha_mode")) mr.Alpha = AlphaModeFromString(*am);
                    if (const auto op = opts->get<sol::optional<float>>("opacity")) {
                        mr.Opacity = std::clamp(*op, 0.0f, 1.0f);
                        if (mr.Opacity < 1.0f && mr.Alpha == AlphaMode::Opaque) mr.Alpha = AlphaMode::Blend;
                    }
                    mr.AlphaCutoff = opts->get<sol::optional<float>>("alpha_cutoff").value_or(mr.AlphaCutoff);
                    mr.CastShadows = opts->get<sol::optional<bool>>("cast_shadows").value_or(mr.CastShadows);
                    mr.Static = opts->get<sol::optional<bool>>("static").value_or(mr.Static);
                    mr.DoubleSided = opts->get<sol::optional<bool>>("double_sided").value_or(mr.DoubleSided);
                    mr.Wind = std::max(opts->get<sol::optional<float>>("wind").value_or(mr.Wind), 0.0f);
                    if (const auto lods = opts->get<sol::optional<sol::table>>("lods")) mr.Lods = ParseLods(*lods);
                    mr.CullDistance = std::max(opts->get<sol::optional<float>>("cull_distance").value_or(0.0f), 0.0f);
                    mr.ImpostorDistance = std::max(opts->get<sol::optional<float>>("impostor_distance").value_or(0.0f), 0.0f);
                    if (const auto mats = opts->get<sol::optional<sol::table>>("materials")) mr.Materials = ParseMaterialSlots(*mats);
                    else if (const auto mat = opts->get<sol::optional<std::string>>("material"); mat && !mat->empty())
                        mr.Materials.assign(std::max<size_t>(mr.Geometry->SubmeshCount(), 1), MaterialSlotFor(*mat));
                    // fit = metres: a model file is scaled and centred to that size (models come in any units)
                    if (const auto fit = opts->get<sol::optional<float>>("fit")) {
                        if (const auto* model = dynamic_cast<const Model*>(mr.Geometry.get())) {
                            mr.LocalOffset = model->GetGroundedMatrix(*fit);   // feet on the entity's origin
                            mr.UseModelMaterials = model->HasTexturedMaterials();
                        }
                    }
                }
                // A model file with levels of detail inside gets them, unless the script gave its own (after fit: the
                // distances follow the model's placed size)
                if (const auto* model = dynamic_cast<const Model*>(mr.Geometry.get()); model && (!opts || !opts->get<sol::optional<sol::table>>("lods")))
                    AssignModelLods(mr, *model);
                if (opts) if (const sol::object gen = (*opts)["generate_lods"]; gen.valid() && gen != sol::lua_nil && !(gen.is<bool>() && !gen.as<bool>()))
                    GenerateLods(mr, gen);
                // Vegetation with wind weights in its vertices sways unless the script chose a wind amount
                if (const auto* model = dynamic_cast<const Model*>(mr.Geometry.get()); model && model->HasVertexWind() && (!opts || !opts->get<sol::optional<float>>("wind")))
                    mr.Wind = 1.0f;
                e.Owner->Registry().emplace_or_replace<MeshRendererComponent>(e.Handle, mr);
                return MeshRef{ e };
            },
            "add_body", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                RigidBodyComponent rb;
                if (opts) {
                    rb.Type = ParseBodyType(opts->get_or<std::string>("type", "dynamic"));
                    const std::string shape = opts->get_or<std::string>("shape", "box");
                    if (shape == "sphere") rb.Shape = ColliderShape::Sphere;
                    else if (shape == "convex") rb.Shape = ColliderShape::ConvexHull;   // from the entity's mesh
                    else if (shape == "mesh") rb.Shape = ColliderShape::Mesh;           // exact, static/kinematic only
                    else if (shape == "capsule") rb.Shape = ColliderShape::Capsule;     // size = vec3(diameter, height, _)
                    else if (shape == "none") rb.Shape = ColliderShape::None;           // child colliders only
                    else if (shape != "box") throw std::runtime_error("unknown shape '" + shape + "' (box, sphere, capsule, convex, mesh, none)");
                    sol::object size = (*opts)["size"];
                    if (size.is<glm::vec3>())  rb.Size = size.as<glm::vec3>();
                    else if (size.is<float>()) rb.Size = glm::vec3(size.as<float>());
                    rb.Center = opts->get_or<glm::vec3>("center", rb.Center);
                    rb.Mass = opts->get_or<float>("mass", rb.Mass);
                    rb.Friction = opts->get_or<float>("friction", rb.Friction);
                    rb.Restitution = opts->get_or<float>("bounciness", rb.Restitution);
                    rb.IsTrigger = opts->get<sol::optional<bool>>("trigger").value_or(false);
                    rb.LockRotation = opts->get<sol::optional<bool>>("lock_rotation").value_or(false);
                    rb.NavObstacle = opts->get<sol::optional<bool>>("nav_obstacle").value_or(false);
                    rb.DetectKinematic = opts->get<sol::optional<bool>>("detect_kinematic").value_or(false);
                    rb.DetectStatic = opts->get<sol::optional<bool>>("detect_static").value_or(false);
                    rb.Buoyancy = std::max(opts->get<sol::optional<float>>("buoyancy").value_or(rb.Buoyancy), 0.0f);
                    rb.InitialVelocity = opts->get<sol::optional<glm::vec3>>("velocity").value_or(glm::vec3(0.0f));
                }
                e.Owner->Registry().emplace_or_replace<RigidBodyComponent>(e.Handle, rb);
                if (Physics) Physics->Invalidate(e.Handle);   // rebuilt from the new settings on next use
                return BodyRef{ e };
            },
            // An extra shape for the rigid body above this entity (a compound collider)
            "add_collider", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ColliderComponent c;
                if (opts) {
                    const std::string shape = opts->get_or<std::string>("shape", "box");
                    if (shape == "sphere") c.Shape = ColliderShape::Sphere;
                    else if (shape == "capsule") c.Shape = ColliderShape::Capsule;
                    else if (shape == "convex") c.Shape = ColliderShape::ConvexHull;
                    else if (shape == "mesh") c.Shape = ColliderShape::Mesh;
                    else if (shape != "box") throw std::runtime_error("unknown collider shape '" + shape + "' (box, sphere, capsule, convex, mesh)");
                    sol::object size = (*opts)["size"];
                    if (size.is<glm::vec3>())  c.Size = size.as<glm::vec3>();
                    else if (size.is<float>()) c.Size = glm::vec3(size.as<float>());
                    c.Center = opts->get_or<glm::vec3>("center", c.Center);
                }
                e.Owner->Registry().emplace_or_replace<ColliderComponent>(e.Handle, c);
                // Rebuild the body it belongs to (the nearest ancestor with a RigidBody)
                int guard = 0;
                for (entt::entity p = e.Owner->GetParent(e.Handle); p != entt::null && guard++ < 256; p = e.Owner->GetParent(p))
                    if (e.Owner->Registry().all_of<RigidBodyComponent>(p)) { if (Physics) Physics->Invalidate(p); break; }
            },
            "add_light", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                PointLightComponent l;
                if (opts) {
                    l.Color = opts->get_or<glm::vec3>("color", l.Color);
                    l.Intensity = opts->get_or<float>("intensity", l.Intensity);
                    l.CastShadows = opts->get_or<bool>("shadows", l.CastShadows);
                    l.Range = std::max(opts->get<sol::optional<float>>("range").value_or(0.0f), 0.0f);
                    l.Radius = std::clamp(opts->get<sol::optional<float>>("radius").value_or(0.0f), 0.0f, 5.0f);
                    l.ContactShadows = opts->get<sol::optional<bool>>("contact_shadows").value_or(true);
                    l.BakedShadows = opts->get<sol::optional<bool>>("baked_shadows").value_or(false);
                    if (auto shape = opts->get<sol::optional<std::string>>("shape")) {
                        if (*shape != "sphere" && *shape != "tube" && *shape != "rect") throw std::runtime_error("add_light: shape is \"sphere\", \"tube\" or \"rect\"");
                        l.Shape = *shape == "tube" ? LightShape::Tube : *shape == "rect" ? LightShape::Rect : LightShape::Sphere;
                    }
                    l.Size.x = std::clamp(opts->get<sol::optional<float>>("width").value_or(l.Size.x), 0.0f, 100.0f);
                    l.Size.y = std::clamp(opts->get<sol::optional<float>>("height").value_or(l.Size.y), 0.0f, 100.0f);
                    l.SpotAngle = std::clamp(opts->get<sol::optional<float>>("spot_angle").value_or(0.0f), 0.0f, 179.0f);
                    l.SpotBlend = std::clamp(opts->get<sol::optional<float>>("spot_blend").value_or(l.SpotBlend), 0.0f, 1.0f);
                    if (auto cookie = opts->get<sol::optional<std::string>>("cookie"); cookie && !cookie->empty()) {
                        l.Cookie = Resources.FindTexture ? Resources.FindTexture("texture:" + *cookie) : nullptr;
                        if (!l.Cookie || !l.Cookie->GetID()) throw std::runtime_error("add_light: no image '" + *cookie + "'");
                    }
                    if (auto prof = opts->get<sol::optional<std::string>>("profile"); prof && !prof->empty()) {
                        l.Profile = Resources.FindTexture ? Resources.FindTexture("texture:" + *prof) : nullptr;
                        if (!l.Profile || !l.Profile->GetID()) throw std::runtime_error("add_light: no profile '" + *prof + "'");
                    }
                    l.CookieColumns = std::clamp(opts->get<sol::optional<int>>("cookie_columns").value_or(1), 1, 64);
                    l.CookieRows = std::clamp(opts->get<sol::optional<int>>("cookie_rows").value_or(1), 1, 64);
                    l.CookieFps = std::clamp(opts->get<sol::optional<float>>("cookie_fps").value_or(0.0f), 0.0f, 240.0f);
                    l.CookieFrame = std::max(opts->get<sol::optional<int>>("cookie_frame").value_or(0), 0);
                }
                e.Owner->Registry().emplace_or_replace<PointLightComponent>(e.Handle, l);
                return LightRef{ e };
            },
            "add_script", [this](const ScriptEntity& e, const std::string& path) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                e.Owner->Registry().emplace_or_replace<ScriptComponent>(e.Handle, ScriptComponent{ path });
                // The old instance may be the one running right now: swap it out once nothing iterates
                PendingRestart.push_back(e.Handle);
            },

            "clone", [this](const ScriptEntity& e) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                return Wrap(e.Owner->DuplicateEntity(Entity(e.Handle, e.Owner)).GetHandle());
            },
            "destroy", [this](const ScriptEntity& e) { if (e.Valid()) PendingDestroy.push_back(e.Handle); },
            sol::meta_function::equal_to, [](const ScriptEntity& a, const ScriptEntity& b) { return a.Handle == b.Handle; },
            sol::meta_function::to_string, [](const ScriptEntity& e) {
                return e.Valid() ? "Entity(" + e.Get<TagComponent>().Tag + ")" : std::string("Entity(destroyed)");
            });

        // ---- scene
        sol::table scene = lua.create_named_table("scene");
        scene.set_function("find", [this](const std::string& name) -> sol::optional<ScriptEntity> {
            auto& reg = ActiveScene->Registry();
            for (auto h : reg.view<TagComponent>())
                if (reg.get<TagComponent>(h).Tag == name) return Wrap(h);
            return sol::nullopt;
        });
        scene.set_function("find_all", [this](const std::string& name) {
            auto& reg = ActiveScene->Registry();
            sol::table out = Lua->create_table();
            int n = 1;
            for (auto h : reg.view<TagComponent>())
                if (reg.get<TagComponent>(h).Tag == name) out[n++] = Wrap(h);
            return out;
        });
        scene.set_function("spawn", [this](sol::optional<std::string> name, sol::optional<glm::vec3> pos) {
            Entity e = ActiveScene->CreateEntity(name.value_or("Entity"));
            if (pos) e.Get<TransformComponent>().Position = *pos;
            return Wrap(e.GetHandle());
        });
        // A one-shot effect: an entity with a preset emitter that bursts `count` particles and removes itself
        // when they are gone. scene.spawn_particles(pos, "Sparks") or (pos, { preset = "Sparks", count = 30 })
        scene.set_function("spawn_particles", [this](const glm::vec3& pos, sol::object opts) {
            std::string preset = "Sparks";
            int count = -1;
            if (opts.is<std::string>()) preset = opts.as<std::string>();
            else if (opts.is<sol::table>()) {
                sol::table t = opts.as<sol::table>();
                preset = t.get<sol::optional<std::string>>("preset").value_or(preset);
                count = t.get<sol::optional<int>>("count").value_or(count);
            }
            Entity e = ActiveScene->CreateEntity(preset + " burst");
            e.Get<TransformComponent>().Position = pos;
            auto& pe = e.Add<ParticleEmitterComponent>();
            if (!ApplyParticlePreset(pe, preset)) throw std::runtime_error("unknown particle preset \"" + preset + "\"");
            pe.Emitting = false;
            pe.Burst = count >= 0 ? count : (pe.Burst > 0 ? pe.Burst : 30);
            pe.DestroyWhenDone = true;
            e.Add<TransientComponent>();        // an effect: never saved
            return Wrap(e.GetHandle());
        });
        // A prefab instance ("coin" or "Prefabs/coin.json"). nil (and a warning) if the prefab is missing.
        scene.set_function("spawn_prefab", [this](const std::string& name, sol::optional<glm::vec3> pos) -> sol::optional<ScriptEntity> {
            if (!Prefabs) return sol::nullopt;
            Entity e = Prefabs->Instantiate(*ActiveScene, PrefabLibrary::Resolve(name));
            if (!e) return sol::nullopt;
            if (pos) e.Get<TransformComponent>().Position = *pos;
            return Wrap(e.GetHandle());
        });
        // Prefab links and files (Scene/Prefab.h): editor tools and tests. prefab.info(e) = { path, node, nested =
        // { prefab, ref, inner } } or nil; save writes e and its children as a prefab (nesting instances of other
        // prefabs) and links them; apply writes e's instance back and updates the others (returns how many)
        sol::table prefabT = lua.create_named_table("prefab");
        auto live = [](const ScriptEntity& se) {
            if (!se.Valid()) throw std::runtime_error("entity no longer exists");
            return Entity(se.Handle, se.Owner);
        };
        prefabT.set_function("info", [this, live](const ScriptEntity& se) -> sol::object {
            Entity e = live(se);
            if (!Prefabs || !e.Has<PrefabComponent>()) return sol::make_object(*Lua, sol::lua_nil);
            nlohmann::json j = { { "path", e.Get<PrefabComponent>().Path }, { "node", std::to_string(e.Get<PrefabComponent>().Node) },
                                 { "modified", Prefabs->IsModified(e) }, { "overrides", Prefabs->ListOverrides(e) } };
            const nlohmann::json n = Prefabs->NestedInfo(e);
            if (n.is_object()) j["nested"] = { { "prefab", n.value("prefab", std::string()) },
                                               { "ref", std::to_string(n.value("ref", uint64_t(0))) },
                                               { "inner", std::to_string(n.value("inner", uint64_t(0))) } };
            return FromJson(j);
        });
        prefabT.set_function("save", [this, live](const ScriptEntity& se, const std::string& name) {
            return Prefabs && Prefabs->Save(live(se), PrefabLibrary::Resolve(name));
        });
        prefabT.set_function("apply", [this, live](const ScriptEntity& se) {
            return Prefabs ? Prefabs->Apply(*ActiveScene, live(se)) : -1;
        });
        prefabT.set_function("revert", [this, live](const ScriptEntity& se) { return Prefabs && Prefabs->Revert(live(se)); });
        prefabT.set_function("nests", [this](const std::string& a, const std::string& b) {
            return Prefabs && Prefabs->DependsOn(PrefabLibrary::Resolve(a), PrefabLibrary::Resolve(b));
        });
        scene.set_function("time", [this]() { return Time; });
        // A ripple ring spreading from pos over water whose shader graph has a Ripple Rings node (strength 1 = normal)
        scene.set_function("ripple", [this](const glm::vec3& pos, sol::optional<float> strength) {
            ActiveScene->AddRipple(pos, std::max(strength.value_or(1.0f), 0.0f));
        });
        scene.set_function("real_time", [this]() { return RealTime; });
        scene.set_function("real_dt", [this]() { return RealDt; });
        scene.set_function("time_scale", [this](sol::optional<float> v) {
            if (v) TimeScale = std::clamp(*v, 0.0f, 10.0f);
            return TimeScale;
        });
        // A freeze-frame: the game runs at `scale` for `seconds` of real time (the longer and slower of overlapping ones)
        scene.set_function("hitstop", [this](float seconds, sol::optional<float> scale) {
            const float s = std::clamp(scale.value_or(0.05f), 0.0f, 1.0f);
            if (seconds <= 0.0f) return;
            if (HitStopLeft <= 0.0f) HitStopScale = s;
            else HitStopScale = std::min(HitStopScale, s);
            HitStopLeft = std::max(HitStopLeft, seconds);
        });
        scene.set_function("restart", [this]() { RestartRequested = true; });   // the app does Stop + Play next frame
        scene.set_function("quit", [this]() { QuitRequested = true; });         // the app closes (editor: stops Play)
        // "windows" or "web" (the web build lacks a few desktop features: compute, Scene Color, particle motion vectors)
#ifdef __EMSCRIPTEN__
        scene.set_function("platform", []() { return std::string("web"); });
#else
        scene.set_function("platform", []() { return std::string("windows"); });
#endif
        // the last finished frame: { draw_calls, triangles, instances, culled }
        // Capture every reflection probe again next frame (after changing the time of day, opening a door...)
        scene.set_function("bake_probes", [this]() {
            if (!ActiveScene) return;
            for (auto [e, p] : ActiveScene->Registry().view<ReflectionProbeComponent>().each()) p.BakeRequest++;
        });
        // ---- Baked lighting (Renderer/Lightmap): lightmaps.bake{ file, texels_per_metre, samples, bounces, page_size }
        // starts a bake (the renderer runs it on a worker; file default Lightmaps/<level>.lightmap), baking() / progress()
        // / cancel(), info(), enabled([on]), load(file | ""), has(e), at(e, u, v) = the light at u, v (0..1) of the
        // entity's unwrap (nil without a lightmap)
        {
            sol::table lm = Lua->create_named_table("lightmaps");
            lm.set_function("bake", [this](sol::optional<sol::table> opts) {
                if (!ActiveScene) return;
                Scene& s = *ActiveScene;
                std::string file;
                if (opts) {
                    static const std::set<std::string> known = { "file", "texels_per_metre", "samples", "bounces", "page_size", "shadowmask", "directional" };
                    for (auto& [k, v] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("lightmaps.bake: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    file = opts->get<sol::optional<std::string>>("file").value_or("");
                    s.Lightmap.TexelsPerMetre = std::clamp(opts->get<sol::optional<float>>("texels_per_metre").value_or(s.Lightmap.TexelsPerMetre), 0.25f, 128.0f);
                    s.Lightmap.Samples = std::clamp(opts->get<sol::optional<int>>("samples").value_or(s.Lightmap.Samples), 1, 8192);
                    s.Lightmap.Bounces = std::clamp(opts->get<sol::optional<int>>("bounces").value_or(s.Lightmap.Bounces), 0, 8);
                    s.Lightmap.PageSize = std::clamp(opts->get<sol::optional<int>>("page_size").value_or(s.Lightmap.PageSize), 128, 4096);
                    s.Lightmap.Shadowmask = opts->get<sol::optional<bool>>("shadowmask").value_or(s.Lightmap.Shadowmask);
                    s.Lightmap.Directional = opts->get<sol::optional<bool>>("directional").value_or(s.Lightmap.Directional);
                }
                if (file.empty()) {
                    std::string level = Host ? Host->CurrentLevel() : std::string();
                    level = std::filesystem::path(level).stem().string();
                    file = "Lightmaps/" + (level.empty() ? std::string("scene") : level) + ".lightmap";
                }
                s.LightmapBake.Out = file;
                s.LightmapBake.Request++;
                s.LightmapBake.Running = true;          // (until the renderer has looked: baking() is true at once)
                s.LightmapBake.Progress = 0.0f;
            });
            lm.set_function("baking", [this]() { return ActiveScene && ActiveScene->LightmapBake.Running; });
            lm.set_function("progress", [this]() { return ActiveScene ? ActiveScene->LightmapBake.Progress : 0.0f; });
            lm.set_function("cancel", [this]() { if (ActiveScene) ActiveScene->LightmapBake.Cancel++; });
            lm.set_function("enabled", [this](sol::optional<bool> on) {
                if (!ActiveScene) return false;
                if (on) ActiveScene->Lightmap.Enabled = *on;
                return ActiveScene->Lightmap.Enabled;
            });
            // Use the bake's light directions on normal maps (and bake them next time); returns the setting
            lm.set_function("directional", [this](sol::optional<bool> on) {
                if (!ActiveScene) return false;
                if (on) ActiveScene->Lightmap.Directional = *on;
                return ActiveScene->Lightmap.Directional;
            });
            lm.set_function("load", [this](const std::string& file) { if (ActiveScene) ActiveScene->Lightmap.File = file; });
            lm.set_function("info", [this](sol::this_state ts) {
                sol::state_view L(ts);
                sol::table t = L.create_table();
                if (!ActiveScene) return t;
                const Scene& s = *ActiveScene;
                t["file"] = s.Lightmap.File;
                t["enabled"] = s.Lightmap.Enabled;
                t["texels_per_metre"] = s.Lightmap.TexelsPerMetre;
                t["samples"] = s.Lightmap.Samples;
                t["bounces"] = s.Lightmap.Bounces;
                t["page_size"] = s.Lightmap.PageSize;
                t["shadowmask"] = s.Lightmap.Shadowmask;
                t["directional"] = s.Lightmap.Directional;
                t["loaded"] = (bool)s.Lightmaps;
                t["error"] = s.LightmapError;
                t["bake_error"] = s.LightmapBake.Error;
                t["bakes"] = s.LightmapBake.Finished;
                t["status"] = s.LightmapBake.Status;
                if (s.Lightmaps) {
                    t["pages"] = s.Lightmaps->PageCount;
                    t["objects"] = (int)s.Lightmaps->Entries.size();
                    t["geometries"] = (int)s.Lightmaps->Unwraps.size();
                    t["seconds"] = s.Lightmaps->Seconds;
                    t["baked_texels_per_metre"] = s.Lightmaps->TexelsPerMetre;
                    t["sun_mask"] = s.Lightmaps->SunMask;
                    t["mask_lights"] = (int)s.Lightmaps->MaskLamps.size();
                    t["directions"] = s.Lightmaps->DirLayer() > 0;
                }
                return t;
            });
            // the mean light over the entity's square (nil without one)
            lm.set_function("mean", [this](const ScriptEntity& e) -> sol::optional<glm::vec3> {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Lightmaps) return sol::nullopt;
                const auto* id = ActiveScene->Registry().try_get<IDComponent>(e.Handle);
                if (!id) return sol::nullopt;
                const LightmapSet& set = *ActiveScene->Lightmaps;
                const auto it = set.Entries.find(id->ID);
                if (it == set.Entries.end()) return sol::nullopt;
                const glm::vec4 r = it->second.Rect * (float)set.PageSize;
                glm::vec3 sum(0.0f); int n = 0;
                for (int y = (int)r.w; y < (int)(r.w + r.y); y++)
                    for (int x = (int)r.z; x < (int)(r.z + r.x); x++) { sum += set.Texel(it->second.Page, x, y); n++; }
                return n ? sum / (float)n : glm::vec3(0.0f);
            });
            // The shadowmask over the entity's square: the mean sun visibility and each mask lamp's (nil without a lightmap)
            lm.set_function("mask_mean", [this](const ScriptEntity& e) -> sol::optional<sol::table> {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Lightmaps) return sol::nullopt;
                const auto* id = ActiveScene->Registry().try_get<IDComponent>(e.Handle);
                if (!id) return sol::nullopt;
                const LightmapSet& set = *ActiveScene->Lightmaps;
                const auto it = set.Entries.find(id->ID);
                if (it == set.Entries.end()) return sol::nullopt;
                const glm::vec4 r = it->second.Rect * (float)set.PageSize;
                glm::vec4 sum(0.0f); int n = 0;
                for (int y = (int)r.w; y < (int)(r.w + r.y); y++)
                    for (int x = (int)r.z; x < (int)(r.z + r.x); x++) { sum += set.Mask(it->second.Page, x, y); n++; }
                if (n) sum /= (float)n;
                return Lua->create_table_with("sun", sum.x, "lamp1", sum.y, "lamp2", sum.z, "lamp3", sum.w);
            });
            // A lamp's shadowmask channel in the loaded bake: 1..3, 0 = none
            lm.set_function("mask_channel", [this](const ScriptEntity& e) {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Lightmaps) return 0;
                const auto* id = ActiveScene->Registry().try_get<IDComponent>(e.Handle);
                return id ? ActiveScene->Lightmaps->MaskChannel(id->ID) : 0;
            });
            lm.set_function("has", [this](const ScriptEntity& e) {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Registry().all_of<MeshRendererComponent>(e.Handle)) return false;
                return ActiveScene->LightmapFor(e.Handle, ActiveScene->Registry().get<MeshRendererComponent>(e.Handle)).Geometry != nullptr;
            });
            lm.set_function("at", [this](const ScriptEntity& e, float u, float v) -> sol::optional<glm::vec3> {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Lightmaps) return sol::nullopt;
                const auto* id = ActiveScene->Registry().try_get<IDComponent>(e.Handle);
                if (!id) return sol::nullopt;
                const LightmapSet& set = *ActiveScene->Lightmaps;
                const auto it = set.Entries.find(id->ID);
                if (it == set.Entries.end()) return sol::nullopt;
                const glm::vec2 p = (glm::clamp(glm::vec2(u, v), 0.0f, 1.0f) * glm::vec2(it->second.Rect) + glm::vec2(it->second.Rect.z, it->second.Rect.w)) * (float)set.PageSize;
                return set.Texel(it->second.Page, (int)p.x, (int)p.y);
            });
        }
        // Impostor atlases kept and baked so far (Renderer/Impostor)
        scene.set_function("impostors", [this]() {
            return Lua->create_table_with("atlases", (int)Impostors::Count(), "baked", Impostors::Baked(), "cached", Impostors::CacheLoads());
        });
        // Forget generated levels of detail and impostor atlases: asked for again, they come from Library's caches (tests)
        scene.set_function("clear_generated", [this]() {
            if (Resources.ClearGenerated) Resources.ClearGenerated();
        });
        // How a texture is stored: "bc5" (a normal map), "bc7", "rgba8" (or still being compressed: "compressing"), nil = no such
        // texture. name as scene files give it ("texture:x.png", "normal:x.png", "checker").
        scene.set_function("texture_format", [this](const std::string& name) -> sol::optional<std::string> {
            auto t = Resources.FindTexture ? Resources.FindTexture(name) : nullptr;
            if (!t || t->GetID() == 0) return sol::nullopt;
            if (t->IsCompressing()) return std::string("compressing");
            return std::string(t->IsBC5() ? "bc5" : t->IsCompressed() ? "bc7" : "rgba8");
        });
        // The texture cache (Library/TextureCache): { entries, bytes, limit (bytes, 0 = none), pruned (removed this run) };
        // a number sets the limit in MB first (tests; it lasts the run)
        scene.set_function("texture_cache", [this](sol::optional<double> limitMb) {
            if (limitMb) TextureCompress::SetCacheLimit((uint64_t)(std::max(*limitMb, 0.0) * 1048576.0));
            const TextureCompress::CacheStats s = TextureCompress::GetCacheStats();
            return Lua->create_table_with("entries", (int)s.Entries, "bytes", (double)s.Bytes, "limit", (double)s.Limit, "pruned", (int)s.Pruned);
        });
        scene.set_function("render_stats", [this]() {
            const auto& c = RenderStats::LastFrame;
            sol::table t = Lua->create_table_with("draw_calls", c.DrawCalls, "triangles", c.Triangles,
                "instances", c.Instances, "culled", c.Culled, "shadow_skipped", c.ShadowSkipped, "particles", c.Particles,
                "static_batches", c.StaticBatches, "static_merged", c.StaticMerged, "decals", c.Decals, "decals_on_glass", c.DecalsOnGlass, "particle_motion", c.ParticleMotion, "scene_color_copies", c.SceneColorCopies, "atlas_lights_hidden", c.AtlasLightsHidden, "atlas_lights_still", c.AtlasLightsStill, "atlas_lights_drawn", c.AtlasLightsDrawn, "terrain_lod_morphing", c.TerrainLodMorphing, "foliage", c.Foliage,
                "lod_reduced", c.LodReduced, "lod_culled", c.LodCulled, "terrain_lod_reduced", c.TerrainLodReduced, "terrain_graph_layers", c.TerrainGraphLayers,
                "lights", c.Lights, "lights_visible", c.LightsVisible, "lights_per_cluster", c.LightsPerCluster,
                "shadowed_lights", c.ShadowedLights, "atlas_lights", c.AtlasLights, "atlas_smallest", c.AtlasSmallest,
                "atlas_largest", c.AtlasLargest, "atlas_used", c.AtlasUsed / 1000.0,
                "sun_cascades", c.SunCascades, "sun_cascades_drawn", c.SunCascadesDrawn,
                "probes", c.Probes, "probe_bakes", c.ProbeBakes, "probe_cache_loads", c.ProbeCacheLoads,
                "light_volumes", c.LightVolumes, "light_volume_points", c.LightVolumePoints, "sky_bakes", c.SkyBakes, "gpu_particles", c.GpuParticles, "trails", c.Trails, "parallax_parts", c.ParallaxParts, "impostors", c.Impostors, "sorted_emitters", c.SortedEmitters, "lit_particles", c.LitParticles, "lightmapped_parts", c.LightmappedParts, "clouds", c.Clouds, "cloud_shadows", c.CloudShadows, "caustic_volumes", c.CausticVolumes,
                "occlusion_tested", c.OcclusionTested, "occlusion_culled", c.OcclusionCulled,
                "occlusion_phase0", c.OcclusionPhase0, "occlusion_phase1", c.OcclusionPhase1,
                "shadow_casters_tested", c.ShadowCastersTested, "shadow_casters_culled", c.ShadowCastersCulled,
                "screen_reflections", c.ScreenReflections != 0, "depth_of_field", c.DepthOfField != 0, "motion_blur", c.MotionBlur != 0, "oit_layers", c.OITLayers, "particle_shadows", c.ParticleShadows, "probe_faces", c.ProbeFaces,
                "gpu_scene_parts", c.GpuSceneParts, "gpu_scene_drawn", c.GpuSceneDrawn, "gpu_scene_casters", c.GpuSceneCasters);
            t["render_scale"] = RenderStats::RenderScale;          // the latest Rendered frame (kept)
            t["render_width"] = RenderStats::RenderWidth;
            t["render_height"] = RenderStats::RenderHeight;
            t["output_width"] = RenderStats::OutputWidth;
            t["output_height"] = RenderStats::OutputHeight;
            t["gpu_frame_ms"] = RenderStats::GpuFrameMs;
            return t;
        });
        // Render scale over the app's (Scene::ResolutionOverride; cleared when the scripts stop): render_scale(s)
        // fixes it (0.5 .. 1; nil = back to the app's), returns the scale the last frame used
        scene.set_function("render_scale", [this](sol::variadic_args va) {     // (variadic: an explicit nil must count)
            if (va.size() > 0) {
                const sol::object s = va[0];
                if (s.get_type() == sol::type::lua_nil) ActiveScene->ResolutionOverride.Scale = -1.0f;
                else if (s.get_type() == sol::type::number) ActiveScene->ResolutionOverride.Scale = std::clamp((float)s.as<double>(), 0.5f, 1.0f);
                else throw std::runtime_error("scene.render_scale: takes a number from 0.5 to 1, or nil");
            }
            return RenderStats::RenderScale;
        });
        // dynamic_resolution{ enabled, target_fps | target_ms, min_scale, max_scale }: the scale follows the GPU time;
        // returns the override as it stands (unset values: nil) and the scale, GPU time and sizes of the last frame
        scene.set_function("dynamic_resolution", [this](sol::optional<sol::table> t) {
            auto& o = ActiveScene->ResolutionOverride;
            if (t) {
                for (const auto& [k, v] : *t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    auto num = [&]() {
                        if (v.get_type() != sol::type::number) throw std::runtime_error("scene.dynamic_resolution: " + key + " takes a number");
                        return (float)v.as<double>();
                    };
                    if (key == "enabled") {
                        if (v.get_type() != sol::type::boolean) throw std::runtime_error("scene.dynamic_resolution: enabled takes true or false");
                        o.Dynamic = v.as<bool>() ? 1 : 0;
                    }
                    else if (key == "target_fps") o.TargetMs = 1000.0f / std::clamp(num(), 10.0f, 500.0f);
                    else if (key == "target_ms") o.TargetMs = std::clamp(num(), 0.1f, 100.0f);
                    else if (key == "min_scale") o.MinScale = std::clamp(num(), 0.5f, 1.0f);
                    else if (key == "max_scale") o.MaxScale = std::clamp(num(), 0.5f, 1.0f);
                    else throw std::runtime_error("scene.dynamic_resolution: unknown key '" + key + "'");
                }
            }
            sol::table r = Lua->create_table();
            if (o.Dynamic >= 0) r["enabled"] = o.Dynamic == 1;
            if (o.TargetMs > 0.0f) r["target_ms"] = o.TargetMs;
            if (o.MinScale > 0.0f) r["min_scale"] = o.MinScale;
            if (o.MaxScale > 0.0f) r["max_scale"] = o.MaxScale;
            r["scale"] = RenderStats::RenderScale;
            r["gpu_ms"] = RenderStats::GpuFrameMs;
            r["width"] = RenderStats::RenderWidth;
            r["height"] = RenderStats::RenderHeight;
            return r;
        });
        // Screen-space reflections (Scene::Reflections): sets what the table gives (enabled, intensity, max_distance,
        // max_roughness, thickness), returns the settings
        scene.set_function("reflections", [this](sol::optional<sol::table> t, sol::this_state s) {
            auto& r = ActiveScene->Reflections;
            if (t) {
                for (const auto& [k, v] : *t) {
                    const std::string key = k.as<std::string>();
                    if (key == "enabled") r.Enabled = v.as<bool>();
                    else if (key == "intensity") r.Intensity = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "max_distance") r.MaxDistance = std::clamp(v.as<float>(), 0.5f, 500.0f);
                    else if (key == "max_roughness") r.MaxRoughness = std::clamp(v.as<float>(), 0.05f, 1.0f);
                    else if (key == "thickness") r.Thickness = std::clamp(v.as<float>(), 0.01f, 10.0f);
                    else throw std::runtime_error("scene.reflections: unknown key '" + key + "' (enabled, intensity, max_distance, max_roughness, thickness)");
                }
            }
            sol::state_view L(s);
            return L.create_table_with("enabled", r.Enabled, "intensity", r.Intensity, "max_distance", r.MaxDistance,
                                       "max_roughness", r.MaxRoughness, "thickness", r.Thickness);
        });
        // Crash and hang reports (Core/CrashHandler): write one now, list them, the watchdog's limit
        {
            // DLC and mods (Core/Mounts): mounted folders that override and add asset files
            sol::table mods = lua.create_named_table("mods");
            auto mountTable = [this](const Mounts::Mount& m) {
                sol::table o = Lua->create_table();
                o["name"] = m.Name; o["title"] = m.Title; o["version"] = m.Version; o["folder"] = m.Folder;
                o["kind"] = m.Kind; o["priority"] = m.Priority; o["dlc"] = m.DlcApp;
                return o;
            };
            // list() -> { { name, title, version, folder, kind ("dlc" / "mod"), priority, dlc } }, highest priority first
            mods.set_function("list", [this, mountTable]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Mounts::Mount& m : Mounts::List()) out[i++] = mountTable(m);
                return out;
            });
            // mount(folder [, { name, priority, kind }]) -> name or nil, error: a folder (relative = to the project) laid
            // out like Assets/, with or without a mod.json. Files not loaded yet come from it; the database and string
            // tables are merged again; libraries in its Scripts/Lib load at the next Start.
            mods.set_function("mount", [this](const std::string& folder, sol::optional<sol::table> opts) -> std::tuple<sol::object, sol::object> {
                namespace fs = std::filesystem;
                fs::path p = fs::u8path(folder);
                if (p.is_relative()) p = fs::u8path(AssetDir) / ".." / p;
                std::error_code ec;
                if (!fs::is_directory(p, ec)) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, folder + " is not a folder") };
                Mounts::Mount m;
                const auto u = fs::weakly_canonical(p, ec).generic_u8string();
                const std::string dir(u.begin(), u.end());
                std::string err;
                if (!Mounts::ReadInfo(dir, m, &err)) {
                    if (!err.empty()) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "mod.json: " + err) };
                    m.Folder = dir;
                    m.Name = m.Title = fs::u8path(dir).filename().string();
                }
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.as<std::string>();
                        if (key == "name") m.Name = v.as<std::string>();
                        else if (key == "priority") m.Priority = v.as<int>();
                        else if (key == "kind") m.Kind = v.as<std::string>();
                        else throw std::runtime_error("mods.mount: unknown option '" + key + "'");
                    }
                }
                if (!Mounts::Add(m)) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "'" + m.Name + "' is mounted already") };
                ENGINE_INFO("Mounted {} '{}' from {}", m.Kind, m.Title, m.Folder);
                Localization::Get().Refresh();
                RefreshDatabase();
                return { sol::make_object(*Lua, m.Name), sol::make_object(*Lua, sol::lua_nil) };
            });
            mods.set_function("unmount", [this](const std::string& name) {      // true if it was mounted
                const bool ok = Mounts::Remove(name);
                if (ok) { Localization::Get().Refresh(); RefreshDatabase(); }
                return ok;
            });
            // source(path) -> the name of the mount the asset comes from, nil = the project
            mods.set_function("source", [this](const std::string& path) -> sol::optional<std::string> {
                const std::string s = Mounts::Source(path);
                if (s.empty()) return sol::nullopt;
                return s;
            });
            mods.set_function("file", [this](const std::string& path) { return Mounts::File(AssetDir, path); });   // the file read for it
            mods.set_function("copies", [this](const std::string& path) {   // every mount's copy, lowest first
                sol::table out = Lua->create_table();
                int i = 1;
                for (const std::string& c : Mounts::Copies(path)) out[i++] = c;
                return out;
            });
            mods.set_function("revision", []() { return (double)Mounts::Revision(); });

            sol::table crash = lua.create_named_table("crash");
            crash.set_function("report", [](sol::optional<std::string> reason) -> sol::optional<std::string> {   // the .txt path, nil if none
                std::string p = CrashHandler::WriteReport(reason.value_or("Script report"));
                if (p.empty()) return sol::nullopt;
                return p;
            });
            crash.set_function("reports", [this]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const CrashHandler::ReportInfo& r : CrashHandler::Reports()) {
                    std::ifstream f(std::filesystem::u8path(r.Text));
                    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                    if (text.size() > 262144) text.resize(262144);
                    out[i++] = Lua->create_table_with("path", r.Text, "dump", r.Dump, "kind", r.Kind, "reason", r.Reason,
                                                      "time", r.Time, "text", text);
                }
                return out;
            });
            crash.set_function("folder", []() { return CrashHandler::ReportDir(); });
            crash.set_function("previous", []() -> sol::optional<std::string> {
                std::string p = CrashHandler::PreviousCrash();
                if (p.empty()) return sol::nullopt;
                return p;
            });
            crash.set_function("count", []() { return CrashHandler::ReportsThisRun(); });
            crash.set_function("hang_seconds", [this](sol::optional<float> s) {
                if (s) {
                    if (HangBefore < 0.0f) HangBefore = CrashHandler::HangSeconds();
                    CrashHandler::SetHangSeconds(std::max(*s, 0.0f));
                }
                return CrashHandler::HangSeconds();
            });
        }
        // Online services (Runtime/Online: Steam or the local backend): achievements and stats, cloud files, the overlay,
        // the player, rich presence, DLC. Events achievement_unlocked { id, name }, achievement_progress, overlay_changed.
        {
            sol::table ach = lua.create_named_table("achievements");
            auto entry = [this](const Online::Achievement& a) {
                sol::table t = Lua->create_table_with("id", a.Def.Id, "name", a.Def.Name, "description", a.Def.Description,
                                                      "hidden", a.Def.Hidden, "unlocked", a.Unlocked, "time", a.Time);
                if (!a.Def.Icon.empty()) t["icon"] = a.Def.Icon;
                if (!a.Def.Stat.empty()) { t["stat"] = a.Def.Stat; t["target"] = a.Def.Target; }
                if (a.Progress >= 0.0) t["progress"] = a.Progress;
                return t;
            };
            ach.set_function("unlock", [](const std::string& id) { return Online::Unlock(id); });
            ach.set_function("unlocked", [](const std::string& id) { return Online::IsUnlocked(id); });
            ach.set_function("clear", [](const std::string& id) { return Online::Clear(id); });
            ach.set_function("progress", [](const std::string& id, int current, int max) {
                return Online::IndicateProgress(id, (uint32_t)std::max(current, 0), (uint32_t)std::max(max, 0));
            });
            ach.set_function("list", [this, entry]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Online::Achievement& a : Online::Achievements()) out[i++] = entry(a);
                return out;
            });
            ach.set_function("get", [this, entry](const std::string& id) -> sol::object {
                for (const Online::Achievement& a : Online::Achievements()) if (a.Def.Id == id) return sol::make_object(*Lua, entry(a));
                return sol::make_object(*Lua, sol::lua_nil);
            });
            ach.set_function("stat", [](const std::string& id) -> sol::optional<double> {
                double v = 0.0;
                if (!Online::GetStat(id, v)) return sol::nullopt;
                return v;
            });
            ach.set_function("set_stat", [](const std::string& id, double v) { return Online::SetStat(id, v); });
            ach.set_function("add_stat", [](const std::string& id, double d) -> sol::optional<double> {   // the new value, nil if unknown
                double v = 0.0;
                if (!Online::GetStat(id, v) && !Online::StatDefs().empty()) return sol::nullopt;
                if (!Online::SetStat(id, v + d) || !Online::GetStat(id, v)) return sol::nullopt;
                return v;
            });
            ach.set_function("stats", [this]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Online::StatDef& s : Online::StatDefs()) {
                    double v = s.Default;
                    Online::GetStat(s.Id, v);
                    out[i++] = Lua->create_table_with("id", s.Id, "type", s.Float ? "float" : "int", "default", s.Default,
                                                      "min", s.Min, "max", s.Max, "value", v);
                }
                return out;
            });
            ach.set_function("store", []() { return Online::StoreStats(); });
            ach.set_function("reset", [](sol::optional<bool> all) { return Online::ResetAll(all.value_or(true)); });
            ach.set_function("toasts", [this]() {       // what the app draws now (local backend)
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Online::Toast& t : Online::Toasts())
                    out[i++] = Lua->create_table_with("title", t.Title, "text", t.Text, "detail", t.Detail, "icon", t.Icon, "age", t.Age);
                return out;
            });

            sol::table cloud = lua.create_named_table("cloud");
            cloud.set_function("available", []() { return Online::CloudAvailable(); });
            cloud.set_function("write", [](const std::string& name, const std::string& text) { return Online::CloudWrite(name, text); });
            cloud.set_function("read", [](const std::string& name) -> sol::optional<std::string> {
                std::string s;
                if (!Online::CloudRead(name, s)) return sol::nullopt;
                return s;
            });
            cloud.set_function("delete", [](const std::string& name) { return Online::CloudDelete(name); });
            cloud.set_function("exists", [](const std::string& name) { return Online::CloudExists(name); });
            cloud.set_function("files", [this]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Online::CloudFile& f : Online::CloudFiles())
                    out[i++] = Lua->create_table_with("name", f.Name, "size", f.Size, "time", f.Time);
                return out;
            });
            cloud.set_function("sync_saves", [this]() -> sol::object {
                if (!Host) return sol::make_object(*Lua, sol::lua_nil);
                return FromJson(Host->SyncCloudSaves());
            });
            cloud.set_function("saves", [](sol::optional<bool> on) { if (on) Online::SetCloudSaves(*on); return Online::CloudSaves(); });

            sol::table plat = lua.create_named_table("platform");
            plat.set_function("backend", []() { return std::string(Online::Backend()); });
            plat.set_function("steam_error", []() { return Online::SteamError(); });
            plat.set_function("app_id", []() { return (int64_t)Online::AppId(); });
            plat.set_function("user", [this]() {
                const uint64_t id = Online::UserId();
                return Lua->create_table_with("name", Online::UserName(), "id", (int64_t)id, "id_text", std::to_string(id));
            });
            plat.set_function("overlay", [](sol::optional<std::string> dialog) { return Online::OpenOverlay(dialog.value_or("friends")); });
            plat.set_function("overlay_enabled", []() { return Online::OverlayEnabled(); });
            plat.set_function("overlay_active", []() { return Online::OverlayActive(); });
            plat.set_function("open_url", [](const std::string& url) { return Online::OpenUrl(url); });
            plat.set_function("open_store", [](sol::optional<int64_t> app) { return Online::OpenStore((uint32_t)app.value_or(0)); });
            plat.set_function("set_presence", [](const std::string& key, sol::optional<std::string> value) {
                return Online::SetRichPresence(key, value.value_or(""));
            });
            plat.set_function("clear_presence", []() { Online::ClearRichPresence(); });
            plat.set_function("presence", [this]() { return FromJson(Online::RichPresence()); });
            plat.set_function("dlc", [](int64_t app) { return Online::DlcInstalled((uint32_t)app); });
            plat.set_function("language", []() { return Online::Language(); });
            plat.set_function("language_code", []() { return Online::LanguageCode(); });
            plat.set_function("simulate_overlay", [](bool on) { Online::SimulateOverlay(on); });
            plat.set_function("simulate_dlc", [](int64_t app, sol::optional<bool> on) { Online::SimulateDlc((uint32_t)app, on.value_or(true)); });
        }
        // Subtitles and sound captions (Runtime/Subtitles): lines shown by scripts, and those the sounds' cues in
        // Data/subtitles.json queue; the app draws what the player's settings allow
        {
            sol::table subs = lua.create_named_table("subtitles");
            auto lineTable = [this](const SubtitleLine& l) {
                sol::table t = Lua->create_table();
                t["id"] = l.Id; t["text"] = l.Text; t["speaker"] = l.Speaker; t["caption"] = l.Caption;
                t["age"] = l.Age; t["duration"] = l.Duration; t["delay"] = l.Delay; t["sound"] = l.Sound;
                t["side"] = l.Side == -1 ? "left" : l.Side == 1 ? "right" : l.Side == 2 ? "behind" : "front";
                if (l.HasColor) t["color"] = l.Color;
                if (l.Spatial) t["position"] = l.Position;
                return t;
            };
            // subtitles.show(text, { speaker, duration, delay, color, caption, position }) -> id
            subs.set_function("show", [this](const std::string& text, sol::optional<sol::table> opts) {
                SubtitleLine l;
                Localization& loc = Localization::Get();
                l.Text = loc.Expand(text);
                l.Duration = 0.0f;
                if (opts) for (const auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key == "speaker") l.Speaker = loc.Expand(v.as<std::string>());
                    else if (key == "duration") l.Duration = std::max(v.as<float>(), 0.0f);
                    else if (key == "delay") l.Delay = std::max(v.as<float>(), 0.0f);
                    else if (key == "color") { l.Color = v.as<glm::vec3>(); l.HasColor = true; }
                    else if (key == "caption") l.Caption = v.as<bool>();
                    else if (key == "position") { l.Position = v.as<glm::vec3>(); l.Spatial = true; }
                    else throw std::runtime_error("subtitles.show: unknown key '" + key + "' (speaker, duration, delay, color, caption, position)");
                }
                return Subs.Show(std::move(l));
            });
            subs.set_function("hide", [this](uint32_t id) { return Subs.Hide(id); });
            subs.set_function("clear", [this]() { Subs.Clear(); });
            // lines(): what the player sees now (by the settings), oldest first; lines(true): every line, waiting ones too
            subs.set_function("lines", [this, lineTable](sol::optional<bool> all) {
                sol::table out = Lua->create_table();
                int i = 1;
                if (all.value_or(false)) for (const SubtitleLine& l : Subs.All()) out[i++] = lineTable(l);
                else for (const SubtitleLine& l : Subs.Visible(Access)) out[i++] = lineTable(l);
                return out;
            });
            subs.set_function("cues", [this](const std::string& sound) {   // that sound's cues in Data/subtitles.json
                sol::table out = Lua->create_table();
                int i = 1;
                if (const auto* cues = Subs.CuesFor(sound))
                    for (const SubtitleCue& c : *cues)
                        out[i++] = Lua->create_table_with("at", c.At, "duration", c.Duration, "text", c.Text, "speaker", c.Speaker, "caption", c.Caption);
                return out;
            });
            subs.set_function("duration", [](const std::string& text) { return SubtitleAutoDuration(text); });   // the automatic one
        }
        // The player's accessibility settings: accessibility.get() / accessibility.set{ ... } (sends accessibility_changed)
        {
            sol::table acc = lua.create_named_table("accessibility");
            auto toTable = [this](const AccessibilitySettings& a) {
                sol::table r = Lua->create_table();
                r["subtitles"] = a.Subtitles; r["captions"] = a.Captions; r["speaker_names"] = a.SpeakerNames;
                r["speaker_colors"] = a.SpeakerColors; r["caption_direction"] = a.CaptionDirection;
                r["subtitle_size"] = a.SubtitleSize; r["subtitle_background"] = a.SubtitleBackground;
                r["color_vision"] = ColorVisionName(a.ColorVision); r["color_vision_strength"] = a.ColorVisionStrength;
                r["reduce_motion"] = a.ReduceMotion;
                return r;
            };
            acc.set_function("get", [this, toTable]() { return toTable(Access); });
            acc.set_function("set", [this, toTable](const sol::table& t) {
                AccessibilitySettings a = Access;
                for (const auto& [k, v] : t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key == "subtitles") a.Subtitles = v.as<bool>();
                    else if (key == "captions") a.Captions = v.as<bool>();
                    else if (key == "speaker_names") a.SpeakerNames = v.as<bool>();
                    else if (key == "speaker_colors") a.SpeakerColors = v.as<bool>();
                    else if (key == "caption_direction") a.CaptionDirection = v.as<bool>();
                    else if (key == "subtitle_size") a.SubtitleSize = std::clamp(v.as<float>(), 0.75f, 2.0f);
                    else if (key == "subtitle_background") a.SubtitleBackground = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "color_vision") {
                        const int cv = ColorVisionFromName(v.as<std::string>());
                        if (cv < 0) throw std::runtime_error("accessibility.set: color_vision is off, protanopia, deuteranopia or tritanopia");
                        a.ColorVision = cv;
                    }
                    else if (key == "color_vision_strength") a.ColorVisionStrength = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "reduce_motion") a.ReduceMotion = v.as<bool>();
                    else throw std::runtime_error("accessibility.set: unknown key '" + key + "' (subtitles, captions, speaker_names, "
                        "speaker_colors, caption_direction, subtitle_size, subtitle_background, color_vision, color_vision_strength, reduce_motion)");
                }
                if (!(a == Access)) {
                    Access = a;
                    AccessRevision++;
                    UIC.SetReduceMotion(a.ReduceMotion);
                    if (Events.size() < 1024) Events.push_back({ "accessibility_changed", FromJson(AccessibilityToJson(a, true)) });
                }
                return toTable(Access);
            });
            acc.set_function("reduce_motion", [this]() { return Access.ReduceMotion; });   // the one scripts ask most (camera shake)
            acc.set_function("color_visions", [this]() { return Lua->create_table_with(1, "off", 2, "protanopia", 3, "deuteranopia", 4, "tritanopia"); });
        }
        // Camera effects (Scene::CameraFx): depth of field, motion blur, chromatic aberration, sharpening. Sets what the
        // table gives, returns every setting plus `focus` (the focus distance used last frame: auto focus's, read back)
        scene.set_function("camera_effects", [this](sol::optional<sol::table> t, sol::this_state s) {
            auto& c = ActiveScene->CameraFx;
            if (t) {
                for (const auto& [k, v] : *t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key == "depth_of_field") c.DepthOfField = v.as<bool>();
                    else if (key == "focus_distance") c.FocusDistance = std::clamp(v.as<float>(), 0.05f, 10000.0f);
                    else if (key == "focus_range") c.FocusRange = std::clamp(v.as<float>(), 0.0f, 1000.0f);
                    else if (key == "blur_size") c.BlurSize = std::clamp(v.as<float>(), 0.0f, 64.0f);
                    else if (key == "near_blur") c.NearBlur = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "auto_focus") c.AutoFocus = v.as<bool>();
                    else if (key == "auto_focus_speed") c.AutoFocusSpeed = std::clamp(v.as<float>(), 0.0f, 100.0f);
                    else if (key == "motion_blur") c.MotionBlur = v.as<bool>();
                    else if (key == "shutter") c.Shutter = std::clamp(v.as<float>(), 0.0f, 2.0f);
                    else if (key == "max_blur") c.MaxBlur = std::clamp(v.as<float>(), 0.0f, 128.0f);
                    else if (key == "chromatic_aberration") c.ChromaticAberration = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "sharpen") c.Sharpen = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else throw std::runtime_error("scene.camera_effects: unknown key '" + key + "' (depth_of_field, focus_distance, focus_range, "
                        "blur_size, near_blur, auto_focus, auto_focus_speed, motion_blur, shutter, max_blur, chromatic_aberration, sharpen)");
                }
            }
            sol::state_view L(s);
            sol::table r = L.create_table();
            r["depth_of_field"] = c.DepthOfField; r["focus_distance"] = c.FocusDistance; r["focus_range"] = c.FocusRange;
            r["blur_size"] = c.BlurSize; r["near_blur"] = c.NearBlur; r["auto_focus"] = c.AutoFocus;
            r["auto_focus_speed"] = c.AutoFocusSpeed; r["motion_blur"] = c.MotionBlur; r["shutter"] = c.Shutter;
            r["max_blur"] = c.MaxBlur; r["chromatic_aberration"] = c.ChromaticAberration; r["sharpen"] = c.Sharpen;
            r["focus"] = ActiveScene->CameraFxFocus;
            return r;
        });
        // The physical sky and the time of day (Scene::Sky): sets what the table gives, returns every setting
        scene.set_function("sky",[this](sol::optional<sol::table> t, sol::this_state s) {
            auto& k = ActiveScene->Sky;
            if (t) {
                for (const auto& [kk, v] : *t) {
                    const std::string key = kk.is<std::string>() ? kk.as<std::string>() : std::string("?");
                    if (key == "physical") k.Physical = v.as<bool>();
                    else if (key == "haze") k.Haze = std::clamp(v.as<float>(), 0.0f, 20.0f);
                    else if (key == "exposure") k.Exposure = std::max(v.as<float>(), 0.0f);
                    else if (key == "sun_size") k.SunSize = std::clamp(v.as<float>(), 0.05f, 20.0f);
                    else if (key == "clouds") k.Clouds = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "cloud_density") k.CloudDensity = std::clamp(v.as<float>(), 0.0f, 2.0f);
                    else if (key == "cloud_speed") k.CloudSpeed = v.as<float>();
                    else if (key == "stars") k.Stars = v.as<bool>();
                    else if (key == "volumetric_clouds") k.VolumetricClouds = v.as<bool>();
                    else if (key == "cloud_bottom") k.CloudBottom = std::clamp(v.as<float>(), 0.0f, 20000.0f);
                    else if (key == "cloud_thickness") k.CloudThickness = std::clamp(v.as<float>(), 50.0f, 10000.0f);
                    else if (key == "cloud_scale") k.CloudScale = std::clamp(v.as<float>(), 0.1f, 10.0f);
                    else if (key == "cloud_shadows") k.CloudShadows = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "time_of_day") k.TimeOfDay = v.as<bool>();
                    else if (key == "hour") { k.Hour = std::fmod(v.as<float>(), 24.0f); if (k.Hour < 0.0f) k.Hour += 24.0f; }
                    else if (key == "day_minutes") k.DayMinutes = std::max(v.as<float>(), 0.0f);
                    else if (key == "latitude") k.Latitude = std::clamp(v.as<float>(), -90.0f, 90.0f);
                    else if (key == "day_of_year") k.DayOfYear = std::clamp(v.as<float>(), 1.0f, 366.0f);
                    else if (key == "north") k.North = v.as<float>();
                    else if (key == "sun_intensity") k.SunIntensity = std::max(v.as<float>(), 0.0f);
                    else if (key == "moon_intensity") k.MoonIntensity = std::max(v.as<float>(), 0.0f);
                    else throw std::runtime_error("scene.sky: unknown key '" + key + "'");
                }
                if (k.TimeOfDay) ApplyTimeOfDay(*ActiveScene, k);   // the sun moves now, not at the next draw
            }
            sol::state_view L(s);
            sol::table r = L.create_table();
            r["physical"] = k.Physical; r["haze"] = k.Haze; r["exposure"] = k.Exposure; r["sun_size"] = k.SunSize;
            r["clouds"] = k.Clouds; r["cloud_density"] = k.CloudDensity; r["cloud_speed"] = k.CloudSpeed; r["stars"] = k.Stars;
            r["volumetric_clouds"] = k.VolumetricClouds; r["cloud_bottom"] = k.CloudBottom; r["cloud_thickness"] = k.CloudThickness;
            r["cloud_scale"] = k.CloudScale; r["cloud_shadows"] = k.CloudShadows;
            r["time_of_day"] = k.TimeOfDay; r["hour"] = k.Hour; r["day_minutes"] = k.DayMinutes; r["latitude"] = k.Latitude;
            r["day_of_year"] = k.DayOfYear; r["north"] = k.North; r["sun_intensity"] = k.SunIntensity; r["moon_intensity"] = k.MoonIntensity;
            return r;
        });
        // Towards the sun at the time of day (whether or not the clock places the light), and the sunlight's colour left
        scene.set_function("sun_direction", [this]() { return SkySunDirection(ActiveScene->Sky); });
        // The share of sunlight volumetric clouds let through at a point (last frame's shadow map; 1 = none)
        scene.set_function("cloud_shadow", [this](const glm::vec3& p) { return ActiveScene->CloudShadowAt(p); });
        // The light the scene's sun gives: the direction it travels and its colour x intensity (nil without a lit sun)
        scene.set_function("sun_light", [this]() -> std::tuple<sol::optional<glm::vec3>, sol::optional<glm::vec3>> {
            glm::vec3 d, c;
            if (!ActiveScene->SunLight(d, c)) return { sol::nullopt, sol::nullopt };
            return { d, c };
        });
        scene.set_function("sky_transmittance", [this](const glm::vec3& dir) { return SkyTransmittance(dir, ActiveScene->Sky.Haze); });
        // Where point lights are sorted into clusters (Scene::GpuLightBinning): "gpu" (a compute shader, the default)
        // or "cpu"; sets it first if given, returns the one in use
        scene.set_function("light_binning", [this](sol::optional<std::string> mode) {
            if (mode) {
                if (*mode != "gpu" && *mode != "cpu") throw std::runtime_error("scene.light_binning: \"gpu\" or \"cpu\"");
#ifndef __EMSCRIPTEN__
                ActiveScene->GpuLightBinning = *mode == "gpu";   // (the web build always bins on the CPU)
#endif
            }
            return std::string(ActiveScene->GpuLightBinning && LightClusters::GpuAvailable() ? "gpu" : "cpu");
        });
        // GPU occlusion culling of the opaque scene (Scene::OcclusionCulling): sets it first if given, returns whether it is on
        scene.set_function("occlusion_culling", [this](sol::optional<bool> on) {
            if (on) ActiveScene->OcclusionCulling = *on;
            return ActiveScene->OcclusionCulling && OcclusionCulling::Supported();
        });
        // The GPU scene (Scene::GpuSceneEnabled): sets it first if given, returns whether it is on (and can be)
        scene.set_function("gpu_scene", [this](sol::optional<bool> on) {
            if (on) ActiveScene->GpuSceneEnabled = *on;
            return ActiveScene->GpuSceneEnabled && GpuScene::Supported();
        });
        // GPU culling of sun shadow casters (Scene::ShadowCasterCulling): sets it first if given, returns whether it is on
        scene.set_function("shadow_culling", [this](sol::optional<bool> on) {
            if (on) ActiveScene->ShadowCasterCulling = *on;
            return ActiveScene->ShadowCasterCulling && OcclusionCulling::Supported();
        });
        // Level-of-detail distance scale (Scene::Lod.DistanceScale): reads it, or sets it first
        scene.set_function("lod_scale", [this](sol::optional<float> v) {
            if (v) ActiveScene->Lod.DistanceScale = std::max(*v, 0.01f);
            return ActiveScene->Lod.DistanceScale;
        });
        // Terrain level-of-detail error in pixels (Scene::Lod.TerrainError; 0 = full detail): reads it, or sets it first
        scene.set_function("terrain_lod_error", [this](sol::optional<float> v) {
            if (v) ActiveScene->Lod.TerrainError = std::max(*v, 0.0f);
            return ActiveScene->Lod.TerrainError;
        });
        // Terrain geomorphing (Scene::Lod.TerrainMorph): reads it, or sets it first
        scene.set_function("terrain_morph", [this](sol::optional<bool> v) {
            if (v) ActiveScene->Lod.TerrainMorph = *v;
            return ActiveScene->Lod.TerrainMorph;
        });
        scene.set_function("raycast", [this](const glm::vec3& origin, const glm::vec3& dir, float maxDist,
            sol::optional<ScriptEntity> ignore) -> sol::object {
            RayHit hit;
            if (!Physics || !Physics->Raycast(origin, dir, maxDist, hit, ignore ? ignore->Handle : entt::null))
                return sol::make_object(*Lua, sol::lua_nil);
            return HitTable(hit);
        });

        // A sphere swept along a ray (cameras, wide probes): the same result as raycast. static_only: only the level
        scene.set_function("spherecast", [this](const glm::vec3& origin, const glm::vec3& dir, float maxDist, float radius,
            sol::optional<ScriptEntity> ignore, sol::optional<bool> staticOnly) -> sol::object {
            RayHit hit;
            if (!Physics || !Physics->SphereCast(origin, dir, maxDist, radius, hit, ignore ? ignore->Handle : entt::null,
                staticOnly.value_or(false)))
                return sol::make_object(*Lua, sol::lua_nil);
            return HitTable(hit);
        });
        // Every body touching a sphere / capsule now: one hit per entity, nearest first
        auto overlapOpts = [](const sol::optional<sol::table>& opts, entt::entity& ignore, bool& statics, bool& triggers) {
            ignore = entt::null; statics = true; triggers = false;
            if (!opts) return;
            if (auto e = opts->get<sol::optional<ScriptEntity>>("ignore")) ignore = e->Handle;
            statics = opts->get<sol::optional<bool>>("static").value_or(true);
            triggers = opts->get<sol::optional<bool>>("triggers").value_or(false);
        };
        auto overlapResult = [this](const std::vector<RayHit>& hits) {
            sol::table out = Lua->create_table(static_cast<int>(hits.size()), 0);
            int i = 1;
            for (const RayHit& h : hits)
                out[i++] = HitTable(h);
            return out;
        };
        scene.set_function("overlap_sphere", [this, overlapOpts, overlapResult](const glm::vec3& center, float radius,
            sol::optional<sol::table> opts) {
            std::vector<RayHit> hits;
            entt::entity ignore; bool statics, triggers;
            overlapOpts(opts, ignore, statics, triggers);
            if (Physics) Physics->OverlapSphere(center, radius, hits, ignore, statics, triggers);
            return overlapResult(hits);
        });
        scene.set_function("overlap_capsule", [this, overlapOpts, overlapResult](const glm::vec3& a, const glm::vec3& b,
            float radius, sol::optional<sol::table> opts) {
            std::vector<RayHit> hits;
            entt::entity ignore; bool statics, triggers;
            overlapOpts(opts, ignore, statics, triggers);
            if (Physics) Physics->OverlapCapsule(a, b, radius, hits, ignore, statics, triggers);
            return overlapResult(hits);
        });
        // ---- ui: drawn over the game view this frame, in call order. x, y, w, h are 0..1 of the view
        sol::table ui = lua.create_named_table("ui");
        auto push = [this](ScriptUIItem item) { if (UI.size() < 1024) UI.push_back(std::move(item)); };
        auto style = [](const sol::optional<sol::table>& opts, ScriptUIItem& it) {
            if (!opts) return;
            it.Color = opts->get_or<glm::vec3>("color", it.Color);
            it.Alpha = opts->get_or<float>("alpha", it.Alpha);
            it.Rounding = opts->get_or<float>("rounding", it.Rounding);
            it.Size = opts->get_or<float>("size", it.Size);
            it.TextColor = opts->get_or<glm::vec3>("text_color", it.TextColor);
        };

        ui.set_function("text", [push, style](const std::string& text, float x, float y, sol::optional<sol::table> opts) {
            ScriptUIItem t;
            t.Text = text;
            t.X = x;
            t.Y = y;
            style(opts, t);
            if (opts) {
                const std::string align = opts->get_or<std::string>("align", "left");
                t.Align = align == "center" ? 1 : align == "right" ? 2 : 0;
                t.Regular = opts->get<sol::optional<bool>>("regular").value_or(t.Regular);   // the regular font
                t.Shadow = opts->get<sol::optional<bool>>("shadow").value_or(t.Shadow);
            }
            push(std::move(t));
        });
        ui.set_function("rect", [push, style](float x, float y, float w, float h, sol::optional<sol::table> opts) {
            ScriptUIItem r;
            r.Kind = ScriptUIItem::Type::Rect;
            r.X = x; r.Y = y; r.W = w; r.H = h;
            style(opts, r);
            push(std::move(r));
        });
        // ---- option readers for the laid-out widgets
        auto optF = [](const sol::optional<sol::table>& t, const char* k, float d) { return t ? t->get<sol::optional<float>>(k).value_or(d) : d; };
        auto optB = [](const sol::optional<sol::table>& t, const char* k, bool d) { return t ? t->get<sol::optional<bool>>(k).value_or(d) : d; };
        auto optS = [](const sol::optional<sol::table>& t, const char* k, const std::string& d) {
            return t ? t->get<sol::optional<std::string>>(k).value_or(d) : d;
        };
        auto optV = [](const sol::optional<sol::table>& t, const char* k, glm::vec3& out) {
            if (!t) return false;
            auto v = t->get<sol::optional<glm::vec3>>(k);
            if (v) out = *v;
            return (bool)v;
        };
        auto tableAt = [](const sol::variadic_args& va, size_t i) -> sol::optional<sol::table> {
            if (i < va.size() && va[i].get_type() == sol::type::table) return va[i].as<sol::table>();
            return sol::nullopt;
        };
        auto isPlaced = [](const sol::variadic_args& va, size_t minArgs) {   // the older form: positions first
            return va.size() >= minArgs && va[0].get_type() == sol::type::number;
        };

        // A filled bar. Laid out: ui.bar(fraction [, opts]). Placed: ui.bar(x, y, w, h, fraction [, opts]):
        // the back over the whole rect, the colour over `fraction` of it (from the left)
        ui.set_function("bar", [this, push, style, optF, optS, optV, tableAt, isPlaced](sol::variadic_args va) {
            if (isPlaced(va, 5)) {
                const float x = va[0].as<float>(), y = va[1].as<float>(), w = va[2].as<float>(), h = va[3].as<float>();
                const float fraction = va[4].as<float>();
                const sol::optional<sol::table> opts = tableAt(va, 5);
                ScriptUIItem back;
                back.Kind = ScriptUIItem::Type::Rect;
                back.X = x; back.Y = y; back.W = w; back.H = h;
                back.Color = glm::vec3(0.1f);
                back.Alpha = 0.6f;
                if (opts) {
                    back.Color = opts->get_or<glm::vec3>("back", back.Color);
                    back.Rounding = opts->get_or<float>("rounding", back.Rounding);
                }
                ScriptUIItem fill = back;
                fill.Color = glm::vec3(0.3f, 0.85f, 0.4f);
                fill.Alpha = 1.0f;
                style(opts, fill);
                fill.W = w * std::clamp(fraction, 0.0f, 1.0f);
                push(std::move(back));
                if (fill.W > 0.0f) push(std::move(fill));
                return;
            }
            const float fraction = va.size() > 0 ? va[0].as<float>() : 0.0f;
            const sol::optional<sol::table> opts = tableAt(va, 1);
            glm::vec3 color(0.3f, 0.85f, 0.4f), back(0.1f);
            optV(opts, "color", color);
            optV(opts, "back", back);
            UIC.Bar(fraction, optF(opts, "w", 0.0f), optF(opts, "h", 0.0f), color, back, optS(opts, "text", ""));
        });
        // Laid out: ui.image(path [, opts]). Placed: ui.image(path, x, y, w [, h] [, opts])
        // ui.map(image, x, y, size [, { center = { u, v }, span, rotation, circle, width, explored, color, alpha }]): a part of
        // a map picture in a disc (or square) size px across round x, y: center = the picture's point in the middle, span =
        // the share of the picture across (its height for a rectangle), rotation = radians the picture turns (clockwise);
        // width = px: a rectangle that wide and size tall (not a disc); explored = true: what the player hasn't explored
        // (minimap.reveal) is covered over
        ui.set_function("map", [push, optF, optB, optV](const std::string& image, float x, float y, float size, sol::optional<sol::table> opts) {
            ScriptUIItem m;
            m.Kind = ScriptUIItem::Type::Map;
            m.Text = image;
            m.X = x; m.Y = y; m.Size = size;
            if (opts) {
                if (sol::optional<sol::table> c = (*opts)["center"]; c) m.MapView = glm::vec3(c->get<sol::optional<float>>(1).value_or(0.5f), c->get<sol::optional<float>>(2).value_or(0.5f), m.MapView.z);
                m.MapView.z = std::max(optF(opts, "span", 1.0f), 1e-4f);
                m.Rotation = optF(opts, "rotation", 0.0f);
                m.W = std::max(optF(opts, "width", 0.0f), 0.0f);
                m.Circle = m.W > 0.0f ? false : optB(opts, "circle", true);
                optV(opts, "color", m.Color);
                m.Alpha = optF(opts, "alpha", 1.0f);
            }
            const bool explored = opts && optB(opts, "explored", false);
            ScriptUIItem fog = m;
            push(std::move(m));
            if (explored) {                               // the fog: unexplored cells dark over the picture
                fog.Text = "dyn:explored:" + image.substr(0, image.find('?'));
                fog.Color = glm::vec3(1.0f);
                push(std::move(fog));
            }
        });
        // ui.shape(name, x, y, size [, { color, alpha, rotation, outline }]): an icon size px tall round x, y: dot, ring,
        // diamond, square, triangle, arrow, star, exclaim, question, or an image path; rotation radians clockwise
        ui.set_function("shape", [push, optF, optV](const std::string& name, float x, float y, float size, sol::optional<sol::table> opts) {
            ScriptUIItem s;
            s.Kind = ScriptUIItem::Type::Shape;
            s.Text = name;
            s.X = x; s.Y = y; s.Size = size;
            optV(opts, "color", s.Color);
            s.Alpha = optF(opts, "alpha", 1.0f);
            s.Rotation = optF(opts, "rotation", 0.0f);
            s.Thickness = optF(opts, "outline", name == "ring" ? 0.0f : 1.5f);   // a ring: its width (0 = a quarter of its size)
            push(std::move(s));
        });
        ui.set_function("image", [this, push, style, optF, optV, tableAt, isPlaced](const std::string& path, sol::variadic_args va) {
            if (isPlaced(va, 3)) {
                ScriptUIItem img;
                img.Kind = ScriptUIItem::Type::Image;
                img.Text = path;
                img.X = va[0].as<float>(); img.Y = va[1].as<float>(); img.W = va[2].as<float>();
                sol::optional<sol::table> opts;
                if (va.size() > 3) {
                    if (va[3].get_type() == sol::type::number) img.H = va[3].as<float>();
                    else opts = tableAt(va, 3);
                }
                if (!opts) opts = tableAt(va, 4);
                style(opts, img);
                img.Slice = optF(opts, "slice", 0.0f);   // a 9-slice frame: this many texture pixels kept on each side
                push(std::move(img));
                return;
            }
            const sol::optional<sol::table> opts = tableAt(va, 0);
            glm::vec3 color(1.0f);
            optV(opts, "color", color);
            UIC.Image(path, optF(opts, "w", 64.0f), optF(opts, "h", 0.0f), color, optF(opts, "alpha", 1.0f));
        });
        // Laid out: ui.button(label [, opts]) -> clicked (on release). Placed: ui.button(label, x, y, w, h [, opts])
        // -> clicked (on press), drawn where it is told
        ui.set_function("button", [this, push, style, optF, optB, optS, optV, tableAt, isPlaced](const std::string& label, sol::variadic_args va) {
            if (isPlaced(va, 4)) {
                const float x = va[0].as<float>(), y = va[1].as<float>(), w = va[2].as<float>(), h = va[3].as<float>();
                ScriptUIItem b;
                b.Kind = ScriptUIItem::Type::Button;
                b.Text = label;
                b.X = x; b.Y = y; b.W = w; b.H = h;
                b.Color = glm::vec3(0.16f, 0.2f, 0.3f);
                b.Alpha = 0.92f;
                b.Rounding = 10.0f;
                b.Size = 28.0f;
                style(tableAt(va, 4), b);
                b.Image = optS(tableAt(va, 4), "image", "");   // a 9-slice frame tinted by color, instead of the rounded face
                b.Slice = optF(tableAt(va, 4), "slice", 0.0f);
                b.Hovered = PtrInside && PtrX >= x && PtrX <= x + w && PtrY >= y && PtrY <= y + h;
                b.Pressed = b.Hovered && PtrDown;
                const bool clicked = b.Hovered && PtrClicked;
                push(std::move(b));
                UIC.AddBlocker(x, y, w, h);          // ui.wants_mouse() over it
                return clicked;
            }
            const sol::optional<sol::table> opts = tableAt(va, 0);
            UIButtonOptions o;
            o.Id = optS(opts, "id", "");
            o.W = optF(opts, "w", 0.0f);
            o.H = optF(opts, "h", 0.0f);
            o.Fill = optB(opts, "fill", false);
            o.Size = optF(opts, "size", 0.0f);
            o.HasColor = optV(opts, "color", o.Color);
            o.Disabled = optB(opts, "disabled", false);
            o.Selected = optB(opts, "selected", false);
            o.Tooltip = optS(opts, "tooltip", "");
            o.DefaultFocus = optB(opts, "default_focus", false);
            return UIC.Button(label, o);
        });
        ui.set_function("mouse", [this]() { return std::make_tuple(PtrX, PtrY, PtrInside); });
        // ui.pointer() -> { x, y, inside, down, right_down, clicked (pressed this frame), wheel (notches, + = away) }:
        // the pointer over the view this frame, as the UI sees it (simulated in tests)
        ui.set_function("pointer", [this]() {
            return Lua->create_table_with("x", PtrX, "y", PtrY, "inside", PtrInside, "down", PtrDown,
                "right_down", PtrRightDown, "clicked", PtrClicked, "wheel", PtrInside ? PtrWheel : 0.0f);
        });

        // ---- laid-out UI: panels, rows, scroll regions and the widgets inside them (Runtime/UILayout.h)
        ui.set_function("begin_panel", [this, optF, optB, optS, optV](const std::string& id, sol::optional<sol::table> opts) {
            static const std::unordered_map<std::string, glm::vec2> anchors = {
                { "center", { 0.5f, 0.5f } }, { "top", { 0.5f, 0.0f } }, { "bottom", { 0.5f, 1.0f } },
                { "left", { 0.0f, 0.5f } }, { "right", { 1.0f, 0.5f } }, { "topleft", { 0.0f, 0.0f } },
                { "topright", { 1.0f, 0.0f } }, { "bottomleft", { 0.0f, 1.0f } }, { "bottomright", { 1.0f, 1.0f } } };
            UIPanelOptions o;
            o.X = optF(opts, "x", 0.5f);
            o.Y = optF(opts, "y", 0.5f);
            o.W = optF(opts, "w", 400.0f);
            o.H = optF(opts, "h", 0.0f);
            const std::string anchor = optS(opts, "anchor", "center");
            const auto it = anchors.find(anchor);
            if (it == anchors.end()) throw std::runtime_error("ui.begin_panel: unknown anchor '" + anchor + "'");
            o.Pivot = it->second;
            o.Title = optS(opts, "title", "");
            o.Close = optB(opts, "close", false);
            o.Padding = optF(opts, "padding", -1.0f);
            o.HasColor = optV(opts, "color", o.Color);
            o.Alpha = optF(opts, "alpha", -1.0f);
            o.Image = optS(opts, "image", "");
            o.Slice = optF(opts, "slice", -1.0f);
            o.Open = optB(opts, "open", true);
            o.Anim = optS(opts, "anim", "");
            o.AnimTime = optF(opts, "anim_time", 0.2f);
            o.Ease = optS(opts, "ease", "");
            o.Dir = optS(opts, "dir", "");
            o.MirrorPlace = optB(opts, "mirror_position", true);
            if (!UIDirKnown(o.Dir)) throw std::runtime_error("ui.begin_panel: unknown dir '" + o.Dir + "' (auto, ltr, rtl)");
            float probe = 0.0f;
            if (!o.Ease.empty() && !UIEase(o.Ease, 0.5f, probe)) throw std::runtime_error("ui.begin_panel: unknown ease '" + o.Ease + "'");
            if (!UIPanelAnimKnown(o.Anim)) throw std::runtime_error("ui.begin_panel: unknown anim '" + o.Anim + "'");
            return UIC.BeginPanel(id, o);
        });
        ui.set_function("panel_anim", [this](const std::string& id) -> sol::optional<float> {
            const float t = UIC.PanelAnimation(id);
            if (t < 0.0f) return sol::nullopt;
            return t;
        });
        ui.set_function("tween", [this](const std::string& id, float target, sol::optional<float> seconds, sol::optional<std::string> ease,
                                        sol::optional<float> from) {
            const std::string e = ease.value_or("out");
            float probe = 0.0f;
            if (!UIEase(e, 0.5f, probe)) throw std::runtime_error("ui.tween: unknown ease '" + e + "'");
            const float f = from.value_or(0.0f);
            return UIC.TweenTo(id, target, seconds.value_or(0.25f), e, from ? &f : nullptr);
        });
        // Tests: the items drawn so far this frame, from `first` (1-based) on: { kind, text, x, y, w, h, alpha, size }
        ui.set_function("drawn_items", [this](sol::optional<int> first, sol::this_state ts) {
            static const char* kinds[] = { "text", "rect", "image", "button", "border", "clip_push", "clip_pop", "map", "shape" };
            sol::state_view lua(ts);
            sol::table out = lua.create_table();
            for (size_t i = (size_t)std::max(first.value_or(1) - 1, 0); i < UI.size(); i++) {
                const ScriptUIItem& it = UI[i];
                sol::table t = lua.create_table();
                t["kind"] = kinds[(int)it.Kind];
                t["text"] = it.Text;
                t["x"] = it.X; t["y"] = it.Y; t["w"] = it.W; t["h"] = it.H;
                t["alpha"] = it.Alpha;
                t["size"] = it.Size;
                t["align"] = it.Align;
                out.add(t);
            }
            return out;
        });
        ui.set_function("drawn_count", [this]() { return (int)UI.size(); });
        ui.set_function("ease", [](const std::string& name, float t) {
            float out = 0.0f;
            if (!UIEase(name, t, out)) throw std::runtime_error("ui.ease: unknown ease '" + name + "'");
            return out;
        });
        ui.set_function("end_panel", [this]() { UIC.EndPanel(); });
        ui.set_function("begin_row", [this](sol::optional<float> spacing) { UIC.BeginRow(spacing.value_or(-1.0f)); });
        ui.set_function("end_row", [this]() { UIC.EndRow(); });
        ui.set_function("begin_scroll", [this](const std::string& id, float height) { UIC.BeginScroll(id, height); });
        ui.set_function("end_scroll", [this]() { UIC.EndScroll(); });
        ui.set_function("begin_column", [this](sol::optional<float> width) { UIC.BeginColumn(width.value_or(0.0f)); });
        ui.set_function("end_column", [this]() { UIC.EndColumn(); });
        ui.set_function("label", [this, optF, optB, optS, optV](const std::string& text, sol::optional<sol::table> opts) {
            UITextOptions o;
            o.Size = optF(opts, "size", 0.0f);
            o.HasColor = optV(opts, "color", o.Color);
            o.Alpha = optF(opts, "alpha", 1.0f);
            const std::string align = optS(opts, "align", "left");
            o.Align = align == "center" ? 1 : align == "right" ? 2 : 0;
            o.Bold = optB(opts, "bold", false);
            o.Muted = optB(opts, "muted", false);
            o.Wrap = optB(opts, "wrap", true);
            o.Shadow = optB(opts, "shadow", false);
            o.Width = optF(opts, "width", 0.0f);
            UIC.Label(text, o);
        });
        ui.set_function("slot", [this, optF, optB, optS, optV](const std::string& id, sol::optional<sol::table> opts) {
            UISlotOptions o;
            o.Icon = optS(opts, "icon", "");
            o.Count = (int)optF(opts, "count", 0.0f);
            o.Size = optF(opts, "size", 0.0f);
            o.Tooltip = optS(opts, "tooltip", "");
            const sol::object drag = opts ? opts->get<sol::object>("drag") : sol::object();
            o.Draggable = drag.valid() && drag.get_type() != sol::type::lua_nil && drag.get_type() != sol::type::none;
            o.Accept = optB(opts, "accept", true);
            o.Highlight = optB(opts, "highlight", false);
            o.HasColor = optV(opts, "color", o.Color);
            o.IconAlpha = optF(opts, "icon_alpha", 1.0f);
            o.DefaultFocus = optB(opts, "default_focus", false);
            const UISlotResult r = UIC.Slot(id, o);
            if (r.DragStarted) DragPayload = drag;
            sol::object dropped = sol::make_object(*Lua, sol::lua_nil);
            if (r.Dropped) dropped = DragPayload.valid() ? DragPayload : sol::make_object(*Lua, true);
            return std::make_tuple(r.Clicked, dropped, r.RightClicked, r.Hovered);
        });
        ui.set_function("tabs", [this](const std::string& id, sol::table labels, int current) {
            std::vector<std::string> list;
            for (size_t i = 1; i <= labels.size(); i++) list.push_back(labels.get<std::string>(i));
            return UIC.Tabs(id, list, current - 1) + 1;
        });
        ui.set_function("space", [this](sol::optional<float> h) { UIC.Space(h.value_or(UIC.Theme.Spacing)); });
        ui.set_function("separator", [this]() { UIC.Separator(); });
        ui.set_function("tooltip", [this](const std::string& text) { UIC.Tooltip(text); });
        // input(id, text, { w, h, size, hint, max, password, filter = "integer"|"decimal"|"name", disabled, focus,
        //   select_all, keep_focus, tooltip, multiline, lines, wrap, keyboard = "auto"|"always"|"never" }) -> text, submitted, focused
        ui.set_function("input", [this, optF, optB, optS](const std::string& id, sol::optional<std::string> text, sol::optional<sol::table> opts) {
            UIInputOptions o;
            o.W = optF(opts, "w", 0.0f);
            o.H = optF(opts, "h", 0.0f);
            o.Size = optF(opts, "size", 0.0f);
            o.Hint = optS(opts, "hint", "");
            o.MaxLength = std::max(0, (int)optF(opts, "max", 0.0f));
            o.Password = optB(opts, "password", false);
            const std::string filter = optS(opts, "filter", "");
            if (filter == "integer") o.Filter = UIInputFilter::Integer;
            else if (filter == "decimal") o.Filter = UIInputFilter::Decimal;
            else if (filter == "name") o.Filter = UIInputFilter::Name;
            else if (!filter.empty()) throw std::runtime_error("ui.input filter must be \"integer\", \"decimal\" or \"name\"");
            o.Disabled = optB(opts, "disabled", false);
            o.Focus = optB(opts, "focus", false);
            o.SelectAll = optB(opts, "select_all", true);
            o.KeepFocus = optB(opts, "keep_focus", false);
            o.Tooltip = optS(opts, "tooltip", "");
            o.DefaultFocus = optB(opts, "default_focus", false);
            o.Multiline = optB(opts, "multiline", false);
            o.Lines = std::max(1, (int)optF(opts, "lines", 4.0f));
            o.Wrap = optB(opts, "wrap", true);
            const std::string kb = optS(opts, "keyboard", "auto");
            if (kb == "auto") o.Keyboard = 0; else if (kb == "always") o.Keyboard = 1; else if (kb == "never") o.Keyboard = 2;
            else throw std::runtime_error("ui.input keyboard must be \"auto\", \"always\" or \"never\"");
            const UIInputResult r = UIC.Input(id, text.value_or(std::string()), o);
            return std::make_tuple(r.Text, r.Submitted, r.Focused);
        });
        // slider(id, value, { min = 0, max = 1, step, w, h, text, color, disabled, tooltip, default_focus }) -> value, changed
        ui.set_function("slider", [this, optF, optB, optS, optV](const std::string& id, float value, sol::optional<sol::table> opts) {
            UISliderOptions o;
            o.Min = optF(opts, "min", 0.0f);
            o.Max = optF(opts, "max", 1.0f);
            o.Step = std::max(0.0f, optF(opts, "step", 0.0f));
            o.W = optF(opts, "w", 0.0f);
            o.H = optF(opts, "h", 0.0f);
            o.Text = optS(opts, "text", "");
            o.HasColor = optV(opts, "color", o.Color);
            o.Disabled = optB(opts, "disabled", false);
            o.Tooltip = optS(opts, "tooltip", "");
            o.DefaultFocus = optB(opts, "default_focus", false);
            const UISliderResult r = UIC.Slider(id, value, o);
            return std::make_tuple(r.Value, r.Changed);
        });
        // Gamepad / keyboard navigation (the ui_* input actions)
        ui.set_function("back", [this]() { return UIC.ConsumeBack(); });          // Back pressed and not used by the UI
        ui.set_function("navigating", [this]() { return UIC.NavVisible(); });     // the focus ring is showing
        ui.set_function("nav_focused", [this]() { return UIC.NavFocusedLast(); }); // the widget just placed has it
        ui.set_function("focus_default", [this]() { UIC.FocusDefault(); });       // back to the topmost panel's default
        ui.set_function("typing", [this]() { return UIC.KeyboardFocused(); });
        // Right to left: ui.direction([ "auto" | "ltr" | "rtl" ]) -> the setting, and whether panels mirror now
        ui.set_function("direction", [this](sol::optional<std::string> d) {
            if (d) UIC.SetDirection(*d);
            return std::make_tuple(UIC.Direction(), UIC.RightToLeft() ? std::string("rtl") : std::string("ltr"));
        });
        ui.set_function("mirrored", [this]() { return UIC.Mirrored(); });   // inside a mirrored panel
        // Tests: an IME composition (text, cursor in code points; "" or nil ends it), as the window would report it
        ui.set_function("simulate_preedit", [this](sol::optional<std::string> text, sol::optional<int> cursor) {
            SimPreedit = text.value_or("");
            SimPreeditCursor = cursor.value_or((int)TextShaping::Decode(SimPreedit).size());
            SimPreeditOn = !SimPreedit.empty();
        });
        ui.set_function("preedit", [this]() { return UIC.Preedit(); });
        // ime_caret() -> x, y, h (0..1 of the view) where the focused field's caret was drawn, else nil
        ui.set_function("ime_caret", [this]() -> sol::object {
            float x, y, h;
            if (!UIC.ImeCaret(x, y, h)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Lua->create_table_with(1, x, 2, y, 3, h));
        });
        ui.set_function("unfocus", [this]() { UIC.Unfocus(); });
        // Tests: type text / press keys ("backspace", "ctrl+a", "shift+left" ...) as if on the next frame
        ui.set_function("simulate_type", [this](const std::string& s) {
            for (size_t i = 0; i < s.size();) {
                const unsigned char c = (unsigned char)s[i];
                const size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
                uint32_t cp = n == 1 ? c : c & (n == 2 ? 0x1F : n == 3 ? 0x0F : 0x07);
                for (size_t k = 1; k < n && i + k < s.size(); k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
                SimText.push_back(TextEvent{ cp, 0, 0 });
                i += n;
            }
        });
        ui.set_function("simulate_key", [this](const std::string& spec) {
            static const std::unordered_map<std::string, int> keys = {
                { "backspace", 259 }, { "delete", 261 }, { "left", 263 }, { "right", 262 }, { "home", 268 }, { "end", 269 }, { "up", 265 }, { "down", 264 },
                { "enter", 257 }, { "escape", 256 }, { "tab", 258 }, { "a", 65 }, { "c", 67 }, { "v", 86 }, { "x", 88 } };
            int mods = 0;
            std::string rest = spec;
            for (size_t p; (p = rest.find('+')) != std::string::npos; rest = rest.substr(p + 1)) {
                const std::string m = rest.substr(0, p);
                if (m == "ctrl") mods |= Mod::Control;
                else if (m == "shift") mods |= Mod::Shift;
                else if (m == "alt") mods |= Mod::Alt;
                else throw std::runtime_error("ui.simulate_key: unknown modifier \"" + m + "\"");
            }
            const auto it = keys.find(rest);
            if (it == keys.end()) throw std::runtime_error("ui.simulate_key: unknown key \"" + rest + "\"");
            SimText.push_back(TextEvent{ 0, it->second, mods });
        });
        ui.set_function("wants_mouse", [this]() { return UIC.WantsMouse(); });
        // on_screen_keyboard() -> x, y, w, h (0..1 of the view) while the focused field has its on-screen keyboard open, else nil
        ui.set_function("on_screen_keyboard", [this]() -> sol::object {
            float x, y, w, h;
            if (!UIC.OnScreenKeyboard(x, y, w, h)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Lua->create_table_with(1, x, 2, y, 3, w, 4, h));
        });
        ui.set_function("dragging", [this]() -> sol::object {
            return UIC.Dragging() && DragPayload.valid() ? DragPayload : sol::make_object(*Lua, sol::lua_nil);
        });
        ui.set_function("last_rect", [this]() {
            float x, y, w, h;
            UIC.LastRect(x, y, w, h);
            return std::make_tuple(x, y, w, h);
        });
        ui.set_function("text_width", [this](const std::string& text, sol::optional<float> size, sol::optional<bool> bold) {
            return UIC.TextWidth(text, size.value_or(UIC.Theme.TextSize), bold.value_or(false));
        });
        ui.set_function("text_size", [this](const std::string& text, sol::optional<float> width, sol::optional<float> size, sol::optional<bool> bold) {
            const glm::vec2 s = UIC.TextSize(text, width.value_or(0.0f), size.value_or(UIC.Theme.TextSize), bold.value_or(false));
            return std::make_tuple(s.x, s.y);
        });
        ui.set_function("has_glyphs", [this](const std::string& text, sol::optional<bool> bold) { return UIC.HasGlyphs(text, bold.value_or(false)); });
        // Right-to-left text (Runtime/TextShaping): ui.visual(text [, "ltr" | "rtl"]) = what is drawn (Arabic letters
        // joined, every line in display order); ui.text_direction(text) = its first strong letter's ("ltr" / "rtl" /
        // "neutral")
        auto dirArg = [](const sol::optional<std::string>& d) {
            if (!d || *d == "auto") return TextShaping::Direction::Neutral;
            if (*d == "ltr") return TextShaping::Direction::LeftToRight;
            if (*d == "rtl") return TextShaping::Direction::RightToLeft;
            throw std::runtime_error("unknown direction '" + *d + "' (ltr, rtl, auto)");
        };
        ui.set_function("visual", [dirArg](const std::string& text, sol::optional<std::string> dir) {
            const std::string& s = Localization::NeedsExpand(text) ? Localization::Get().Expand(text) : text;
            return TextShaping::Visual(s, dirArg(dir));
        });
        ui.set_function("shape_arabic", [](const std::string& text) { return TextShaping::ShapeArabic(text); });
        ui.set_function("text_direction", [](const std::string& text) {
            const TextShaping::Direction d = TextShaping::FirstStrong(Localization::NeedsExpand(text) ? Localization::Get().Expand(text) : text);
            return std::string(d == TextShaping::Direction::RightToLeft ? "rtl" : d == TextShaping::Direction::LeftToRight ? "ltr" : "neutral");
        });
        ui.set_function("simulate_pointer", [this](sol::optional<float> x, sol::optional<float> y, sol::optional<bool> down,
            sol::optional<float> wheel, sol::optional<bool> right) {
            if (!x) { SimPointer = false; return; }
            SimPointer = true;
            Sim = UIPointerState{ *x, y.value_or(0.0f), true, down.value_or(false), right.value_or(false), wheel.value_or(0.0f) };
        });
        ui.set_function("theme", [this](sol::table t) {
            UITheme& th = UIC.Theme;
            auto f = [&](const char* k, float& v) { v = t.get<sol::optional<float>>(k).value_or(v); };
            auto c = [&](const char* k, glm::vec3& v) { v = t.get<sol::optional<glm::vec3>>(k).value_or(v); };
            auto s = [&](const char* k, std::string& v) { v = t.get<sol::optional<std::string>>(k).value_or(v); };
            c("panel_color", th.PanelColor); f("panel_alpha", th.PanelAlpha); s("panel_image", th.PanelImage); f("panel_slice", th.PanelSlice);
            c("border_color", th.BorderColor); f("border_alpha", th.BorderAlpha);
            c("title_color", th.TitleColor); f("title_size", th.TitleSize);
            c("text_color", th.TextColor); f("text_size", th.TextSize); c("muted_color", th.MutedColor);
            c("button_color", th.ButtonColor); c("accent_color", th.AccentColor);
            f("button_text_size", th.ButtonTextSize); f("button_height", th.ButtonHeight);
            f("padding", th.Padding); f("spacing", th.Spacing); f("rounding", th.Rounding);
            c("slot_color", th.SlotColor); f("slot_size", th.SlotSize); s("slot_image", th.SlotImage); f("slot_slice", th.SlotSlice);
            s("button_image", th.ButtonImage); f("button_slice", th.ButtonSlice);
            f("tooltip_width", th.TooltipWidth);
        });

        // ---- audio: one-shots, and the AudioSource view handed out by e.audio
        sol::table audio = lua.create_named_table("audio");
        // ---- bus effects: low-pass, echo and reverb on a whole bus (reset when Play stops)
        auto busOf = [](const std::string& name) { return LuaAudioBus(name); };
        audio.set_function("set_effects", [this, busOf](const std::string& bus, sol::optional<sol::table> t) {
            const AudioBus b = busOf(bus);
            AudioBusEffects fx;
            if (t) {
                fx.LowPass = t->get<sol::optional<float>>("lowpass").value_or(0.0f);
                auto part = [&](const char* key, float& wet, float& a, const char* an, float& b2, const char* bn) {
                    const sol::object o = (*t)[key];
                    if (o.is<float>()) wet = o.as<float>();
                    else if (o.is<sol::table>()) {
                        const sol::table p = o.as<sol::table>();
                        wet = p.get<sol::optional<float>>("wet").value_or(0.3f);
                        a = p.get<sol::optional<float>>(an).value_or(a);
                        b2 = p.get<sol::optional<float>>(bn).value_or(b2);
                    }
                    else if (o.valid() && o.get_type() != sol::type::lua_nil)
                        throw std::runtime_error(std::string("audio.set_effects: ") + key + " is a number (wet) or a table");
                };
                part("reverb", fx.ReverbWet, fx.ReverbRoom, "room", fx.ReverbDamping, "damping");
                part("echo", fx.EchoWet, fx.EchoDelay, "delay", fx.EchoDecay, "decay");
            }
            if (Audio) Audio->SetBusEffects(b, fx);
        });
        audio.set_function("effects", [this, busOf](const std::string& bus, sol::this_state s) {
            sol::state_view L(s);
            const AudioBusEffects fx = Audio ? Audio->GetBusEffects(busOf(bus)) : AudioBusEffects{};
            sol::table t = L.create_table();
            t["lowpass"] = fx.LowPass;
            t["reverb"] = L.create_table_with("wet", fx.ReverbWet, "room", fx.ReverbRoom, "damping", fx.ReverbDamping);
            t["echo"] = L.create_table_with("wet", fx.EchoWet, "delay", fx.EchoDelay, "decay", fx.EchoDecay);
            return t;
        });
        audio.set_function("clear_effects", [this, busOf](sol::optional<std::string> bus) {
            if (!Audio) return;
            if (bus) Audio->SetBusEffects(busOf(*bus), AudioBusEffects{});
            else Audio->ClearEffects();
        });
        audio.set_function("level", [this, busOf](const std::string& bus) {   // peak of the bus's output lately, 0..1+
            if (!Audio) return 0.0f;
            if (bus == "master") { float m = 0.0f; for (int i = 0; i < kAudioBusCount; i++) m = std::max(m, Audio->BusLevel((AudioBus)i)); return m; }
            return Audio->BusLevel(busOf(bus));
        });
        audio.set_function("occlusion", [this](const ScriptEntity& e) { return Audio && e.Valid() ? Audio->SourceOcclusion(e.Handle) : 0.0f; });
        // The room sound at the listener from the Reverb Zones (eased): { wet, room, damping, echo_wet, echo_delay,
        // echo_decay, weight, zone (entity or nil) }
        audio.set_function("reverb", [this](sol::this_state ts) {
            sol::state_view L(ts);
            sol::table t = L.create_table();
            const AudioReverb r = Audio ? Audio->CurrentReverb() : AudioReverb{};
            t["wet"] = r.Wet; t["room"] = r.Room; t["damping"] = r.Damping;
            t["echo_wet"] = r.EchoWet; t["echo_delay"] = r.EchoDelay; t["echo_decay"] = r.EchoDecay;
            t["weight"] = r.Weight;
            if (r.Zone != entt::null && ActiveScene && ActiveScene->Registry().valid(r.Zone)) t["zone"] = Wrap(r.Zone);
            return t;
        });
        audio.set_function("reverb_level", [this]() { return Audio ? Audio->ReverbLevel() : 0.0f; });
        // The reverbs heard now, one per zone: { { zone (entity or nil), weight, wet, room, damping, echo_wet, echo_delay,
        // echo_decay, level } }, largest weight first
        audio.set_function("reverbs", [this](sol::this_state ts) {
            sol::state_view L(ts);
            sol::table list = L.create_table();
            if (!Audio) return list;
            auto slots = Audio->ReverbSlots();
            std::stable_sort(slots.begin(), slots.end(), [](const AudioReverbSlot& a, const AudioReverbSlot& b) { return a.Weight > b.Weight; });
            int n = 1;
            for (const AudioReverbSlot& s : slots) {
                sol::table t = L.create_table();
                if (s.Zone != entt::null && ActiveScene && ActiveScene->Registry().valid(s.Zone)) t["zone"] = Wrap(s.Zone);
                t["weight"] = s.Weight; t["wet"] = s.Wet; t["room"] = s.Room; t["damping"] = s.Damping;
                t["echo_wet"] = s.EchoWet; t["echo_delay"] = s.EchoDelay; t["echo_decay"] = s.EchoDecay; t["level"] = s.Level;
                list[n++] = t;
            }
            return list;
        });
        // How a source is heard: { around (round a corner), corner (vec3 or nil), length (path, m), direct (share of the
        // straight rays blocked), bend (degrees), heard (where the voice is placed), occlusion }
        audio.set_function("path", [this](const ScriptEntity& e, sol::this_state ts) {
            sol::state_view L(ts);
            sol::table t = L.create_table();
            if (!Audio || !e.Valid()) return t;
            const AudioSourcePath p = Audio->SourcePath(e.Handle);
            t["around"] = p.Around;
            if (p.Around) t["corner"] = p.Corner;
            t["length"] = p.Length; t["direct"] = p.Direct; t["bend"] = p.Bend; t["heard"] = p.Heard;
            t["occlusion"] = Audio->SourceOcclusion(e.Handle);
            return t;
        });
        // Binaural 3D sound (headphones; AudioMix::Hrtf): hrtf([on]) -> on. binaural(e) -> { on, azimuth, elevation,
        // delay_left, delay_right (ms), alpha_left, alpha_right, left, right (output peaks) } or nil
        audio.set_function("hrtf", [this](sol::optional<bool> on) {
            if (!Audio) return false;
            if (on) { AudioMix m = Audio->GetMix(); m.Hrtf = *on; Audio->SetMix(m); }
            return Audio->GetMix().Hrtf;
        });
        audio.set_function("binaural", [this](const ScriptEntity& e, sol::this_state ts) -> sol::object {
            sol::state_view L(ts);
            AudioBinaural b;
            if (!Audio || !e.Valid() || !Audio->Binaural(e.Handle, b)) return sol::make_object(L, sol::lua_nil);
            sol::table t = L.create_table();
            t["on"] = b.On; t["azimuth"] = b.Azimuth; t["elevation"] = b.Elevation;
            t["delay_left"] = b.DelayLeft; t["delay_right"] = b.DelayRight;
            t["alpha_left"] = b.AlphaLeft; t["alpha_right"] = b.AlphaRight;
            t["left"] = b.PeakLeft; t["right"] = b.PeakRight;
            return t;
        });
        // Streaming long files: stream_threshold([bytes]) -> bytes (files at least this big stream; 0 = never),
        // streaming() -> voices reading from disk now, is_streaming(e)
        audio.set_function("stream_threshold", [this](sol::optional<double> bytes) -> double {
            if (!Audio) return 0.0;
            if (bytes) Audio->SetStreamThreshold((uint64_t)std::max(*bytes, 0.0));
            return (double)Audio->StreamThreshold();
        });
        audio.set_function("streaming", []() { return AudioEngine::StreamingVoices(); });
        audio.set_function("is_streaming", [this](const ScriptEntity& e) { return Audio && e.Valid() && Audio->SourceStreaming(e.Handle); });
        BindMusic(lua);
        auto soundOpts = [](const sol::optional<sol::table>& o, float& volume, float& pitch, AudioBus& bus) {
            volume = o ? o->get<sol::optional<float>>("volume").value_or(1.0f) : 1.0f;
            pitch = o ? o->get<sol::optional<float>>("pitch").value_or(1.0f) : 1.0f;
            bus = AudioBus::SFX;
            if (o) if (auto b = o->get<sol::optional<std::string>>("bus")) bus = LuaAudioBus(*b);
        };
        audio.set_function("play", [this, soundOpts](const std::string& clip, sol::optional<sol::table> opts) {
            float v, p;
            AudioBus b;
            soundOpts(opts, v, p, b);
            if (Audio) Audio->Play(clip, v, p, b);
        });
        audio.set_function("play_at", [this, soundOpts](const std::string& clip, const glm::vec3& pos, sol::optional<sol::table> opts) {
            float v, p;
            AudioBus b;
            soundOpts(opts, v, p, b);
            if (Audio) Audio->PlayAt(clip, pos, v, p, b);
        });
        // The mix: "master" or a bus name. In the game these are the player's settings (saved when it quits);
        // in the editor, Stop puts back the mix Play began with.
        audio.set_function("set_volume", [this](const std::string& bus, float v) {
            if (!Audio) return;
            if (bus == "master") Audio->SetMasterVolume(v); else Audio->SetBusVolume(LuaAudioBus(bus), v);
        });
        audio.set_function("volume", [this](const std::string& bus) -> float {
            if (bus == "master") return Audio ? Audio->GetMasterVolume() : 1.0f;
            const AudioBus b = LuaAudioBus(bus);
            return Audio ? Audio->GetBusVolume(b) : 1.0f;
        });
        audio.set_function("set_muted", [this](const std::string& bus, bool m) {
            if (!Audio) return;
            if (bus == "master") Audio->SetMasterMuted(m); else Audio->SetBusMuted(LuaAudioBus(bus), m);
        });
        audio.set_function("muted", [this](const std::string& bus) -> bool {
            if (bus == "master") return Audio && Audio->IsMasterMuted();
            const AudioBus b = LuaAudioBus(bus);
            return Audio && Audio->IsBusMuted(b);
        });
        // The game pause as the audio sees it, and a test hook that pauses it (until simulate_pause(false) or Stop)
        audio.set_function("paused", [this]() { return Audio && Audio->IsPaused(); });
        audio.set_function("simulate_pause", [this](bool on) { if (Audio) Audio->SetTestPaused(on); });
        audio.set_function("buses", [](sol::this_state ts) {
            sol::state_view L(ts);
            sol::table out = L.create_table();
            for (int i = 0; i < kAudioBusCount; i++) out[i + 1] = std::string(AudioBusName((AudioBus)i));
            return out;
        });
        audio.set_function("voices", [this](sol::optional<std::string> bus) -> int {
            if (!Audio) return 0;
            return (int)(bus ? Audio->VoiceCount(LuaAudioBus(*bus)) : Audio->VoiceCount());
        });

        // ---- the Animator view handed out by e.animator
        // ---- the Particle Emitter view handed out by e.particles
        lua.new_usertype<ParticlesRef>("ParticleEmitter", sol::no_constructor,
            "emitting", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Emitting; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().Emitting = v; }),
            "rate", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Rate; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Rate = std::max(v, 0.0f); }),
            "fade_in", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().FadeIn; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().FadeIn = std::max(v, 0.0f); }),
            "softness", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Softness; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Softness = std::max(v, 0.0f); }),
            "emission", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Emission; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Emission = std::max(v, 0.0f); }),
            "gravity_scale", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().GravityScale; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().GravityScale = v; }),
            // colours: rgb (sRGB-style, like the pickers) + a separate alpha
            "start_color", sol::property(
                [](const ParticlesRef& p) { return glm::vec3(p.E.Get<ParticleEmitterComponent>().StartColor); },
                [](const ParticlesRef& p, const glm::vec3& v) { auto& c = p.E.Get<ParticleEmitterComponent>().StartColor; c = glm::vec4(v, c.a); }),
            "end_color", sol::property(
                [](const ParticlesRef& p) { return glm::vec3(p.E.Get<ParticleEmitterComponent>().EndColor); },
                [](const ParticlesRef& p, const glm::vec3& v) { auto& c = p.E.Get<ParticleEmitterComponent>().EndColor; c = glm::vec4(v, c.a); }),
            "count", sol::readonly_property([](const ParticlesRef& p) {     // a GPU emitter's: as read back, a few frames late
                const auto& pe = p.E.Get<ParticleEmitterComponent>();
                return (int)pe.Particles.size() + (pe.Gpu ? (int)pe.GpuAlive : 0);
            }),
            // the height of its lowest live particle (world; GPU emitters: read back a few frames late), nil with none
            "lowest", sol::readonly_property([this](const ParticlesRef& p) -> sol::optional<float> {
                const auto& pe = p.E.Get<ParticleEmitterComponent>();
                if (pe.Gpu && pe.Particles.empty()) { if (pe.GpuAlive) return pe.GpuLowest; return sol::nullopt; }
                if (pe.Particles.empty()) return sol::nullopt;
                const glm::mat4 world = ActiveScene->GetWorldMatrix(p.E.Handle);
                float low = 1e30f;
                for (const Particle& q : pe.Particles) low = std::min(low, pe.WorldSpace ? q.Position.y : (world * glm::vec4(q.Position, 1.0f)).y);
                return low;
            }),
            "gpu", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Gpu; },
                [](const ParticlesRef& p, bool v) { auto& pe = p.E.Get<ParticleEmitterComponent>(); if (pe.Gpu != v) { pe.Gpu = v; pe.GpuReset = true; } }),
            "max_particles", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().MaxParticles; },
                [](const ParticlesRef& p, int v) { p.E.Get<ParticleEmitterComponent>().MaxParticles = std::max(v, 1); }),
            "turbulence", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Turbulence; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Turbulence = v; }),
            "turbulence_scale", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().TurbulenceScale; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().TurbulenceScale = std::max(v, 0.01f); }),
            "stretch", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Stretch; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Stretch = std::max(v, 0.0f); }),
            "collide", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Collide; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().Collide = v; }),
            "bounce", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Bounce; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Bounce = std::clamp(v, 0.0f, 1.0f); }),
            "lit", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Lit; },
                [](const ParticlesRef& p, sol::object v) {
                    p.E.Get<ParticleEmitterComponent>().Lit = v.is<bool>() ? (v.as<bool>() ? 1.0f : 0.0f) : std::clamp(v.as<float>(), 0.0f, 1.0f);
                }),
            "lit_per_pixel", sol::property(                  // lit per pixel on a ball-shaped normal (with lit > 0; desktop)
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().PerPixel; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().PerPixel = v; }),
            "cast_shadows", sol::property(                   // shadows in the sun's cascades, as dense as the opacity x shadow_density
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().CastShadows; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().CastShadows = v; }),
            "shadow_density", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().ShadowDensity; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().ShadowDensity = std::clamp(v, 0.0f, 4.0f); }),
            "sort", sol::property(                           // GPU "over" emitters: back to front (CPU ones always are)
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().GpuSort; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().GpuSort = v; }),
            "on_gpu", sol::readonly_property([](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Gpu && GpuParticlesAvailable(); }),
            // tests: the last sorted GPU draw read back: { count, back_to_front, farthest, nearest } (nil: not sorted)
            "gpu_order", [this](const ParticlesRef& p) -> sol::object {
                GpuParticleOrder o;
                if (!ReadGpuParticleOrder(p.E.Get<ParticleEmitterComponent>(), o)) return sol::make_object(*Lua, sol::lua_nil);
                return sol::make_object(*Lua, Lua->create_table_with("count", o.Count, "back_to_front", o.BackToFront,
                    "farthest", o.Farthest, "nearest", o.Nearest));
            },
            "burst", [](const ParticlesRef& p, sol::optional<int> n) {
                auto& pe = p.E.Get<ParticleEmitterComponent>();
                pe.PendingBurst += std::max(0, n.value_or(pe.Burst > 0 ? pe.Burst : 20));
            },
            "clear", [](const ParticlesRef& p) {
                auto& pe = p.E.Get<ParticleEmitterComponent>();
                pe.Particles.clear();
                pe.GpuReset = true;
                pe.GpuSpawn = 0;
            },
            "preset", [](const ParticlesRef& p, const std::string& name) {
                if (!ApplyParticlePreset(p.E.Get<ParticleEmitterComponent>(), name))
                    throw std::runtime_error("unknown particle preset \"" + name + "\"");
            });
        // ---- the Trail view handed out by e.trail
        auto trailF = [](float TrailComponent::* m, float lo) {
            return sol::property([m](const TrailRef& r) { return r.E.Get<TrailComponent>().*m; },
                                 [m, lo](const TrailRef& r, float v) { r.E.Get<TrailComponent>().*m = std::max(v, lo); });
        };
        lua.new_usertype<TrailRef>("Trail", sol::no_constructor,
            "time", trailF(&TrailComponent::Time, 0.01f),
            "width", trailF(&TrailComponent::Width, 0.0f),
            "end_width", trailF(&TrailComponent::EndWidth, 0.0f),
            "emission", trailF(&TrailComponent::Emission, 0.0f),
            "min_distance", trailF(&TrailComponent::MinDistance, 0.001f),
            "color", sol::property(
                [](const TrailRef& r) { return glm::vec3(r.E.Get<TrailComponent>().StartColor); },
                [](const TrailRef& r, const glm::vec3& v) { auto& c = r.E.Get<TrailComponent>().StartColor; c = glm::vec4(v, c.a); }),
            "end_color", sol::property(
                [](const TrailRef& r) { return glm::vec3(r.E.Get<TrailComponent>().EndColor); },
                [](const TrailRef& r, const glm::vec3& v) { auto& c = r.E.Get<TrailComponent>().EndColor; c = glm::vec4(v, c.a); }),
            "alpha", sol::property(
                [](const TrailRef& r) { return r.E.Get<TrailComponent>().StartColor.a; },
                [](const TrailRef& r, float v) { r.E.Get<TrailComponent>().StartColor.a = v; }),
            "end_alpha", sol::property(
                [](const TrailRef& r) { return r.E.Get<TrailComponent>().EndColor.a; },
                [](const TrailRef& r, float v) { r.E.Get<TrailComponent>().EndColor.a = v; }),
            "additive", sol::property(
                [](const TrailRef& r) { return r.E.Get<TrailComponent>().Additive; },
                [](const TrailRef& r, bool v) { r.E.Get<TrailComponent>().Additive = v; }),
            "emitting", sol::property(
                [](const TrailRef& r) { return r.E.Get<TrailComponent>().Emitting; },
                [](const TrailRef& r, bool v) { r.E.Get<TrailComponent>().Emitting = v; }),
            "align", sol::property(
                [](const TrailRef& r) { return std::string(r.E.Get<TrailComponent>().Align == TrailAlign::Local ? "local" : "camera"); },
                [](const TrailRef& r, const std::string& v) {
                    if (v == "camera") r.E.Get<TrailComponent>().Align = TrailAlign::Camera;
                    else if (v == "local") r.E.Get<TrailComponent>().Align = TrailAlign::Local;
                    else throw std::runtime_error("trail align: \"camera\" or \"local\"");
                }),
            "texture", sol::property(
                [this](const TrailRef& r) {
                    const auto& t = r.E.Get<TrailComponent>().Texture;
                    std::string n = t && Resources.TextureName ? Resources.TextureName(t) : std::string();
                    return n.rfind("texture:", 0) == 0 ? n.substr(8) : n;
                },
                [this](const TrailRef& r, const std::string& v) { r.E.Get<TrailComponent>().Texture = v.empty() ? nullptr : LuaDecalTexture(v); }),
            "points", sol::readonly_property([](const TrailRef& r) { return (int)r.E.Get<TrailComponent>().Points.size(); }),
            // its length along the recorded points (metres, from the entity back)
            "length", sol::readonly_property([this](const TrailRef& r) {
                const auto& t = r.E.Get<TrailComponent>();
                glm::vec3 prev = glm::vec3(ActiveScene->GetWorldMatrix(r.E.Handle)[3]);
                float len = 0.0f;
                for (auto it = t.Points.rbegin(); it != t.Points.rend(); ++it) { len += glm::distance(prev, it->Position); prev = it->Position; }
                return len;
            }),
            "clear", [](const TrailRef& r) { r.E.Get<TrailComponent>().Points.clear(); });
        lua.new_usertype<AnimatorRef>("Animator", sol::no_constructor,
            "clip", sol::property(                                // setting it cross-fades to that clip
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Clip; },
                [](const AnimatorRef& a, const std::string& v) { a.E.Get<AnimatorComponent>().Clip = v; }),
            "speed", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Speed; },
                [](const AnimatorRef& a, float v) { a.E.Get<AnimatorComponent>().Speed = v; }),
            "loop", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Loop; },
                [](const AnimatorRef& a, bool v) { a.E.Get<AnimatorComponent>().Loop = v; }),
            "playing", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Playing; },
                [](const AnimatorRef& a, bool v) { a.E.Get<AnimatorComponent>().Playing = v; }),
            "time", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Time; },
                [](const AnimatorRef& a, float v) { a.E.Get<AnimatorComponent>().Time = v; }),
            // root motion: the root bone's sideways movement moves the entity (root_bone "" = automatic)
            "root_motion", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().RootMotion; },
                [](const AnimatorRef& a, bool v) { a.E.Get<AnimatorComponent>().RootMotion = v; }),
            "root_bone", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().RootBone; },
                [](const AnimatorRef& a, const std::string& v) { a.E.Get<AnimatorComponent>().RootBone = v; }),
            "blend_time", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().BlendTime; },
                [](const AnimatorRef& a, float v) { a.E.Get<AnimatorComponent>().BlendTime = std::max(v, 0.0f); }),
            // play(name [, blend seconds]): cross-fade to a clip and make sure it runs
            "play", [](const AnimatorRef& a, const std::string& clip, sol::optional<float> blend) {
                auto& an = a.E.Get<AnimatorComponent>();
                if (blend) an.BlendTime = std::max(*blend, 0.0f);
                an.Clip = clip;
                an.Playing = true;
            },
            "stop", [](const AnimatorRef& a) { a.E.Get<AnimatorComponent>().Playing = false; },
            // ---- animation graph (Animation/AnimGraph.h). graph = "AnimGraphs/x.json" switches to it ("" = back to clip)
            "graph", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Graph; },
                [this](const AnimatorRef& a, const std::string& path) {
                    auto& an = a.E.Get<AnimatorComponent>();
                    std::shared_ptr<const AnimGraph> g;
                    if (!path.empty()) {
                        g = Resources.LoadAnimGraph ? Resources.LoadAnimGraph(path) : nullptr;
                        if (!g) throw std::runtime_error("can't load the animation graph \"" + path + "\"");
                    }
                    an.Graph = path;
                    an.GraphData = g;
                    an.GraphLayers.clear();                         // starts in its entry states
                }),
            // set(name, number or bool), get(name) -> number (bools and triggers 0 / 1), trigger(name), reset_trigger(name)
            "set", [](const AnimatorRef& a, const std::string& name, sol::object v) {
                auto& an = a.E.Get<AnimatorComponent>();
                if (an.GraphData && !an.GraphData->FindParam(name))
                    throw std::runtime_error("the animation graph has no parameter \"" + name + "\"");
                if (v.is<bool>()) an.Params[name] = v.as<bool>() ? 1.0f : 0.0f;
                else if (v.is<float>()) an.Params[name] = v.as<float>();
                else throw std::runtime_error("set(name, value): value must be a number or a boolean");
            },
            "get", [](const AnimatorRef& a, const std::string& name) -> float {
                const auto& an = a.E.Get<AnimatorComponent>();
                if (auto it = an.Params.find(name); it != an.Params.end()) return it->second;
                const AnimParam* p = an.GraphData ? an.GraphData->FindParam(name) : nullptr;
                return p ? p->Default : 0.0f;
            },
            "trigger", [](const AnimatorRef& a, const std::string& name) {
                auto& an = a.E.Get<AnimatorComponent>();
                if (an.GraphData && !an.GraphData->FindParam(name))
                    throw std::runtime_error("the animation graph has no parameter \"" + name + "\"");
                an.Params[name] = 1.0f;
            },
            "reset_trigger", [](const AnimatorRef& a, const std::string& name) { a.E.Get<AnimatorComponent>().Params[name] = 0.0f; },
            // state([layer = 1]) -> the current state's name ("" without a graph); state_path([layer]) -> the same down
            // through machine states ("Combat/Attack"); state_time([layer]) -> seconds in the layer's state;
            // phase([layer]) -> 0..1 through it (a machine: through its current state); in_transition([layer]) ->
            // cross-fading into it, or inside a machine it is in; exited([layer]) -> the innermost machine it is in
            // has gone to Exit
            "state", [](const AnimatorRef& a, sol::optional<int> layer) {
                return AnimGraphStateName(a.E.Get<AnimatorComponent>(), (size_t)std::max(layer.value_or(1) - 1, 0));
            },
            "state_path", [](const AnimatorRef& a, sol::optional<int> layer) {
                return AnimGraphStatePath(a.E.Get<AnimatorComponent>(), (size_t)std::max(layer.value_or(1) - 1, 0));
            },
            "exited", [](const AnimatorRef& a, sol::optional<int> layer) {
                const AnimState* s = nullptr;
                const AnimGraphLayerState* rt = nullptr;
                return AnimGraphInnermost(a.E.Get<AnimatorComponent>(), (size_t)std::max(layer.value_or(1) - 1, 0), s, rt) && rt->Exited;
            },
            "state_time", [](const AnimatorRef& a, sol::optional<int> layer) {
                const auto& an = a.E.Get<AnimatorComponent>();
                const size_t l = (size_t)std::max(layer.value_or(1) - 1, 0);
                return l < an.GraphLayers.size() ? an.GraphLayers[l].StateTime : 0.0f;
            },
            "phase", [](const AnimatorRef& a, sol::optional<int> layer) {
                const auto& an = a.E.Get<AnimatorComponent>();
                const size_t l = (size_t)std::max(layer.value_or(1) - 1, 0);
                return l < an.GraphLayers.size() ? an.GraphLayers[l].Phase : 0.0f;
            },
            "in_transition", [](const AnimatorRef& a, sol::optional<int> layer) {
                const auto& an = a.E.Get<AnimatorComponent>();
                const size_t l = (size_t)std::max(layer.value_or(1) - 1, 0);
                if (l >= an.GraphLayers.size()) return false;
                for (const AnimGraphLayerState* r = &an.GraphLayers[l]; r; r = r->Sub.empty() ? nullptr : &r->Sub.front())
                    if (r->Fade < 1.0f) return true;
                return false;
            },
            // blend_weights([layer = 1]) -> { [clip] = weight } of the current state with the parameters now
            // (a clip state: its clip at 1; summed when a blend uses a clip twice; empty without a graph)
            "blend_weights", [this](const AnimatorRef& a, sol::optional<int> layer) {
                const auto& an = a.E.Get<AnimatorComponent>();
                sol::table out = Lua->create_table();
                const size_t l = (size_t)std::max(layer.value_or(1) - 1, 0);
                const AnimState* s = nullptr;                          // a machine: the state it is in
                const AnimGraphLayerState* rt = nullptr;
                if (!AnimGraphInnermost(an, l, s, rt)) return out;
                std::vector<std::pair<std::string, float>> w;          // nested blends multiplied out
                AnimStateClipWeights(*s, *an.GraphData, an, w);
                for (const auto& [clip, x] : w) if (x > 0.0f) out[clip] = x;
                return out;
            },
            // play_state(name [, layer = 1, blend = 0.2]): go to a state now, whatever the transitions say; a path
            // "Combat/Attack" goes into the machine Combat (unless already in it) and there to Attack
            "play_state", [](const AnimatorRef& a, const std::string& name, sol::optional<int> layer, sol::optional<float> blend) {
                if (!AnimGraphPlayState(a.E.Get<AnimatorComponent>(), (size_t)std::max(layer.value_or(1) - 1, 0), name, blend.value_or(0.2f)))
                    throw std::runtime_error("no state \"" + name + "\" in that layer of the animation graph");
            },
            // ---- IK (1-based): set_ik(n, { type = "look"|"limb"|"chain", bone, target = vec3 or entity, offset = vec3,
            //      weight, max_angle (degrees), chain, pole = vec3 (entity space) }) creates or changes one
            //      (chain: the `chain` bones above `bone` bend so it reaches the target, each at most max_angle off the animation)
            "set_ik", [](const AnimatorRef& a, int n, sol::table opts) {
                auto& iks = a.E.Get<AnimatorComponent>().IK;
                if (n < 1 || n > 8) throw std::runtime_error("IK number must be 1..8");
                if ((int)iks.size() < n) iks.resize(n);
                AnimIK& ik = iks[n - 1];
                if (const auto t = opts.get<sol::optional<std::string>>("type")) {
                    if (*t == "look") ik.Type = IKType::Look;
                    else if (*t == "limb") ik.Type = IKType::Limb;
                    else if (*t == "chain") ik.Type = IKType::Chain;
                    else throw std::runtime_error("IK type must be \"look\", \"limb\" or \"chain\"");
                }
                ik.Bone = opts.get<sol::optional<std::string>>("bone").value_or(ik.Bone);
                sol::object target = opts["target"];
                if (target.is<ScriptEntity>()) {
                    const ScriptEntity t = target.as<ScriptEntity>();
                    if (!t.Valid() || !t.Has<IDComponent>()) throw std::runtime_error("IK target entity no longer exists");
                    ik.TargetID = t.Get<IDComponent>().ID;
                    ik.Target = opts.get<sol::optional<glm::vec3>>("offset").value_or(glm::vec3(0.0f));
                }
                else if (target.is<glm::vec3>()) {
                    ik.TargetID = 0;
                    ik.Target = target.as<glm::vec3>();
                }
                if (const auto w = opts.get<sol::optional<float>>("weight")) ik.Weight = std::clamp(*w, 0.0f, 1.0f);
                ik.MaxAngle = opts.get<sol::optional<float>>("max_angle").value_or(ik.MaxAngle);
                ik.Chain = std::max(1, opts.get<sol::optional<int>>("chain").value_or(ik.Chain));
                ik.Pole = opts.get<sol::optional<glm::vec3>>("pole").value_or(ik.Pole);
            },
            "ik_weight", [](const AnimatorRef& a, int n, float w) {
                auto& iks = a.E.Get<AnimatorComponent>().IK;
                if (n < 1 || n > (int)iks.size()) throw std::runtime_error("no IK " + std::to_string(n));
                iks[n - 1].Weight = std::clamp(w, 0.0f, 1.0f);
            },
            "remove_ik", [](const AnimatorRef& a, int n) {
                auto& iks = a.E.Get<AnimatorComponent>().IK;
                if (n >= 1 && n <= (int)iks.size()) iks.erase(iks.begin() + (n - 1));
            },
            // ---- Foot placement: set_feet{ enabled, bones = { "LeftFoot", ... }, pelvis, weight, ray_up, ray_down,
            //      max_pelvis_drop, align_slope, max_slope (degrees), smoothing, body_pitch, body_roll, max_body_tilt } changes the keys given (bones replaces
            //      the list; enabled defaults to true when bones are given). feet() -> those keys plus, per foot,
            //      lift (m from the origin), ground (true when its ray hit) and normal, and pelvis_drop, fade, pitch, roll (the body's tilt now, degrees).
            "set_feet", [](const AnimatorRef& a, sol::table opts) {
                FootPlacement& f = a.E.Get<AnimatorComponent>().Feet;
                if (const auto bones = opts.get<sol::optional<sol::table>>("bones")) {
                    std::vector<FootIKLeg> legs;
                    for (size_t i = 1; i <= bones->size(); i++) {
                        const auto name = bones->get<sol::optional<std::string>>(i);
                        if (!name) throw std::runtime_error("feet bones must be bone names");
                        FootIKLeg leg{ *name };
                        for (const FootIKLeg& old : f.Feet) if (old.Bone == *name) leg = old;   // keep its smoothing
                        legs.push_back(leg);
                    }
                    f.Feet = std::move(legs);
                    f.Enabled = true;
                }
                f.Enabled = opts.get<sol::optional<bool>>("enabled").value_or(f.Enabled);
                f.Pelvis = opts.get<sol::optional<std::string>>("pelvis").value_or(f.Pelvis);
                if (const auto w = opts.get<sol::optional<float>>("weight")) f.Weight = std::clamp(*w, 0.0f, 1.0f);
                f.RayUp = std::max(0.0f, opts.get<sol::optional<float>>("ray_up").value_or(f.RayUp));
                f.RayDown = std::max(0.0f, opts.get<sol::optional<float>>("ray_down").value_or(f.RayDown));
                f.MaxPelvisDrop = std::max(0.0f, opts.get<sol::optional<float>>("max_pelvis_drop").value_or(f.MaxPelvisDrop));
                f.AlignSlope = std::clamp(opts.get<sol::optional<float>>("align_slope").value_or(f.AlignSlope), 0.0f, 1.0f);
                f.MaxSlope = std::clamp(opts.get<sol::optional<float>>("max_slope").value_or(f.MaxSlope), 0.0f, 89.0f);
                f.Smoothing = std::max(0.0f, opts.get<sol::optional<float>>("smoothing").value_or(f.Smoothing));
                f.BodyPitch = std::clamp(opts.get<sol::optional<float>>("body_pitch").value_or(f.BodyPitch), 0.0f, 1.0f);
                f.BodyRoll = std::clamp(opts.get<sol::optional<float>>("body_roll").value_or(f.BodyRoll), 0.0f, 1.0f);
                f.MaxBodyTilt = std::clamp(opts.get<sol::optional<float>>("max_body_tilt").value_or(f.MaxBodyTilt), 0.0f, 60.0f);
                f.ToeContact = opts.get<sol::optional<bool>>("toe_contact").value_or(f.ToeContact);
            },
            "feet", [this](const AnimatorRef& a) {
                const FootPlacement& f = a.E.Get<AnimatorComponent>().Feet;
                sol::table bones = Lua->create_table(), lift = Lua->create_table(), ground = Lua->create_table(), normal = Lua->create_table();
                sol::table toeLift = Lua->create_table(), toeGround = Lua->create_table(), footPitch = Lua->create_table();
                for (size_t i = 0; i < f.Feet.size(); i++) {
                    bones[i + 1] = f.Feet[i].Bone;
                    lift[i + 1] = f.Feet[i].Lift;
                    ground[i + 1] = f.Feet[i].Ground > 0.5f;
                    normal[i + 1] = f.Feet[i].Normal;
                    toeLift[i + 1] = f.Feet[i].ToeLift;
                    toeGround[i + 1] = f.Feet[i].ToeGround > 0.5f;
                    footPitch[i + 1] = f.Feet[i].FootPitch;
                }
                sol::table t = Lua->create_table_with("enabled", f.Enabled, "bones", bones, "pelvis", f.Pelvis, "weight", f.Weight,
                    "ray_up", f.RayUp, "ray_down", f.RayDown, "max_pelvis_drop", f.MaxPelvisDrop, "align_slope", f.AlignSlope,
                    "max_slope", f.MaxSlope, "smoothing", f.Smoothing);
                t["lift"] = lift; t["ground"] = ground; t["normal"] = normal;
                t["pelvis_drop"] = f.PelvisDrop; t["fade"] = f.Fade;
                t["body_pitch"] = f.BodyPitch; t["body_roll"] = f.BodyRoll; t["max_body_tilt"] = f.MaxBodyTilt;
                t["pitch"] = f.Pitch; t["roll"] = f.Roll;
                t["toe_contact"] = f.ToeContact; t["toe_lift"] = toeLift; t["toe_ground"] = toeGround; t["foot_pitch"] = footPitch;
                return t;
            },
            "ik_count", [](const AnimatorRef& a) { return (int)a.E.Get<AnimatorComponent>().IK.size(); },
            "ik", [this](const AnimatorRef& a, int n) -> sol::object {
                const auto& iks = a.E.Get<AnimatorComponent>().IK;
                if (n < 1 || n > (int)iks.size()) return sol::lua_nil;
                const AnimIK& ik = iks[n - 1];
                sol::table t = Lua->create_table_with("type", ik.Type == IKType::Limb ? "limb" : ik.Type == IKType::Chain ? "chain" : "look", "bone", ik.Bone,
                    "weight", ik.Weight, "max_angle", ik.MaxAngle, "chain", ik.Chain, "pole", ik.Pole);
                // target: always the world point it aims at now; entity + offset when it follows an entity
                if (ik.TargetID != 0) {
                    const entt::entity te = a.E.Owner->FindByID(ik.TargetID);
                    t["offset"] = ik.Target;
                    if (te != entt::null) {
                        t["entity"] = MakeEntity(te);
                        t["target"] = glm::vec3(a.E.Owner->GetWorldMatrix(te)[3]) + ik.Target;
                    }
                }
                else t["target"] = ik.Target;
                return t;
            },
            // the world direction a bone faces (at rest: where the entity faces); nil if no such bone
            "bone_forward", [](const AnimatorRef& a, const std::string& bone) -> sol::optional<glm::vec3> {
                a.E.Get<AnimatorComponent>();
                const glm::vec3 d = a.E.Owner->BoneForward(a.E.Handle, bone);
                if (std::isnan(d.x)) return sol::nullopt;
                return d;
            },
            // where a bone is now, in world space (after layers and IK); nil if there is no such bone
            "bone_position", [](const AnimatorRef& a, const std::string& bone) -> sol::optional<glm::vec3> {
                a.E.Get<AnimatorComponent>();
                const glm::vec3 p = a.E.Owner->BonePosition(a.E.Handle, bone);
                if (std::isnan(p.x)) return sol::nullopt;
                return p;
            },
            // ---- events: add_event(clip, time, name), clear_events([clip]), events() -> { {clip, time, name}, ... }
            "add_event", [](const AnimatorRef& a, const std::string& clip, float time, const std::string& name) {
                a.E.Get<AnimatorComponent>().Events.push_back({ clip, time, name });
            },
            "clear_events", [](const AnimatorRef& a, sol::optional<std::string> clip) {
                auto& evs = a.E.Get<AnimatorComponent>().Events;
                if (!clip) { evs.clear(); return; }
                evs.erase(std::remove_if(evs.begin(), evs.end(), [&](const AnimEvent& e) { return e.Clip == *clip; }), evs.end());
            },
            "events", [this](const AnimatorRef& a) {
                sol::table out = Lua->create_table();
                int n = 1;
                for (const auto& ev : a.E.Get<AnimatorComponent>().Events)
                    out[n++] = Lua->create_table_with("clip", ev.Clip, "time", ev.Time, "name", ev.Name);
                return out;
            },
            // ---- layers (1-based): set_layer(n, { clip, mask, weight, speed, loop }) creates or changes one
            "set_layer", [](const AnimatorRef& a, int n, sol::table opts) {
                auto& layers = a.E.Get<AnimatorComponent>().Layers;
                if (n < 1 || n > 8) throw std::runtime_error("layer number must be 1..8");
                if ((int)layers.size() < n) layers.resize(n);
                AnimLayer& L = layers[n - 1];
                if (const auto c = opts.get<sol::optional<std::string>>("clip")) { if (*c != L.Clip) L.Time = 0.0f; L.Clip = *c; }
                L.Mask = opts.get<sol::optional<std::string>>("mask").value_or(L.Mask);
                if (const auto w = opts.get<sol::optional<float>>("weight")) { L.Weight = std::clamp(*w, 0.0f, 1.0f); L.TargetWeight = -1.0f; }
                L.Speed = opts.get<sol::optional<float>>("speed").value_or(L.Speed);
                L.Loop = opts.get<sol::optional<bool>>("loop").value_or(L.Loop);
                L.Additive = opts.get<sol::optional<bool>>("additive").value_or(L.Additive);
            },
            // layer_weight(n, weight [, seconds]): set it now, or fade to it over that many seconds
            "layer_weight", [](const AnimatorRef& a, int n, float w, sol::optional<float> seconds) {
                auto& layers = a.E.Get<AnimatorComponent>().Layers;
                if (n < 1 || n > (int)layers.size()) throw std::runtime_error("no layer " + std::to_string(n));
                AnimLayer& L = layers[n - 1];
                w = std::clamp(w, 0.0f, 1.0f);
                if (seconds && *seconds > 0.0f) { L.TargetWeight = w; L.FadeRate = std::abs(w - L.Weight) / *seconds; }
                else { L.Weight = w; L.TargetWeight = -1.0f; }
            },
            "layer", [this](const AnimatorRef& a, int n) -> sol::object {
                const auto& layers = a.E.Get<AnimatorComponent>().Layers;
                if (n < 1 || n > (int)layers.size()) return sol::lua_nil;
                const AnimLayer& L = layers[n - 1];
                return sol::make_object(*Lua, Lua->create_table_with("clip", L.Clip, "mask", L.Mask, "weight", L.Weight,
                    "speed", L.Speed, "loop", L.Loop, "additive", L.Additive, "time", L.Time));
            },
            "remove_layer", [](const AnimatorRef& a, int n) {
                auto& layers = a.E.Get<AnimatorComponent>().Layers;
                if (n >= 1 && n <= (int)layers.size()) layers.erase(layers.begin() + (n - 1));
            },
            "layer_count", [](const AnimatorRef& a) { return (int)a.E.Get<AnimatorComponent>().Layers.size(); },
            // the skeleton's bone (node) names, for layer masks
            "bones", [this](const AnimatorRef& a) {
                sol::table out = Lua->create_table();
                const auto* mr = a.E.Owner->Registry().try_get<MeshRendererComponent>(a.E.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (model) { int n = 1; for (const auto& name : model->NodeNames()) out[n++] = name; }
                return out;
            },
            // clip length in seconds (0 if unknown); no argument: the current clip
            "duration", [](const AnimatorRef& a, sol::optional<std::string> clip) {
                const auto& an = a.E.Get<AnimatorComponent>();
                const auto* mr = a.E.Owner->Registry().try_get<MeshRendererComponent>(a.E.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                return model ? model->AnimationDuration(model->FindAnimation(clip.value_or(an.Clip))) : 0.0f;
            },
            // the clip names the entity's model has
            "clips", [this](const AnimatorRef& a) {
                a.E.Get<AnimatorComponent>();
                sol::table out = Lua->create_table();
                const auto* mr = a.E.Owner->Registry().try_get<MeshRendererComponent>(a.E.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (model) { int n = 1; for (const auto& name : model->AnimationNames()) out[n++] = name; }
                return out;
            });

        lua.new_usertype<AudioRef>("AudioSource", sol::no_constructor,
            "clip", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Clip; },
                [](const AudioRef& a, const std::string& v) { a.E.Get<AudioSourceComponent>().Clip = v; }),
            "volume", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Volume; },
                [](const AudioRef& a, float v) { a.E.Get<AudioSourceComponent>().Volume = v; }),
            "pitch", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Pitch; },
                [](const AudioRef& a, float v) { a.E.Get<AudioSourceComponent>().Pitch = v; }),
            "loop", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Loop; },
                [](const AudioRef& a, bool v) { a.E.Get<AudioSourceComponent>().Loop = v; }),
            "bus", sol::property(
                [](const AudioRef& a) { return std::string(AudioBusName(a.E.Get<AudioSourceComponent>().Bus)); },
                [](const AudioRef& a, const std::string& v) { a.E.Get<AudioSourceComponent>().Bus = LuaAudioBus(v); }),
            "occlusion", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Occlusion; },
                [](const AudioRef& a, float v) { a.E.Get<AudioSourceComponent>().Occlusion = std::clamp(v, 0.0f, 1.0f); }),
            "reverb", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Reverb; },
                [](const AudioRef& a, float v) { a.E.Get<AudioSourceComponent>().Reverb = std::clamp(v, 0.0f, 1.0f); }),
            "around", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Around; },
                [](const AudioRef& a, bool v) { a.E.Get<AudioSourceComponent>().Around = v; }),
            "occluded", sol::readonly_property([this](const AudioRef& a) {   // how muffled it is now, 0..1
                a.E.Get<AudioSourceComponent>();
                return Audio ? Audio->SourceOcclusion(a.E.Handle) : 0.0f;
            }),
            "playing", sol::readonly_property([this](const AudioRef& a) {
                a.E.Get<AudioSourceComponent>();
                return Audio && Audio->IsSourcePlaying(a.E.Handle);
            }),
            "play", [this](const AudioRef& a) { a.E.Get<AudioSourceComponent>(); if (Audio) Audio->PlaySource(a.E.Handle); },
            "stop", [this](const AudioRef& a) { a.E.Get<AudioSourceComponent>(); if (Audio) Audio->StopSource(a.E.Handle); });

        // ---- camera usertype
        lua.new_usertype<CameraRef>("Camera", sol::no_constructor,
            "fov", sol::property(
                [](const CameraRef& c) { return c.E.Get<CameraComponent>().FOV; },
                [](const CameraRef& c, float v) { c.E.Get<CameraComponent>().FOV = v; }),
            "primary", sol::property(
                [](const CameraRef& c) { return c.E.Get<CameraComponent>().Primary; },
                [](const CameraRef& c, bool v) { c.E.Get<CameraComponent>().Primary = v; }),
            "small_objects", sol::property(
                [](const CameraRef& c) { return c.E.Get<CameraComponent>().SmallObjects; },
                [](const CameraRef& c, float v) { c.E.Get<CameraComponent>().SmallObjects = std::max(v, 0.0f); }),
            "grass_distance", sol::property(
                [](const CameraRef& c) { return c.E.Get<CameraComponent>().GrassDistance; },
                [](const CameraRef& c, float v) { c.E.Get<CameraComponent>().GrassDistance = std::max(v, 0.0f); }));

        // Joints (JointComponent): settings, and what the physics world says about it now. Changing type, connected,
        // anchor, axis, limits, spring or collide_connected rebuilds it next step (at the poses then); motor, friction
        // and break force apply at once. broken = false mends a broken joint (rebuilt where the bodies are).
        auto jointTypeName = [](JointType t) {
            static const char* k[] = { "fixed", "point", "hinge", "slider", "distance", "six_axis" };
            return std::string(k[std::clamp((int)t, 0, 5)]);
        };
        auto parseJointType = [](const std::string& s) {
            if (s == "fixed") return JointType::Fixed;
            if (s == "point") return JointType::Point;
            if (s == "hinge") return JointType::Hinge;
            if (s == "slider") return JointType::Slider;
            if (s == "distance") return JointType::Distance;
            if (s == "six_axis") return JointType::SixAxis;
            throw std::runtime_error("unknown joint type '" + s + "' (fixed, point, hinge, slider, distance, six_axis)");
        };
        auto parseMotor = [](const std::string& s) {
            if (s == "off") return JointMotor::Off;
            if (s == "velocity") return JointMotor::Velocity;
            if (s == "position") return JointMotor::Position;
            throw std::runtime_error("unknown joint motor '" + s + "' (off, velocity, position)");
        };
        auto entityID = [](const ScriptEntity& e) -> uint64_t {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            const auto* id = e.Owner->Registry().try_get<IDComponent>(e.Handle);
            return id ? id->ID : 0;
        };
        auto state = [this](const JointRef& j) { return Physics ? Physics->GetJointState(j.E.Handle) : JointState{}; };
        lua.new_usertype<JointRef>("Joint", sol::no_constructor,
            "type", sol::property(
                [jointTypeName](const JointRef& j) { return jointTypeName(j.E.Get<JointComponent>().Type); },
                [parseJointType](const JointRef& j, const std::string& v) { j.E.Get<JointComponent>().Type = parseJointType(v); }),
            "connected", sol::property(
                [this](const JointRef& j) -> sol::object {
                    const uint64_t id = j.E.Get<JointComponent>().ConnectedID;
                    const entt::entity o = id ? j.E.Owner->FindByID(id) : entt::null;
                    return o != entt::null ? MakeEntity(o) : sol::make_object(*Lua, sol::lua_nil);
                },
                [entityID](const JointRef& j, sol::object v) {
                    j.E.Get<JointComponent>().ConnectedID = v.is<ScriptEntity>() ? entityID(v.as<ScriptEntity>()) : 0;
                }),
            "anchor", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Anchor; },
                [](const JointRef& j, const glm::vec3& v) { j.E.Get<JointComponent>().Anchor = v; }),
            "connected_anchor", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().ConnectedAnchor; },
                [](const JointRef& j, const glm::vec3& v) { j.E.Get<JointComponent>().ConnectedAnchor = v; }),
            "axis", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Axis; },
                [](const JointRef& j, const glm::vec3& v) { j.E.Get<JointComponent>().Axis = v; }),
            // { min, max } (degrees for a hinge, metres otherwise), or nil for none
            "limits", sol::property(
                [this](const JointRef& j) -> sol::object {
                    const auto& c = j.E.Get<JointComponent>();
                    if (!c.Limits) return sol::make_object(*Lua, sol::lua_nil);
                    return sol::make_object(*Lua, Lua->create_table_with(1, c.LimitMin, 2, c.LimitMax));
                },
                [](const JointRef& j, sol::object v) {
                    auto& c = j.E.Get<JointComponent>();
                    if (v.is<sol::table>()) {
                        sol::table t = v.as<sol::table>();
                        c.Limits = true;
                        c.LimitMin = t.get<sol::optional<float>>(1).value_or(c.LimitMin);
                        c.LimitMax = t.get<sol::optional<float>>(2).value_or(c.LimitMax);
                    }
                    else c.Limits = false;
                }),
            "motor", sol::property(
                [](const JointRef& j) { static const char* k[] = { "off", "velocity", "position" }; return std::string(k[(int)j.E.Get<JointComponent>().Motor]); },
                [parseMotor](const JointRef& j, const std::string& v) { j.E.Get<JointComponent>().Motor = parseMotor(v); }),
            "motor_target", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().MotorTarget; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().MotorTarget = v; }),
            "motor_force", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().MotorForce; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().MotorForce = std::max(v, 0.0f); }),
            "friction", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Friction; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().Friction = std::max(v, 0.0f); }),
            "spring", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Spring; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().Spring = std::max(v, 0.0f); }),
            "damping", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Damping; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().Damping = std::max(v, 0.0f); }),
            "break_force", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().BreakForce; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().BreakForce = std::max(v, 0.0f); }),
            "collide_connected", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().CollideConnected; },
                [](const JointRef& j, bool v) { j.E.Get<JointComponent>().CollideConnected = v; }),
            "broken", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Broken; },
                [](const JointRef& j, bool v) { j.E.Get<JointComponent>().Broken = v; }),
            // What the physics world says (last fixed step); 0 / false until Play builds it
            "active", sol::readonly_property([state](const JointRef& j) { return state(j).Active; }),
            "angle", sol::readonly_property([state](const JointRef& j) { return state(j).Angle; }),
            "position", sol::readonly_property([state](const JointRef& j) { return state(j).Position; }),
            "length", sol::readonly_property([state](const JointRef& j) { return state(j).Length; }),
            "force", sol::readonly_property([state](const JointRef& j) { return state(j).Force; }),
            // six-axis: { move_x = "locked" | "free" | { min, max }, ... } (setting merges the axes given)
            "axes", sol::property(
                [this](const JointRef& j) {
                    const auto& c = j.E.Get<JointComponent>();
                    sol::table t = Lua->create_table();
                    for (int i = 0; i < 6; i++) {
                        if (c.SixMode[i] == JointAxisMode::Limited) t[kSixAxisNames[i]] = Lua->create_table_with(1, c.SixMin[i], 2, c.SixMax[i]);
                        else t[kSixAxisNames[i]] = c.SixMode[i] == JointAxisMode::Free ? "free" : "locked";
                    }
                    return t;
                },
                [](const JointRef& j, const sol::table& t) { SetSixAxes(j.E.Get<JointComponent>(), t); }),
            "offset", sol::readonly_property([state](const JointRef& j) { return state(j).Offset; }),
            "turn", sol::readonly_property([state](const JointRef& j) { return state(j).Turn; }));

        // Cloth (ClothComponent): settings (a shape setting rebuilds it next step; damping, friction, pressure, wind and
        // gravity are live) and the simulated state (Play only; world space, after the last fixed step)
        auto cstate = [this](const ClothRef& c) { ClothState s; bool on = Physics && Physics->GetClothState(c.E.Handle, s); return std::make_pair(on, s); };
#define MDB_CLOTH_FLOAT(name, field, lo, hi) \
            name, sol::property([](const ClothRef& c) { return c.E.Get<ClothComponent>().field; }, \
                                [](const ClothRef& c, float x) { c.E.Get<ClothComponent>().field = std::clamp(x, lo, hi); })
        lua.new_usertype<ClothRef>("Cloth", sol::no_constructor,
            "shape", sol::property([](const ClothRef& c) { return std::string(ClothShapeName(c.E.Get<ClothComponent>().Shape)); },
                [](const ClothRef& c, const std::string& s) { if (!ClothShapeFromName(s, c.E.Get<ClothComponent>().Shape)) throw std::runtime_error("cloth.shape: \"cloth\" or \"ball\""); }),
            "pin", sol::property([](const ClothRef& c) { return std::string(ClothPinName(c.E.Get<ClothComponent>().Pin)); },
                [](const ClothRef& c, const std::string& s) { if (!ClothPinFromName(s, c.E.Get<ClothComponent>().Pin)) throw std::runtime_error("cloth.pin: none, top, top_corners, corners or left"); }),
            "width", sol::property([](const ClothRef& c) { return c.E.Get<ClothComponent>().Size.x; },
                [](const ClothRef& c, float v) { c.E.Get<ClothComponent>().Size.x = std::max(v, 0.01f); }),
            "height", sol::property([](const ClothRef& c) { return c.E.Get<ClothComponent>().Size.y; },
                [](const ClothRef& c, float v) { c.E.Get<ClothComponent>().Size.y = std::max(v, 0.01f); }),
            "segments", sol::property([](const ClothRef& c) { return (int)c.E.Get<ClothComponent>().Segments; },
                [](const ClothRef& c, int v) { c.E.Get<ClothComponent>().Segments = (uint32_t)std::clamp(v, 2, 64); }),
            MDB_CLOTH_FLOAT("mass", Mass, 0.001f, 1e6f),
            MDB_CLOTH_FLOAT("stiffness", Stiffness, 0.0f, 1.0f),
            MDB_CLOTH_FLOAT("bend", Bend, 0.0f, 1.0f),
            MDB_CLOTH_FLOAT("damping", Damping, 0.0f, 1e3f),
            MDB_CLOTH_FLOAT("friction", Friction, 0.0f, 10.0f),
            MDB_CLOTH_FLOAT("pressure", Pressure, 0.0f, 1e3f),
            MDB_CLOTH_FLOAT("thickness", Thickness, 0.0f, 1.0f),
            MDB_CLOTH_FLOAT("wind", Wind, -100.0f, 100.0f),
            MDB_CLOTH_FLOAT("gravity_scale", GravityScale, -100.0f, 100.0f),
            MDB_CLOTH_FLOAT("tear", Tear, 0.0f, 100.0f),
            MDB_CLOTH_FLOAT("buoyancy", Buoyancy, 0.0f, 100.0f),
            "triangles", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Triangles; }),
            "torn", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Torn; }),
            // tear out the triangles round a world point (next step), e.g. a blade or a shot; false if not simulated
            "tear_at", [this](const ClothRef& c, const glm::vec3& p, sol::optional<float> r) {
                return Physics && Physics->TearCloth(c.E.Handle, p, r.value_or(0.15f));
            },
            "active", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).first; }),
            "vertices", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Vertices; }),
            "pinned", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Pinned; }),
            "center", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Center; }),
            "velocity", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Velocity; }),
            "min", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Min; }),
            "max", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Max; }),
            "vertex", [this](const ClothRef& c, int i) -> sol::optional<glm::vec3> {   // 1-based, world
                glm::vec3 p;
                if (Physics && i >= 1 && Physics->ClothVertex(c.E.Handle, (uint32_t)(i - 1), p)) return p;
                return sol::nullopt;
            },
            "add_impulse", [this](const ClothRef& c, const glm::vec3& imp) { if (Physics) Physics->AddClothImpulse(c.E.Handle, imp); });
#undef MDB_CLOTH_FLOAT

        // Vehicles (VehicleComponent): driving inputs (live), settings (changing them rebuilds the vehicle next step) and
        // what the physics world says (last fixed step). Wheel indices start at 1.
        auto vstate = [this](const VehicleRef& v) { return Physics ? Physics->GetVehicleState(v.E.Handle) : VehicleState{}; };
        auto wheelIndex = [](const VehicleState& s, int i) {
            if (i < 1 || i > (int)s.Contact.size()) throw std::runtime_error("vehicle: no wheel " + std::to_string(i));
            return (size_t)(i - 1);
        };
#define MDB_VEH_FLOAT(name, field, lo, hi) \
            name, sol::property([](const VehicleRef& v) { return v.E.Get<VehicleComponent>().field; }, \
                                [](const VehicleRef& v, float x) { v.E.Get<VehicleComponent>().field = std::clamp(x, lo, hi); })
        lua.new_usertype<VehicleRef>("Vehicle", sol::no_constructor,
            MDB_VEH_FLOAT("throttle", Throttle, -1.0f, 1.0f),
            MDB_VEH_FLOAT("steer", Steering, -1.0f, 1.0f),
            MDB_VEH_FLOAT("brake", Brake, 0.0f, 1.0f),
            MDB_VEH_FLOAT("handbrake", Handbrake, 0.0f, 1.0f),
            MDB_VEH_FLOAT("max_steer", MaxSteer, 0.0f, 89.0f),
            MDB_VEH_FLOAT("engine_torque", EngineTorque, 0.0f, 1e7f),
            MDB_VEH_FLOAT("max_rpm", MaxRpm, 1100.0f, 1e5f),
            MDB_VEH_FLOAT("brake_torque", BrakeTorque, 0.0f, 1e7f),
            MDB_VEH_FLOAT("handbrake_torque", HandbrakeTorque, 0.0f, 1e7f),
            MDB_VEH_FLOAT("grip", Grip, 0.0f, 100.0f),
            MDB_VEH_FLOAT("anti_roll", AntiRoll, 0.0f, 1e7f),
            MDB_VEH_FLOAT("max_tilt", MaxTilt, 1.0f, 180.0f),
            MDB_VEH_FLOAT("engine_volume", EngineVolume, 0.0f, 10.0f),
            MDB_VEH_FLOAT("idle_pitch", IdlePitch, 0.05f, 8.0f),
            MDB_VEH_FLOAT("max_pitch", MaxPitch, 0.05f, 8.0f),
            MDB_VEH_FLOAT("skid_volume", SkidVolume, 0.0f, 10.0f),
            "engine_sound", sol::property([](const VehicleRef& v) { return v.E.Get<VehicleComponent>().EngineSound; },
                                          [](const VehicleRef& v, const std::string& s) { v.E.Get<VehicleComponent>().EngineSound = s; }),
            "skid_sound", sol::property([](const VehicleRef& v) { return v.E.Get<VehicleComponent>().SkidSound; },
                                        [](const VehicleRef& v, const std::string& s) { v.E.Get<VehicleComponent>().SkidSound = s; }),
            // what its sounds play at now: engine pitch and volume, the tyres' volume (0 without sounds / not driving)
            "engine_pitch", sol::readonly_property([this](const VehicleRef& v) {
                float p = 0, vol = 0, s = 0; v.E.Get<VehicleComponent>();
                return Audio && Audio->VehicleSound(v.E.Handle, p, vol, s) ? p : 0.0f; }),
            "engine_level", sol::readonly_property([this](const VehicleRef& v) {
                float p = 0, vol = 0, s = 0; v.E.Get<VehicleComponent>();
                return Audio && Audio->VehicleSound(v.E.Handle, p, vol, s) ? vol : 0.0f; }),
            "skid_level", sol::readonly_property([this](const VehicleRef& v) {
                float p = 0, vol = 0, s = 0; v.E.Get<VehicleComponent>();
                return Audio && Audio->VehicleSound(v.E.Handle, p, vol, s) ? s : 0.0f; }),
            // a copy of the wheels ({ position, radius, ... }); assign a list to replace them
            "wheels", sol::property(
                [this](const VehicleRef& v) {
                    sol::table list = Lua->create_table();
                    int n = 1;
                    for (const auto& w : v.E.Get<VehicleComponent>().Wheels) {
                        sol::table t = Lua->create_table();
                        t["position"] = w.Position;
                        t["radius"] = w.Radius;
                        t["width"] = w.Width;
                        t["suspension"] = Lua->create_table_with(1, w.SuspensionMin, 2, w.SuspensionMax);
                        t["frequency"] = w.SuspensionFrequency;
                        t["damping"] = w.SuspensionDamping;
                        t["steer"] = w.Steer;
                        t["drive"] = w.Drive;
                        t["handbrake"] = w.Handbrake;
                        const entt::entity o = w.Visual ? v.E.Owner->FindByID(w.Visual) : entt::null;
                        if (o != entt::null) t["visual"] = MakeEntity(o);
                        list[n++] = t;
                    }
                    return list;
                },
                [](const VehicleRef& v, const sol::table& t) {
                    std::vector<VehicleWheel> wheels;
                    for (size_t i = 1; i <= t.size(); i++) wheels.push_back(WheelFromLua(t.get<sol::table>(i)));
                    v.E.Get<VehicleComponent>().Wheels = std::move(wheels);
                }),
            "active", sol::readonly_property([vstate](const VehicleRef& v) { return vstate(v).Active; }),
            "speed", sol::readonly_property([vstate](const VehicleRef& v) { return vstate(v).Speed; }),
            "rpm", sol::readonly_property([vstate](const VehicleRef& v) { return vstate(v).Rpm; }),
            "gear", sol::readonly_property([vstate](const VehicleRef& v) { return vstate(v).Gear; }),
            "grounded", sol::readonly_property([vstate](const VehicleRef& v) {     // how many wheels touch the ground
                int n = 0;
                for (bool c : vstate(v).Contact) n += c ? 1 : 0;
                return n;
            }),
            "contact", [vstate, wheelIndex](const VehicleRef& v, int i) { const auto s = vstate(v); return (bool)s.Contact[wheelIndex(s, i)]; },
            "suspension", [vstate, wheelIndex](const VehicleRef& v, int i) { const auto s = vstate(v); return s.Suspension[wheelIndex(s, i)]; },
            "ground", [this, vstate, wheelIndex](const VehicleRef& v, int i) -> sol::object {
                const auto s = vstate(v);
                const entt::entity g = s.Ground[wheelIndex(s, i)];
                return g != entt::null ? MakeEntity(g) : sol::make_object(*Lua, sol::lua_nil);
            });
#undef MDB_VEH_FLOAT

        // Reflection probes: the box, its blend, and bake() for a new capture (the scene as it is now; the next frame)
        // Balance (live): balance, balance_limit; read-only balanced, balance_error (m). get_up{ front, back, blend, loop }.
        // e.ragdoll: settings (changes rebuild hitboxes at once; a simulated ragdoll takes them the next time it starts),
        // active (true starts it from the animated pose; false fades back to the animation over blend_out seconds),
        // stop([seconds]), add_impulse(impulse [, bone [, point]]), fit() (parts from the skeleton again), and the
        // read-only weight (1 simulated .. 0 animated), simulated, velocity (m/s, the mean of its parts).
        // Powered (live): motor, motor_frequency, hold, set_strength(bone, s) / strength(bone); read-only held (simulated
        // with hold > 0), pose_error (m: the posture, relative to the root part) / place_error (m: in the world), body_forward / body_up (the
        // entity's +Z / +Y as the root part carries them; nil unless simulated) and heading (the yaw, radians like
        // e.rotation.y, that faces body_forward along the ground, or body_up when forward points up or down)
        lua.new_usertype<RagdollRef>("Ragdoll", sol::no_constructor,
            "active", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Active; },
                [](const RagdollRef& r, bool v) { r.E.Get<RagdollComponent>().Active = v; }),
            "motor", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Motor; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Motor = std::clamp(v, 0.0f, 1.0f); }),
            "motor_frequency", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().MotorFrequency; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().MotorFrequency = std::clamp(v, 0.5f, 30.0f); }),
            "hold", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Hold; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Hold = std::clamp(v, 0.0f, 1.0f); }),
            "balance", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Balance; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Balance = std::clamp(v, 0.0f, 1.0f); }),
            "balance_limit", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().BalanceLimit; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().BalanceLimit = std::max(v, 0.01f); }),
            "buoyancy", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Buoyancy; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Buoyancy = std::max(v, 0.0f); }),
            "balanced", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                float err;
                return Physics && Physics->GetRagdollBalance(r.E.Handle, err);
            }),
            "balance_error", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                float err = 0.0f;
                if (Physics) Physics->GetRagdollBalance(r.E.Handle, err);
                return err;
            }),
            // Stepping (live, with balance): stepping, step_trigger, step_length, step_time, step_height; read-only steps
            // (taken since it was built), step_foot (the bone of the foot in the air, or nil), planted (feet held where
            // steps put them), feet (the foot bones)
            "stepping", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Stepping; },
                [](const RagdollRef& r, bool v) { r.E.Get<RagdollComponent>().Stepping = v; }),
            "step_trigger", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().StepTrigger; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().StepTrigger = std::max(v, 0.005f); }),
            "step_length", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().StepLength; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().StepLength = std::max(v, 0.01f); }),
            "step_time", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().StepTime; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().StepTime = std::max(v, 0.05f); }),
            "step_height", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().StepHeight; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().StepHeight = std::max(v, 0.0f); }),
            "steps", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                PhysicsWorld::RagdollSteps s;
                if (Physics) Physics->GetRagdollSteps(r.E.Handle, s);
                return s.Steps;
            }),
            "step_foot", sol::readonly_property([this](const RagdollRef& r) -> sol::optional<std::string> {
                r.E.Get<RagdollComponent>();
                PhysicsWorld::RagdollSteps s;
                if (Physics && Physics->GetRagdollSteps(r.E.Handle, s) && !s.Foot.empty()) return s.Foot;
                return sol::nullopt;
            }),
            "planted", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                PhysicsWorld::RagdollSteps s;
                return Physics && Physics->GetRagdollSteps(r.E.Handle, s) && s.Planted;
            }),
            "feet", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                PhysicsWorld::RagdollSteps s;
                if (Physics) Physics->GetRagdollSteps(r.E.Handle, s);
                sol::table t = Lua->create_table();
                for (size_t i = 0; i < s.Feet.size(); i++) t[i + 1] = s.Feet[i];
                return t;
            }),
            // Full-body IK (powered ragdolls): reach(bone, point | entity [, { weight = 0..1, chain = "limb" | "body" | n,
            // offset = vec3 (with an entity) }]) keeps bringing that part there (one goal per bone; again replaces it);
            // release([bone]) drops one / all; goals() lists them; part_position(bone) -> where the part's body is and
            // where the drive wants it (nil unless simulated)
            "reach", [](const RagdollRef& r, const std::string& bone, sol::object target, sol::optional<sol::table> opts) {
                auto& rc = r.E.Get<RagdollComponent>();
                bool known = false;
                for (const auto& p : rc.Parts) if (p.Bone == bone) known = true;
                if (!known) {
                    const auto* mr = r.E.Owner->Registry().try_get<MeshRendererComponent>(r.E.Handle);
                    const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                    known = model && model->FindNode(bone) >= 0;
                }
                if (!known) throw std::runtime_error("ragdoll:reach: no bone '" + bone + "'");
                RagdollComponent::Goal g;
                g.Bone = bone;
                if (target.is<ScriptEntity>()) {
                    const ScriptEntity t = target.as<ScriptEntity>();
                    if (!t.Valid() || !t.Has<IDComponent>()) throw std::runtime_error("ragdoll:reach: the entity no longer exists");
                    g.Target = t.Get<IDComponent>().ID;
                }
                else if (target.is<glm::vec3>()) g.Point = target.as<glm::vec3>();
                else throw std::runtime_error("ragdoll:reach: the target is a vec3 or an entity");
                if (opts) {
                    for (const auto& [k, v] : *opts) {
                        const std::string key = k.as<std::string>();
                        if (key == "weight") g.Weight = std::clamp(v.as<float>(), 0.0f, 1.0f);
                        else if (key == "offset" && g.Target != 0) g.Point = v.as<glm::vec3>();
                        else if (key == "chain") {
                            if (v.is<std::string>()) {
                                const std::string c = v.as<std::string>();
                                if (c == "limb") g.Chain = 0;
                                else if (c == "body") g.Chain = -1;
                                else throw std::runtime_error("ragdoll:reach: chain is \"limb\", \"body\" or a number of parts");
                            }
                            else g.Chain = std::max(v.as<int>(), 1);
                        }
                        else throw std::runtime_error("ragdoll:reach: unknown option '" + key + "'");
                    }
                }
                for (auto& old : rc.Goals) if (old.Bone == bone) { old = g; return; }
                rc.Goals.push_back(g);
            },
            "release", [](const RagdollRef& r, sol::optional<std::string> bone) {
                auto& goals = r.E.Get<RagdollComponent>().Goals;
                if (!bone) { goals.clear(); return; }
                goals.erase(std::remove_if(goals.begin(), goals.end(), [&](const auto& g) { return g.Bone == *bone; }), goals.end());
            },
            "goals", [this](const RagdollRef& r) {
                sol::table list = Lua->create_table();
                int i = 1;
                for (const auto& g : r.E.Get<RagdollComponent>().Goals) {
                    sol::table t = Lua->create_table();
                    t["bone"] = g.Bone;
                    t["weight"] = g.Weight;
                    t["chain"] = g.Chain;
                    if (g.Target != 0) {
                        const entt::entity o = r.E.Owner->FindByID(g.Target);
                        if (o != entt::null) t["target"] = MakeEntity(o);
                        t["offset"] = g.Point;
                    }
                    else t["point"] = g.Point;
                    list[i++] = t;
                }
                return list;
            },
            "part_position", [this](const RagdollRef& r, const std::string& bone) -> std::tuple<sol::object, sol::object> {
                r.E.Get<RagdollComponent>();
                glm::vec3 p, t;
                if (!Physics || !Physics->GetRagdollPart(r.E.Handle, bone, p, &t))
                    return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, sol::lua_nil) };
                return { sol::make_object(*Lua, p), sol::make_object(*Lua, t) };
            },
            // get_up{ front = clip or state, back = clip or state, blend = seconds, loop = false }: stop the ragdoll, turn
            // the entity to face the way the body lies (heading), and play the clip for how it lies ("back": its up
            // points down; else "front"; one missing = the other), as a graph state if the animator runs a graph.
            // Returns "front" / "back" (nil when not simulated). The bodies fade into the clip over blend (blend_out).
            "get_up", [this](const RagdollRef& r, sol::optional<sol::table> opts) -> sol::object {
                auto& rc = r.E.Get<RagdollComponent>();
                glm::vec3 f, u;
                if (!Physics || !rc.Active || !Physics->GetRagdollFacing(r.E.Handle, f, u)) return sol::make_object(*Lua, sol::lua_nil);
                const bool back = u.y < 0.0f;
                const glm::vec3 d = std::abs(f.y) < 0.7f ? f : (back ? -u : u);
                std::optional<std::string> front, backClip;
                float blend = rc.BlendOut;
                bool loop = false;
                if (opts) {
                    if (auto v = opts->get<sol::optional<std::string>>("front")) front = *v;
                    if (auto v = opts->get<sol::optional<std::string>>("back")) backClip = *v;
                    blend = std::max(opts->get<sol::optional<float>>("blend").value_or(blend), 0.0f);
                    loop = opts->get<sol::optional<bool>>("loop").value_or(false);
                }
                auto& t = r.E.Get<TransformComponent>();
                if (glm::length(glm::vec2(d.x, d.z)) > 1e-4f) t.Rotation = glm::vec3(0.0f, std::atan2(d.x, d.z), 0.0f);
                rc.BlendOut = blend;
                rc.Active = false;
                const std::optional<std::string> clip = back ? (backClip ? backClip : front) : (front ? front : backClip);
                if (clip && r.E.Has<AnimatorComponent>()) {
                    auto& an = r.E.Get<AnimatorComponent>();
                    if (an.GraphData) {
                        if (!AnimGraphPlayState(an, 0, *clip, blend))
                            throw std::runtime_error("ragdoll:get_up: no state \"" + *clip + "\" in the animation graph");
                    }
                    else {
                        an.BlendTime = blend;
                        an.Clip = *clip;
                        an.Loop = loop;
                        an.Playing = true;
                    }
                }
                return sol::make_object(*Lua, std::string(back ? "back" : "front"));
            },
            "set_strength", [](const RagdollRef& r, const std::string& bone, float s) {
                for (auto& p : r.E.Get<RagdollComponent>().Parts)
                    if (p.Bone == bone) { p.Strength = std::max(s, 0.0f); return; }
                throw std::runtime_error("ragdoll:set_strength: no part on bone '" + bone + "'");
            },
            "strength", [](const RagdollRef& r, const std::string& bone) {
                for (const auto& p : r.E.Get<RagdollComponent>().Parts) if (p.Bone == bone) return p.Strength;
                throw std::runtime_error("ragdoll:strength: no part on bone '" + bone + "'");
            },
            "held", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics && Physics->RagdollHeld(r.E.Handle);
            }),
            "pose_error", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics ? Physics->GetRagdollPoseError(r.E.Handle, false) : 0.0f;
            }),
            "place_error", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics ? Physics->GetRagdollPoseError(r.E.Handle, true) : 0.0f;
            }),
            "body_forward", sol::readonly_property([this](const RagdollRef& r) -> sol::optional<glm::vec3> {
                r.E.Get<RagdollComponent>();
                glm::vec3 f, u;
                if (Physics && Physics->GetRagdollFacing(r.E.Handle, f, u)) return f;
                return sol::nullopt;
            }),
            "body_up", sol::readonly_property([this](const RagdollRef& r) -> sol::optional<glm::vec3> {
                r.E.Get<RagdollComponent>();
                glm::vec3 f, u;
                if (Physics && Physics->GetRagdollFacing(r.E.Handle, f, u)) return u;
                return sol::nullopt;
            }),
            "heading", sol::readonly_property([this](const RagdollRef& r) -> sol::optional<float> {
                r.E.Get<RagdollComponent>();
                glm::vec3 f, u;
                if (!Physics || !Physics->GetRagdollFacing(r.E.Handle, f, u)) return sol::nullopt;
                const glm::vec3 d = std::abs(f.y) < 0.7f ? f : u;
                return std::atan2(d.x, d.z);
            }),
            "hitboxes", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Hitboxes; },
                [](const RagdollRef& r, bool v) { r.E.Get<RagdollComponent>().Hitboxes = v; }),
            "mass", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Mass; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Mass = std::max(v, 0.1f); }),
            "friction", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Friction; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Friction = std::max(v, 0.0f); }),
            "joint_friction", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().JointFriction; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().JointFriction = std::max(v, 0.0f); }),
            "blend_out", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().BlendOut; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().BlendOut = std::max(v, 0.0f); }),
            "parts", sol::property(
                [this](const RagdollRef& r) { return RagdollPartsTable(r.E.Get<RagdollComponent>()); },
                [](const RagdollRef& r, const sol::table& t) { r.E.Get<RagdollComponent>().Parts = RagdollPartsFrom(t); }),
            "weight", sol::readonly_property([](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Weight; }),
            "simulated", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics && Physics->RagdollSimulated(r.E.Handle);
            }),
            "velocity", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics ? Physics->GetRagdollVelocity(r.E.Handle) : glm::vec3(0.0f);
            }),
            "stop", [](const RagdollRef& r, sol::optional<float> seconds) {
                auto& rc = r.E.Get<RagdollComponent>();
                if (seconds) rc.BlendOut = std::max(*seconds, 0.0f);
                rc.Active = false;
            },
            "add_impulse", [this](const RagdollRef& r, const glm::vec3& impulse, sol::optional<std::string> bone, sol::optional<glm::vec3> point) {
                r.E.Get<RagdollComponent>();
                if (Physics) Physics->AddRagdollImpulse(r.E.Handle, impulse, bone.value_or(""), point ? &*point : nullptr);
            },
            "fit", [](const RagdollRef& r) {
                auto& rc = r.E.Get<RagdollComponent>();
                const auto* mr = r.E.Owner->Registry().try_get<MeshRendererComponent>(r.E.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (!model || !model->IsSkinned()) throw std::runtime_error("ragdoll:fit(): the entity needs a skinned model");
                return FitRagdoll(*model, mr->LocalOffset, rc);
            });

        lua.new_usertype<DecalRef>("DecalBox", sol::no_constructor,
            "size", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Size; },
                [](const DecalRef& d, const glm::vec3& v) { d.E.Get<DecalComponent>().Size = glm::max(v, glm::vec3(0.001f)); }),
            "shape", sol::property(
                [](const DecalRef& d) { const auto s = d.E.Get<DecalComponent>().Shape;
                                        return std::string(s == Decal::Shape::Square ? "square" : s == Decal::Shape::Texture ? "texture" : "circle"); },
                [this](const DecalRef& d, const std::string& v) { d.E.Get<DecalComponent>().Shape = LuaDecalShape(v); }),
            "texture", sol::property(
                [this](const DecalRef& d) {
                    const auto& t = d.E.Get<DecalComponent>().Texture;
                    std::string n = t && Resources.TextureName ? Resources.TextureName(t) : std::string();
                    return n.rfind("texture:", 0) == 0 ? n.substr(8) : n;
                },
                [this](const DecalRef& d, const std::string& v) {
                    auto& c = d.E.Get<DecalComponent>();
                    c.Texture = v.empty() ? nullptr : LuaDecalTexture(v);
                    if (c.Texture) c.Shape = Decal::Shape::Texture;
                    else if (c.Shape == Decal::Shape::Texture) c.Shape = Decal::Shape::Square;
                }),
            "color", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Color; },
                [](const DecalRef& d, const glm::vec3& v) { d.E.Get<DecalComponent>().Color = v; }),
            "alpha", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Alpha; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Alpha = std::clamp(v, 0.0f, 1.0f); }),
            "thickness", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Thickness; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Thickness = std::clamp(v, 0.0f, 1.0f); }),
            "fill", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Fill; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Fill = std::clamp(v, 0.0f, 1.0f); }),
            "softness", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Softness; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Softness = std::clamp(v, 0.0f, 1.0f); }),
            "emission", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Emission; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Emission = std::max(v, 0.0f); }),
            "normal_map", sol::property(
                [this](const DecalRef& d) { return DecalNormalName(d.E.Get<DecalComponent>().NormalMap); },
                [this](const DecalRef& d, const std::string& v) { d.E.Get<DecalComponent>().NormalMap = v.empty() ? nullptr : LuaDecalNormal(v); }),
            "normal_strength", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().NormalStrength; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().NormalStrength = std::clamp(v, 0.0f, 4.0f); }),
            "on_glass", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().OnGlass; },
                [](const DecalRef& d, bool v) { d.E.Get<DecalComponent>().OnGlass = v; }),
            "visible", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Visible; },
                [](const DecalRef& d, bool v) { d.E.Get<DecalComponent>().Visible = v; }));
        auto mm = [](const MapMarkerRef& r) -> MapMarkerComponent& { return r.E.Get<MapMarkerComponent>(); };
        lua.new_usertype<MapMarkerRef>("MapMarker", sol::no_constructor,
            "icon", sol::property([mm](const MapMarkerRef& r) { return mm(r).Icon; }, [mm](const MapMarkerRef& r, const std::string& v) { mm(r).Icon = v; }),
            "color", sol::property([mm](const MapMarkerRef& r) { return mm(r).Color; }, [mm](const MapMarkerRef& r, const glm::vec3& v) { mm(r).Color = v; }),
            "label", sol::property([mm](const MapMarkerRef& r) { return mm(r).Label; }, [mm](const MapMarkerRef& r, const std::string& v) { mm(r).Label = v; }),
            "size", sol::property([mm](const MapMarkerRef& r) { return mm(r).Size; }, [mm](const MapMarkerRef& r, float v) { mm(r).Size = std::clamp(v, 0.05f, 20.0f); }),
            "world", sol::property([mm](const MapMarkerRef& r) { return mm(r).World; }, [mm](const MapMarkerRef& r, bool v) { mm(r).World = v; }),
            "map", sol::property([mm](const MapMarkerRef& r) { return mm(r).Map; }, [mm](const MapMarkerRef& r, bool v) { mm(r).Map = v; }),
            "height", sol::property([mm](const MapMarkerRef& r) { return mm(r).Height; }, [mm](const MapMarkerRef& r, float v) { mm(r).Height = v; }),
            "range", sol::property([mm](const MapMarkerRef& r) { return mm(r).Range; }, [mm](const MapMarkerRef& r, float v) { mm(r).Range = std::max(v, 0.0f); }),
            "edge", sol::property([mm](const MapMarkerRef& r) { return mm(r).Edge; }, [mm](const MapMarkerRef& r, bool v) { mm(r).Edge = v; }),
            "visible", sol::property([mm](const MapMarkerRef& r) { return mm(r).Visible; }, [mm](const MapMarkerRef& r, bool v) { mm(r).Visible = v; }));
        lua.new_usertype<NavLinkRef>("NavLink", sol::no_constructor,
            "end_point", sol::property(                       // in the entity's space
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().End; },
                [](const NavLinkRef& n, const glm::vec3& v) { n.E.Get<NavLinkComponent>().End = v; }),
            "to", sol::property(                              // the end in the world
                [](const NavLinkRef& n) { return glm::vec3(n.E.Owner->GetWorldMatrix(n.E.Handle) * glm::vec4(n.E.Get<NavLinkComponent>().End, 1.0f)); },
                [](const NavLinkRef& n, const glm::vec3& v) {
                    n.E.Get<NavLinkComponent>().End = glm::vec3(glm::inverse(n.E.Owner->GetWorldMatrix(n.E.Handle)) * glm::vec4(v, 1.0f)); }),
            "from", sol::readonly_property([](const NavLinkRef& n) { n.E.Get<NavLinkComponent>(); return glm::vec3(n.E.Owner->GetWorldMatrix(n.E.Handle)[3]); }),
            "bidirectional", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Bidirectional; },
                [](const NavLinkRef& n, bool v) { n.E.Get<NavLinkComponent>().Bidirectional = v; }),
            "cost", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Cost; },
                [](const NavLinkRef& n, float v) { n.E.Get<NavLinkComponent>().Cost = std::max(v, 0.0f); }),
            "kind", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Kind; },
                [](const NavLinkRef& n, const std::string& v) { n.E.Get<NavLinkComponent>().Kind = v; }),
            "enabled", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Enabled; },
                [](const NavLinkRef& n, bool v) { n.E.Get<NavLinkComponent>().Enabled = v; }),
            // doors: a closed door stays in paths (walkers wait at it); auto_open = a walker arriving asks it to open
            "door", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Door; },
                [](const NavLinkRef& n, bool v) { n.E.Get<NavLinkComponent>().Door = v; }),
            "auto_open", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().AutoOpen; },
                [](const NavLinkRef& n, bool v) { auto& c = n.E.Get<NavLinkComponent>(); c.AutoOpen = v; if (v) c.Door = true; }),
            "open_delay", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().OpenDelay; },
                [](const NavLinkRef& n, float v) { n.E.Get<NavLinkComponent>().OpenDelay = std::max(v, 0.0f); }),
            "hold_open", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().HoldOpen; },
                [](const NavLinkRef& n, float v) { n.E.Get<NavLinkComponent>().HoldOpen = std::max(v, 0.0f); }),
            "open", sol::readonly_property([](const NavLinkRef& n) -> bool { return n.E.Get<NavLinkComponent>().Enabled; }),
            // walkers waiting at it now (BT move_to agents and request_open callers this frame)
            "waiting", sol::readonly_property([this](const NavLinkRef& n) -> int { n.E.Get<NavLinkComponent>(); auto it = Doors.find(n.E.Handle); return it == Doors.end() ? 0 : it->second.WaitingNow; }),
            // request_open(): as a walker arriving: an auto_open door opens open_delay seconds later; true if it is open now
            "request_open", [this](const NavLinkRef& n) -> bool { n.E.Get<NavLinkComponent>(); DoorWaiting(n.E.Handle); return n.E.Get<NavLinkComponent>().Enabled; });
#define MDB_WATER_FLOAT(name, field, lo, hi) \
            name, sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().field; }, \
                                [](const WaterRef& w, float x) { w.E.Get<WaterComponent>().field = std::clamp(x, lo, hi); })
        lua.new_usertype<WaterRef>("Water", sol::no_constructor,
            "width", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().Size.x; },
                                   [](const WaterRef& w, float v) { w.E.Get<WaterComponent>().Size.x = std::max(v, 0.01f); }),
            "length", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().Size.y; },
                                    [](const WaterRef& w, float v) { w.E.Get<WaterComponent>().Size.y = std::max(v, 0.01f); }),
            MDB_WATER_FLOAT("depth", Depth, 0.01f, 1e4f),
            MDB_WATER_FLOAT("density", Density, 0.0f, 100.0f),
            MDB_WATER_FLOAT("drag", Drag, 0.0f, 100.0f),
            MDB_WATER_FLOAT("angular_drag", AngularDrag, 0.0f, 100.0f),
            "current", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().Current; },
                                     [](const WaterRef& w, const glm::vec3& v) { w.E.Get<WaterComponent>().Current = v; }),
            "follow_material", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().FollowMaterial; },
                                             [](const WaterRef& w, bool v) { w.E.Get<WaterComponent>().FollowMaterial = v; }),
            "wave_direction", sol::property(
                [](const WaterRef& w) { const glm::vec2 d = w.E.Get<WaterComponent>().WaveDirection; return glm::vec3(d.x, 0.0f, d.y); },
                [](const WaterRef& w, const glm::vec3& v) { w.E.Get<WaterComponent>().WaveDirection = { v.x, v.z }; }),
            MDB_WATER_FLOAT("wavelength", Wavelength, 0.01f, 1e4f),
            MDB_WATER_FLOAT("wave_height", WaveHeight, 0.0f, 100.0f),
            MDB_WATER_FLOAT("wave_speed", WaveSpeed, -100.0f, 100.0f),
            MDB_WATER_FLOAT("caustics", Caustics, 0.0f, 10.0f),
            MDB_WATER_FLOAT("caustic_size", CausticSize, 0.05f, 100.0f),
            MDB_WATER_FLOAT("caustic_speed", CausticSpeed, -100.0f, 100.0f),
            "splashes", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().Splashes; },
                                      [](const WaterRef& w, bool v) { w.E.Get<WaterComponent>().Splashes = v; }),
            MDB_WATER_FLOAT("splash_speed", SplashSpeed, 0.0f, 1e3f),
            "splash_sound", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().SplashSound; },
                                          [](const WaterRef& w, const std::string& v) { w.E.Get<WaterComponent>().SplashSound = v; }));
#undef MDB_WATER_FLOAT
        // e.spline: points (the entity's space; a list), closed, count, length (metres, in the world), point(i) /
        // set_point(i, pos) / add_point(pos [, before]) / remove_point(i) (world positions, 1-based; a bad index is an
        // error), local_point(i), sample(d) / tangent(d) (d metres along), closest(pos) = { distance, point, tangent,
        // gap, offset (+ = to the right) }
        auto splineOf = [](const SplineRef& s) -> SplineComponent& {
            if (!s.E.Valid() || !s.E.Has<SplineComponent>()) throw std::runtime_error("spline: the entity has no spline");
            return s.E.Get<SplineComponent>();
        };
        auto splineIndex = [](const SplineComponent& sc, int i, bool end) {
            const int n = (int)sc.Points.size() + (end ? 1 : 0);
            if (i < 1 || i > n) throw std::runtime_error("spline: point " + std::to_string(i) + " out of 1.." + std::to_string(n));
            return (size_t)(i - 1);
        };
        lua.new_usertype<SplineRef>("Spline", sol::no_constructor,
            "points", sol::property(
                [this, splineOf](const SplineRef& s) {
                    sol::table t = Lua->create_table();
                    for (const glm::vec3& p : splineOf(s).Points) t.add(p);
                    return t;
                },
                [splineOf](const SplineRef& s, sol::table t) {
                    std::vector<glm::vec3> pts;
                    for (size_t i = 1; i <= t.size(); i++) {
                        auto p = t.get<sol::optional<glm::vec3>>(i);
                        if (!p) throw std::runtime_error("spline.points: entry " + std::to_string(i) + " is not a vec3");
                        pts.push_back(*p);
                    }
                    splineOf(s).Points = std::move(pts);
                }),
            "closed", sol::property([splineOf](const SplineRef& s) { return splineOf(s).Closed; },
                                    [splineOf](const SplineRef& s, bool v) { splineOf(s).Closed = v; }),
            "count", sol::readonly_property([splineOf](const SplineRef& s) { return (int)splineOf(s).Points.size(); }),
            "length", sol::readonly_property([splineOf](const SplineRef& s) {
                splineOf(s);
                return SplineWorldCurve(*s.E.Owner, s.E.Handle).Length;
            }),
            "point", [splineOf, splineIndex](const SplineRef& s, int i) {
                const SplineComponent& sc = splineOf(s);
                return glm::vec3(s.E.Owner->GetWorldMatrix(s.E.Handle) * glm::vec4(sc.Points[splineIndex(sc, i, false)], 1.0f));
            },
            "local_point", [splineOf, splineIndex](const SplineRef& s, int i) {
                const SplineComponent& sc = splineOf(s);
                return sc.Points[splineIndex(sc, i, false)];
            },
            "set_point", [splineOf, splineIndex](const SplineRef& s, int i, const glm::vec3& p) {
                SplineComponent& sc = splineOf(s);
                sc.Points[splineIndex(sc, i, false)] = glm::vec3(glm::inverse(s.E.Owner->GetWorldMatrix(s.E.Handle)) * glm::vec4(p, 1.0f));
            },
            "add_point", [splineOf, splineIndex](const SplineRef& s, const glm::vec3& p, sol::optional<int> before) {
                SplineComponent& sc = splineOf(s);
                const size_t at = before ? splineIndex(sc, *before, true) : sc.Points.size();
                sc.Points.insert(sc.Points.begin() + at, glm::vec3(glm::inverse(s.E.Owner->GetWorldMatrix(s.E.Handle)) * glm::vec4(p, 1.0f)));
                return (int)at + 1;
            },
            "remove_point", [splineOf, splineIndex](const SplineRef& s, int i) {
                SplineComponent& sc = splineOf(s);
                sc.Points.erase(sc.Points.begin() + splineIndex(sc, i, false));
            },
            "sample", [splineOf](const SplineRef& s, float d) {
                splineOf(s);
                return SplineAt(SplineWorldCurve(*s.E.Owner, s.E.Handle), d).Position;
            },
            "tangent", [splineOf](const SplineRef& s, float d) {
                splineOf(s);
                return SplineAt(SplineWorldCurve(*s.E.Owner, s.E.Handle), d).Tangent;
            },
            "closest", [this, splineOf](const SplineRef& s, const glm::vec3& p) -> sol::object {
                splineOf(s);
                SplineHit h;
                if (!SplineClosest(SplineWorldCurve(*s.E.Owner, s.E.Handle), p, h)) return sol::make_object(*Lua, sol::lua_nil);
                return sol::make_object(*Lua, Lua->create_table_with("distance", h.Distance, "point", h.Point, "tangent", h.Tangent,
                    "gap", h.Gap, "offset", h.Offset));
            });
        // e.road: kind ("road" / "river"), width, lift, conform, step, uv_length, falloff, depth, flow; read-only
        // triangles, vertex_count; vertex(i) (world, 1-based); carve([terrain]) -> height samples changed
        auto roadOf = [](const RoadRef& r) -> RoadComponent& {
            if (!r.E.Valid() || !r.E.Has<RoadComponent>()) throw std::runtime_error("road: the entity has no road");
            return r.E.Get<RoadComponent>();
        };
        auto builtRoad = [roadOf](const RoadRef& r) -> const Mesh* {
            roadOf(r);
            r.E.Owner->UpdateRoads();
            return dynamic_cast<const Mesh*>(roadOf(r).Built.get());
        };
#define MDB_ROAD_FLOAT(name, field, lo, hi) \
            name, sol::property([roadOf](const RoadRef& r) { return roadOf(r).field; }, \
                                [roadOf](const RoadRef& r, float x) { roadOf(r).field = std::clamp(x, lo, hi); })
        lua.new_usertype<RoadRef>("Road", sol::no_constructor,
            "kind", sol::property([roadOf](const RoadRef& r) { return std::string(RoadKindName(roadOf(r).Kind)); },
                [roadOf](const RoadRef& r, const std::string& v) {
                    if (!RoadKindFromName(v, roadOf(r).Kind)) throw std::runtime_error("road.kind: unknown kind '" + v + "' (road, river)");
                }),
            MDB_ROAD_FLOAT("width", Width, 0.01f, 1e4f),
            MDB_ROAD_FLOAT("lift", Lift, -100.0f, 100.0f),
            "conform", sol::property([roadOf](const RoadRef& r) { return roadOf(r).Conform; },
                                     [roadOf](const RoadRef& r, bool v) { roadOf(r).Conform = v; }),
            MDB_ROAD_FLOAT("step", Step, 0.25f, 10.0f),
            MDB_ROAD_FLOAT("uv_length", UVLength, 0.01f, 1e4f),
            MDB_ROAD_FLOAT("falloff", Falloff, 0.0f, 1e3f),
            MDB_ROAD_FLOAT("depth", Depth, 0.01f, 1e3f),
            MDB_ROAD_FLOAT("flow", Flow, -1e3f, 1e3f),
            "triangles", sol::readonly_property([builtRoad](const RoadRef& r) { const Mesh* m = builtRoad(r); return m ? (int)m->TriangleCount() : 0; }),
            "vertex_count", sol::readonly_property([builtRoad](const RoadRef& r) { const Mesh* m = builtRoad(r); return m ? (int)m->Vertices().size() : 0; }),
            "vertex", [builtRoad](const RoadRef& r, int i) {
                const Mesh* m = builtRoad(r);
                const int n = m ? (int)m->Vertices().size() : 0;
                if (i < 1 || i > n) throw std::runtime_error("road.vertex: " + std::to_string(i) + " out of 1.." + std::to_string(n));
                return glm::vec3(r.E.Owner->GetWorldMatrix(r.E.Handle) * glm::vec4(m->Vertices()[i - 1].Position, 1.0f));
            },
            "carve", [roadOf](const RoadRef& r, sol::optional<ScriptEntity> terrain) {
                roadOf(r);
                return CarveTerrain(*r.E.Owner, r.E.Handle, terrain ? terrain->Handle : entt::null);
            });
#undef MDB_ROAD_FLOAT
        // water.at(pos [, above]) = { water, surface, depth, normal } for the water whose column holds pos (up to `above`
        // metres over its surface), else nil; water.height(pos) = the surface height over pos (waves included) or nil
        sol::table waterT = lua.create_named_table("water");
        waterT.set_function("at", [this](const glm::vec3& p, sol::optional<float> above) -> sol::object {
            WaterSample s;
            if (!ActiveScene || !WaterAt(*ActiveScene, p, s, std::max(above.value_or(0.0f), 0.0f))) return sol::make_object(*Lua, sol::lua_nil);
            sol::table t = Lua->create_table();
            t["water"] = MakeEntity(s.Water);
            t["surface"] = s.SurfaceY;
            t["depth"] = s.Depth;
            t["normal"] = s.Normal;
            t["current"] = s.Current;
            return t;
        });
        waterT.set_function("height", [this](const glm::vec3& p) -> sol::optional<float> {
            WaterSample s;
            if (!ActiveScene || !WaterAt(*ActiveScene, p, s, 0.0f, true)) return sol::nullopt;
            return s.SurfaceY;
        });
        // Lip sync (LipSyncComponent): the mouth follows a voice
        auto cuesToLua = [this](const std::shared_ptr<const std::vector<LipSyncCue>>& cues) -> sol::object {
            if (!cues) return sol::make_object(*Lua, sol::lua_nil);
            sol::table t = Lua->create_table();
            int i = 1;
            for (const LipSyncCue& c : *cues)
                t[i++] = Lua->create_table_with("start", c.Start, "end", c.End, "value", std::string(1, c.Viseme));
            return t;
        };
        auto cuesFromLua = [](const sol::table& t) {
            auto cues = std::make_shared<std::vector<LipSyncCue>>();
            for (auto& [k, v] : t) {
                if (!v.is<sol::table>()) throw std::runtime_error("cues: each cue is { start, end, value }");
                sol::table c = v.as<sol::table>();
                LipSyncCue cue;
                cue.Start = c.get<sol::optional<float>>("start").value_or(0.0f);
                cue.End = c.get<sol::optional<float>>("end").value_or(cue.Start);
                const std::string val = c.get<sol::optional<std::string>>("value").value_or("X");
                if (val.size() != 1 || !LipSync::IsViseme(val[0])) throw std::runtime_error("cues: unknown viseme '" + val + "'");
                cue.Viseme = val[0];
                if (cue.End > cue.Start) cues->push_back(cue);
            }
            std::stable_sort(cues->begin(), cues->end(), [](const LipSyncCue& a, const LipSyncCue& b) { return a.Start < b.Start; });
            return cues;
        };
        lua.new_usertype<LipSyncRef>("LipSync", sol::no_constructor,
            "source", sol::property(             // the entity whose Audio Source it follows ("" = its own)
                [](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Source; },
                [](const LipSyncRef& l, const std::string& v) { l.E.Get<LipSyncComponent>().Source = v; }),
            "strength", sol::property(
                [](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Strength; },
                [](const LipSyncRef& l, float v) { l.E.Get<LipSyncComponent>().Strength = std::clamp(v, 0.0f, 4.0f); }),
            "smoothing", sol::property(          // seconds the mouth takes to move to a new shape
                [](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Smoothing; },
                [](const LipSyncRef& l, float v) { l.E.Get<LipSyncComponent>().Smoothing = std::clamp(v, 0.0f, 1.0f); }),
            "auto", sol::property(               // analyse sounds that have no .lipsync.json
                [](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Auto; },
                [](const LipSyncRef& l, bool v) { l.E.Get<LipSyncComponent>().Auto = v; }),
            // the visemes' shapes set here (a copy; assign a whole table: { A = { closed = 1 } }); others use the defaults
            "visemes", sol::property(
                [this](const LipSyncRef& l) {
                    sol::table t = Lua->create_table();
                    for (const auto& v : l.E.Get<LipSyncComponent>().Visemes) {
                        sol::table s = Lua->create_table();
                        for (const auto& [name, w] : v.Shapes) s[name] = w;
                        t[std::string(1, v.Viseme)] = s;
                    }
                    return t;
                },
                [](const LipSyncRef& l, sol::table t) { l.E.Get<LipSyncComponent>().Visemes = LuaVisemes(t); }),
            // the shapes a viseme sets on this model now: { shape = weight } (its own, else the defaults found on the model)
            "shapes", [this](const LipSyncRef& l, const std::string& viseme) {
                if (viseme.size() != 1 || !LipSync::IsViseme(viseme[0])) throw std::runtime_error("shapes: unknown viseme '" + viseme + "'");
                const auto& ls = l.E.Get<LipSyncComponent>();
                sol::table t = Lua->create_table();
                const Model* model = l.E.Has<MeshRendererComponent>() ? dynamic_cast<const Model*>(l.E.Get<MeshRendererComponent>().Geometry.get()) : nullptr;
                if (!model) return t;
                for (const auto& [names, w] : LipShapesOf(ls, viseme[0]))
                    if (const int i = LipShapeTarget(*model, names); i >= 0) t[model->MorphNames()[i]] = w;
                return t;
            },
            "viseme", sol::readonly_property([](const LipSyncRef& l) { return std::string(1, l.E.Get<LipSyncComponent>().Viseme); }),
            "time", sol::readonly_property([](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Time; }),
            "speaking", sol::readonly_property([this](const LipSyncRef& l) {   // a line is being followed
                const auto& ls = l.E.Get<LipSyncComponent>();
                if (ls.Own) return true;
                auto& reg = l.E.Owner->Registry();
                entt::entity src = l.E.Handle;
                if (!ls.Source.empty()) {
                    src = entt::null;
                    for (auto [o, tag] : reg.view<TagComponent>().each()) if (tag.Tag == ls.Source) { src = o; break; }
                }
                float t = 0.0f;
                return src != entt::null && Audio && reg.all_of<AudioSourceComponent>(src) && Audio->SourceTime(src, t);
            }),
            // speak(sound, { volume, bus = "voice" }): play the sound at the entity and move the mouth with it; returns the
            // line's length in seconds (by its cues)
            "speak", [this](const LipSyncRef& l, const std::string& sound, sol::optional<sol::table> opts) {
                float volume = 1.0f;
                AudioBus bus = AudioBus::Voice;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        if (key != "volume" && key != "bus") throw std::runtime_error("speak: unknown key '" + key + "'");
                    }
                    volume = opts->get<sol::optional<float>>("volume").value_or(1.0f);
                    if (auto b = opts->get<sol::optional<std::string>>("bus")) bus = LuaAudioBus(*b);
                }
                auto& ls = l.E.Get<LipSyncComponent>();
                ls.Cues = LipCuesFor(sound, ls.Auto);
                ls.Sound = sound;
                ls.Time = 0.0f;
                ls.Own = true;
                if (Audio) Audio->PlayAt(sound, glm::vec3(l.E.Owner->GetWorldMatrix(l.E.Handle)[3]), volume, 1.0f, bus);
                return ls.Cues && !ls.Cues->empty() ? ls.Cues->back().End : 0.0f;
            },
            // play_cues(cues | "path.lipsync.json"): move the mouth by cues without a sound
            "play_cues", [this, cuesFromLua](const LipSyncRef& l, sol::object cues) {
                auto& ls = l.E.Get<LipSyncComponent>();
                if (cues.is<sol::table>()) ls.Cues = cuesFromLua(cues.as<sol::table>());
                else if (cues.is<std::string>()) {
                    const std::string path = cues.as<std::string>();
                    std::ifstream in(std::filesystem::u8path(Mounts::File(AssetDir, path)), std::ios::binary);
                    if (!in) throw std::runtime_error("play_cues: can't read '" + path + "'");
                    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    auto c = std::make_shared<std::vector<LipSyncCue>>();
                    std::string error;
                    if (!LipSync::ParseCues(text, *c, &error)) throw std::runtime_error("play_cues: " + path + ": " + error);
                    ls.Cues = c;
                }
                else throw std::runtime_error("play_cues: a cue list or a .lipsync.json path");
                ls.Sound.clear();
                ls.Time = 0.0f;
                ls.Own = true;
                return ls.Cues->empty() ? 0.0f : ls.Cues->back().End;
            },
            "stop", [](const LipSyncRef& l) { auto& ls = l.E.Get<LipSyncComponent>(); ls.Own = false; ls.Cues.reset(); ls.Sound.clear(); });
        {
            // Retargeting (Model::RetargetClipsFrom): clips made for another skeleton baked into an entity's model
            sol::table rt = lua.create_named_table("retarget");
            rt.set_function("part", [](const std::string& bone) { return Model::HumanoidPart(bone); });
            auto modelOf = [](const ScriptEntity& e) -> Model* {
                if (!e.Valid() || !e.Has<MeshRendererComponent>()) throw std::runtime_error("retarget: the entity has no mesh");
                Model* m = const_cast<Model*>(dynamic_cast<const Model*>(e.Get<MeshRendererComponent>().Geometry.get()));
                if (!m || !m->IsSkinned()) throw std::runtime_error("retarget: the entity's mesh is not an animated model");
                return m;
            };
            auto options = [](sol::optional<sol::table> opts, const char* fn) {
                Model::RetargetOptions o;
                if (!opts) return o;
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    static const char* known[] = { "map", "auto", "prefix", "only", "fps" };
                    if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                        throw std::runtime_error(std::string(fn) + ": unknown key '" + key + "'");
                }
                if (auto m = opts->get<sol::optional<sol::table>>("map"))
                    for (auto& [s, t] : *m) {
                        if (!s.is<std::string>() || !t.is<std::string>()) throw std::runtime_error(std::string(fn) + ": map entries are source = bone");
                        o.Map.emplace_back(s.as<std::string>(), t.as<std::string>());
                    }
                o.AutoMap = opts->get<sol::optional<bool>>("auto").value_or(true);
                o.Prefix = opts->get<sol::optional<std::string>>("prefix").value_or("");
                if (auto only = opts->get<sol::optional<sol::table>>("only"))
                    for (auto& [k2, v2] : *only) if (v2.is<std::string>()) o.Only.push_back(v2.as<std::string>());
                o.Fps = opts->get<sol::optional<float>>("fps").value_or(o.Fps);
                return o;
            };
            auto reportToLua = [this](const Model::RetargetReport& r) {
                sol::table map = Lua->create_table(), unmapped = Lua->create_table();
                for (const auto& [s, t] : r.Map) map[s] = t;
                for (size_t i = 0; i < r.Unmapped.size(); i++) unmapped[i + 1] = r.Unmapped[i];
                return Lua->create_table_with("map", map, "matched", (int)r.Map.size(), "unmapped", unmapped,
                    "height_ratio", r.HeightRatio, "clips", r.Clips);
            };
            // map(e, file [, { map, auto }]): the bone map without adding clips
            rt.set_function("map", [this, modelOf, options, reportToLua](const ScriptEntity& e, const std::string& file, sol::optional<sol::table> opts) {
                Model* m = modelOf(e);
                Model::RetargetOptions o = options(opts, "retarget.map");
                o.MapOnly = true;
                Model::RetargetReport r;
                std::string error;
                m->RetargetClipsFrom(Mounts::File(AssetDir, file), o, &error, &r);
                if (!error.empty()) throw std::runtime_error("retarget.map: " + file + ": " + error);
                return reportToLua(r);
            });
            // clips(e, file [, { map, auto, prefix, only, fps }]): bake the file's clips into the model (every entity using it
            // gets them); returns how many, and the report
            rt.set_function("clips", [this, modelOf, options, reportToLua](const ScriptEntity& e, const std::string& file, sol::optional<sol::table> opts) {
                Model* m = modelOf(e);
                Model::RetargetReport r;
                std::string error;
                const int n = m->RetargetClipsFrom(Mounts::File(AssetDir, file), options(opts, "retarget.clips"), &error, &r);
                if (!error.empty()) throw std::runtime_error("retarget.clips: " + file + ": " + error);
                return std::make_tuple(n, reportToLua(r));
            });
        }
        {
            sol::table ls = lua.create_named_table("lipsync");
            // cues(sound [, analyze = true]): its .lipsync.json, else (analyze) cues from the sound itself; nil when none
            ls.set_function("cues", [this, cuesToLua](const std::string& sound, sol::optional<bool> analyze) {
                return cuesToLua(LipCuesFor(sound, analyze.value_or(true)));
            });
            // analyze(sound): cues from the sound itself, even when it has a .lipsync.json
            ls.set_function("analyze", [this, cuesToLua](const std::string& sound) { return cuesToLua(LipCuesFor(sound, true, false)); });
            // the viseme at a time in a cue list ("X" outside them)
            ls.set_function("viseme_at", [cuesFromLua](sol::table cues, float t) { return std::string(1, LipSync::VisemeAt(*cuesFromLua(cues), t)); });
            ls.set_function("visemes", [this]() {
                sol::table t = Lua->create_table();
                for (int i = 0; LipSync::kVisemes[i]; i++) t[i + 1] = std::string(1, LipSync::kVisemes[i]);
                return t;
            });
            // the default shapes of a viseme: { "open|jawOpen|...": weight } (alternatives: the first a model has is used)
            ls.set_function("default_shapes", [this](const std::string& viseme) {
                if (viseme.size() != 1 || !LipSync::IsViseme(viseme[0])) throw std::runtime_error("default_shapes: unknown viseme '" + viseme + "'");
                sol::table t = Lua->create_table();
                for (const auto& [names, w] : LipSync::DefaultShapes(viseme[0])) t[names] = w;
                return t;
            });
        }
        // e.perception: the settings (as add_perception), read-only known / heard, awareness(target), forget([target])
        {
            auto pc = [](const PerceptionRef& r) -> PerceptionComponent& { return r.E.Get<PerceptionComponent>(); };
            auto knownTable = [this](const PerceptionRef& r, bool noticedOnly) {
                auto& p = r.E.Get<PerceptionComponent>();
                sol::table out = Lua->create_table();
                int n = 0;
                for (const PerceivedTarget& k : p.Known) {
                    if (noticedOnly && !k.Noticed) continue;
                    const entt::entity te = ActiveScene->FindByID(k.Target);
                    if (te == entt::null) continue;
                    if (noticedOnly) { out[++n] = MakeEntity(te); continue; }
                    out[++n] = Lua->create_table_with("target", MakeEntity(te), "awareness", k.Awareness, "visibility", k.Visibility,
                        "seen", k.Seen, "noticed", k.Noticed, "position", k.Position, "since", p.Clock - k.LastSensed);
                }
                return out;
            };
            lua.new_usertype<PerceptionRef>("Perception", sol::no_constructor,
                "enabled", sol::property([pc](const PerceptionRef& r) { return pc(r).Enabled; }, [pc](const PerceptionRef& r, bool v) { pc(r).Enabled = v; }),
                "team", sol::property([pc](const PerceptionRef& r) { return pc(r).Team; }, [pc](const PerceptionRef& r, const std::string& v) { pc(r).Team = v; }),
                "sight", sol::property([pc](const PerceptionRef& r) { return pc(r).Sight; }, [pc](const PerceptionRef& r, bool v) { pc(r).Sight = v; }),
                "sight_range", sol::property([pc](const PerceptionRef& r) { return pc(r).SightRange; }, [pc](const PerceptionRef& r, float v) { pc(r).SightRange = std::max(v, 0.0f); }),
                "sight_angle", sol::property([pc](const PerceptionRef& r) { return pc(r).SightAngle; }, [pc](const PerceptionRef& r, float v) { pc(r).SightAngle = std::clamp(v, 0.0f, 360.0f); }),
                "near_range", sol::property([pc](const PerceptionRef& r) { return pc(r).NearRange; }, [pc](const PerceptionRef& r, float v) { pc(r).NearRange = std::max(v, 0.0f); }),
                "eye_height", sol::property([pc](const PerceptionRef& r) { return pc(r).EyeHeight; }, [pc](const PerceptionRef& r, float v) { pc(r).EyeHeight = v; }),
                "target_height", sol::property([pc](const PerceptionRef& r) { return pc(r).TargetHeight; }, [pc](const PerceptionRef& r, float v) { pc(r).TargetHeight = std::max(v, 0.0f); }),
                "notice", sol::property([pc](const PerceptionRef& r) { return pc(r).Notice; }, [pc](const PerceptionRef& r, float v) { pc(r).Notice = std::max(v, 0.01f); }),
                "hearing", sol::property([pc](const PerceptionRef& r) { return pc(r).Hearing; }, [pc](const PerceptionRef& r, bool v) { pc(r).Hearing = v; }),
                "hearing_scale", sol::property([pc](const PerceptionRef& r) { return pc(r).HearingScale; }, [pc](const PerceptionRef& r, float v) { pc(r).HearingScale = std::max(v, 0.0f); }),
                "memory", sol::property([pc](const PerceptionRef& r) { return pc(r).Memory; }, [pc](const PerceptionRef& r, float v) { pc(r).Memory = std::max(v, 0.0f); }),
                // { { target, awareness, visibility, seen, noticed, position, since } } (since: seconds since last seen or heard)
                "known", sol::readonly_property([knownTable](const PerceptionRef& r) { return knownTable(r, false); }),
                "noticed", sol::readonly_property([knownTable](const PerceptionRef& r) { return knownTable(r, true); }),   // entities
                // the last noise heard: { position, since, count } or nil
                "heard", sol::readonly_property([this](const PerceptionRef& r) -> sol::object {
                    const auto& p = r.E.Get<PerceptionComponent>();
                    if (p.HeardTime < 0.0f) return sol::make_object(*Lua, sol::lua_nil);
                    return sol::make_object(*Lua, Lua->create_table_with("position", p.HeardPosition, "since", p.Clock - p.HeardTime, "count", p.Heard));
                }),
                "awareness", [](const PerceptionRef& r, const ScriptEntity& t) -> float {
                    const auto* id = t.Valid() ? t.Owner->Registry().try_get<IDComponent>(t.Handle) : nullptr;
                    if (!id) return 0.0f;
                    for (const PerceivedTarget& k : r.E.Get<PerceptionComponent>().Known) if (k.Target == id->ID) return k.Awareness;
                    return 0.0f;
                },
                "forget", [](const PerceptionRef& r, sol::optional<ScriptEntity> t) {
                    auto& known = r.E.Get<PerceptionComponent>().Known;
                    if (!t) { known.clear(); return; }
                    const auto* id = t->Valid() ? t->Owner->Registry().try_get<IDComponent>(t->Handle) : nullptr;
                    if (id) known.erase(std::remove_if(known.begin(), known.end(), [&](const PerceivedTarget& k) { return k.Target == id->ID; }), known.end());
                });
        }
        lua.new_usertype<ReverbZoneRef>("ReverbZone", sol::no_constructor,
            "size", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().Size; },
                [](const ReverbZoneRef& z, const glm::vec3& v) { z.E.Get<ReverbZoneComponent>().Size = glm::max(v, glm::vec3(0.01f)); }),
            "blend_distance", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().BlendDistance; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().BlendDistance = std::max(v, 0.0f); }),
            "wet", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().Wet; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().Wet = std::clamp(v, 0.0f, 1.0f); }),
            "room", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().Room; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().Room = std::clamp(v, 0.0f, 1.0f); }),
            "damping", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().Damping; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().Damping = std::clamp(v, 0.0f, 1.0f); }),
            "echo_wet", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().EchoWet; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().EchoWet = std::clamp(v, 0.0f, 1.0f); }),
            "echo_delay", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().EchoDelay; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().EchoDelay = std::clamp(v, 0.01f, 2.0f); }),
            "echo_decay", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().EchoDecay; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().EchoDecay = std::clamp(v, 0.0f, 0.95f); }));
        lua.new_usertype<ProbeRef>("ReflectionProbe", sol::no_constructor,
            "size", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Size; },
                [](const ProbeRef& p, const glm::vec3& v) { p.E.Get<ReflectionProbeComponent>().Size = glm::max(v, glm::vec3(0.01f)); }),
            "blend_distance", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().BlendDistance; },
                [](const ProbeRef& p, float v) { p.E.Get<ReflectionProbeComponent>().BlendDistance = std::max(v, 0.0f); }),
            "box_projection", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().BoxProjection; },
                [](const ProbeRef& p, bool v) { p.E.Get<ReflectionProbeComponent>().BoxProjection = v; }),
            "intensity", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Intensity; },
                [](const ProbeRef& p, float v) { p.E.Get<ReflectionProbeComponent>().Intensity = std::max(v, 0.0f); }),
            "diffuse", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Diffuse; },
                [](const ProbeRef& p, bool v) { p.E.Get<ReflectionProbeComponent>().Diffuse = v; }),
            // realtime: captured again and again while running (faces_per_frame 1..6 a frame, interval seconds apart)
            "realtime", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Realtime; },
                [](const ProbeRef& p, bool v) { p.E.Get<ReflectionProbeComponent>().Realtime = v; }),
            "faces_per_frame", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().FacesPerFrame; },
                [](const ProbeRef& p, int v) { p.E.Get<ReflectionProbeComponent>().FacesPerFrame = std::clamp(v, 1, 6); }),
            "interval", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Interval; },
                [](const ProbeRef& p, float v) { p.E.Get<ReflectionProbeComponent>().Interval = std::max(v, 0.0f); }),
            "updates", sol::readonly_property([](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Updates; }),   // realtime captures done
            "bake", [](const ProbeRef& p) { p.E.Get<ReflectionProbeComponent>().BakeRequest++; });
        lua.new_usertype<LightVolumeRef>("LightProbeVolume", sol::no_constructor,
            "size", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Size; },
                [](const LightVolumeRef& p, const glm::vec3& v) { p.E.Get<LightProbeVolumeComponent>().Size = glm::max(v, glm::vec3(0.1f)); }),
            "spacing", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Spacing; },
                [](const LightVolumeRef& p, float v) { p.E.Get<LightProbeVolumeComponent>().Spacing = std::max(v, 0.1f); }),
            "blend_distance", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().BlendDistance; },
                [](const LightVolumeRef& p, float v) { p.E.Get<LightProbeVolumeComponent>().BlendDistance = std::max(v, 0.0f); }),
            "intensity", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Intensity; },
                [](const LightVolumeRef& p, float v) { p.E.Get<LightProbeVolumeComponent>().Intensity = std::max(v, 0.0f); }),
            "points", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Points; }),
            "baked", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Done; }),
            "ready", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Ready; }),
            "baking", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Baking; }),
            "validity", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Validity; },
                [](const LightVolumeRef& p, float v) { p.E.Get<LightProbeVolumeComponent>().Validity = std::clamp(v, 0.0f, 1.0f); }),
            "ignore_moving", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().IgnoreMoving; },
                [](const LightVolumeRef& p, bool v) { p.E.Get<LightProbeVolumeComponent>().IgnoreMoving = v; }),
            "invalid", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Invalid; }),
            // the baked light at a world point for a surface facing `normal` (default up), as lit.frag reads it; nil
            // outside the box or before a bake. inside(pos): is the grid point nearest pos inside geometry?
            "sample", [](const LightVolumeRef& p, const glm::vec3& pos, sol::optional<glm::vec3> normal) -> sol::optional<glm::vec3> {
                const auto& c = p.E.Get<LightProbeVolumeComponent>();
                glm::vec3 out;
                if (!c.Data || !LightProbeVolumes::Sample(*c.Data, pos, normal.value_or(glm::vec3(0.0f, 1.0f, 0.0f)), out)) return sol::nullopt;
                return out;
            },
            "inside", [](const LightVolumeRef& p, const glm::vec3& pos) -> sol::optional<bool> {
                const auto& c = p.E.Get<LightProbeVolumeComponent>();
                if (!c.Data || c.Data->Invalid.empty()) return sol::nullopt;
                const LightVolumeData& d = *c.Data;
                const glm::vec3 lp = glm::vec3(glm::inverse(d.World) * glm::vec4(pos, 1.0f));
                const glm::vec3 n((float)d.Nx, (float)d.Ny, (float)d.Nz);
                const glm::ivec3 g = glm::ivec3(glm::round(glm::clamp((lp + d.Half) / (2.0f * d.Half), 0.0f, 1.0f) * (n - 1.0f)));
                return d.Invalid[g.x + d.Nx * (g.y + d.Ny * g.z)] != 0;
            },
            "bake", [](const LightVolumeRef& p) { p.E.Get<LightProbeVolumeComponent>().BakeRequest++; });

        // ---- input (sampled once per frame, so pressed/released are exact frame edges)
        sol::table input = lua.create_named_table("input");
        auto keyIndex = [](int key) {
            if (key < kKeyFirst || key >= kKeyCount) throw std::runtime_error("invalid key code " + std::to_string(key));
            return key;
        };
        auto mouseIndex = [](int b) {
            if (b < 0 || b >= kMouseCount) throw std::runtime_error("invalid mouse button " + std::to_string(b));
            return b;
        };
        input.set_function("key_down", [this, keyIndex](int k) { return KeyNow[keyIndex(k)]; });
        input.set_function("key_pressed", [this, keyIndex](int k) { int i = keyIndex(k); return KeyNow[i] && !KeyPrev[i]; });
        input.set_function("key_released", [this, keyIndex](int k) { int i = keyIndex(k); return !KeyNow[i] && KeyPrev[i]; });
        input.set_function("mouse_down", [this, mouseIndex](int b) { return MouseNow[mouseIndex(b)]; });
        input.set_function("mouse_pressed", [this, mouseIndex](int b) { int i = mouseIndex(b); return MouseNow[i] && !MousePrev[i]; });
        input.set_function("mouse_position", []() { auto [x, y] = Input::GetMousePosition(); return std::make_tuple(x, y); });
        input.set_function("mouse_released", [this, mouseIndex](int b) { int i = mouseIndex(b); return !MouseNow[i] && MousePrev[i]; });
        input.set_function("wheel", [this]() { return PtrInside ? PtrWheel : 0.0f; });   // this frame's mouse wheel over the view (notches, + = away)
        // Mouse look: hide and hold the cursor (while the app allows it), and read how far the mouse moved this frame
        input.set_function("lock_mouse", [this](bool on) { MouseLockWanted = on; ApplyMouseLock(); });
        input.set_function("mouse_locked", [this]() { return MouseLockApplied; });
        input.set_function("mouse_delta", [this]() { return std::make_tuple(MouseDX, MouseDY); });
        input.set_function("simulate_mouse_delta", [this](sol::optional<float> dx, sol::optional<float> dy) {
            SimMouse = dx.has_value();                     // no arguments: the real mouse again
            SimMouseDX = dx.value_or(0.0f);
            SimMouseDY = dy.value_or(0.0f);
        });

        // Actions (Assets/Data/input.json): an unknown name is a script error, so typos show at once
        auto action = [this](const std::string& name) -> const InputAction& {
            if (const InputAction* a = Actions.Find(name)) return *a;
            if (!Actions.HasFile())
                throw std::runtime_error("unknown input action '" + name + "': the project has no Assets/" + InputMap::kPath);
            throw std::runtime_error("unknown input action '" + name + "' (" + InputMap::kPath + " has: " + Actions.Names() + ")");
        };
        input.set_function("action", [action](const std::string& n) { return action(n).Down; });
        input.set_function("pressed", [action](const std::string& n) { const auto& a = action(n); return a.Down && !a.WasDown; });
        input.set_function("released", [action](const std::string& n) { const auto& a = action(n); return !a.Down && a.WasDown; });
        input.set_function("value", [action](const std::string& n) {
            const auto& a = action(n);
            return a.Type == InputActionType::Vector ? a.Strength : a.X;
        });
        input.set_function("vector", [action](const std::string& n) { const auto& a = action(n); return std::make_tuple(a.X, a.Y); });
        input.set_function("actions", [this](sol::this_state ts) {
            sol::state_view lv(ts);
            sol::table t = lv.create_table();
            int i = 1;
            for (const auto& a : Actions.Actions()) t[i++] = a.Name;
            return t;
        });
        input.set_function("action_type", [action](const std::string& n) { return std::string(InputActionTypeName(action(n).Type)); });
        auto bindingsTable = [](const InputAction& a, sol::this_state ts) {
            sol::state_view lv(ts);
            auto list = [&](int slot) {
                sol::table t = lv.create_table();
                int i = 1;
                for (const auto& s : a.Slots[slot]) t[i++] = InputSourceName(s);
                return t;
            };
            if (a.Type == InputActionType::Button) return list(0);
            sol::table t = lv.create_table();
            if (a.Type == InputActionType::Axis) { t["positive"] = list(0); t["negative"] = list(1); }
            else { t["up"] = list(0); t["down"] = list(1); t["left"] = list(2); t["right"] = list(3); }
            return t;
        };
        input.set_function("bindings", [action, bindingsTable](const std::string& n, sol::this_state ts) { return bindingsTable(action(n), ts); });
        input.set_function("device", [this]() { return LastDevice; });

        // The player's bindings (overrides on top of input.json; the Game saves them in its settings file)
        input.set_function("label", [action](const std::string& n) { return action(n).DisplayLabel(); });
        input.set_function("rebindable", [action](const std::string& n) { return action(n).Rebind; });
        input.set_function("default_bindings", [this, action, bindingsTable](const std::string& n, sol::this_state ts) {
            action(n);
            const InputAction* a = BaseActions.Find(n);
            return bindingsTable(a ? *a : action(n), ts);
        });
        input.set_function("set_bindings", [this, action](const std::string& n, sol::table t) {
            const InputAction& a = action(n);
            auto toList = [&](const sol::table& list, const std::string& slot) {
                nlohmann::json out = nlohmann::json::array();
                for (size_t i = 1; i <= list.size(); i++) {
                    sol::optional<std::string> s = list[i];
                    InputSource src;
                    if (!s || !ParseInputSource(*s, src))
                        throw std::runtime_error("set_bindings('" + n + "'): " + slot + "[" + std::to_string(i) + "] is not a binding like \"key:Space\" or \"pad:A\"");
                    out.push_back(*s);
                }
                return out;
            };
            // Everything is checked before anything changes
            nlohmann::json slots = nlohmann::json::object();
            if (a.Type == InputActionType::Button) slots["bindings"] = toList(t, "bindings");
            else {
                for (auto& [k, v] : t) {
                    if (!k.is<std::string>() || InputSlotFromKey(a.Type, k.as<std::string>()) < 0)
                        throw std::runtime_error("set_bindings('" + n + "'): a " + InputActionTypeName(a.Type) + " action has no slot " +
                            (k.is<std::string>() ? "'" + k.as<std::string>() + "'" : std::string("of that key")));
                    if (!v.is<sol::table>())
                        throw std::runtime_error("set_bindings('" + n + "'): " + k.as<std::string>() + " must be a list");
                }
                for (int s = 0; s < InputSlotCount(a.Type); s++) {
                    const char* key = InputSlotKey(a.Type, s);
                    sol::optional<sol::table> list = t[key];
                    if (list) slots[key] = toList(*list, key);
                }
            }
            nlohmann::json& entry = InputOverrides[n];
            if (!entry.is_object()) entry = nlohmann::json::object();
            for (auto& [k, v] : slots.items()) entry[k] = v;
            ApplyInputOverrides();
        });
        input.set_function("reset_bindings", [this, action](sol::optional<std::string> n) {
            if (n) { action(*n); InputOverrides.erase(*n); }
            else InputOverrides = nlohmann::json::object();
            ApplyInputOverrides();
        });

        // The gamepad itself (the active one; dead zones applied). Buttons and axes by name: A B X Y LB RB Back
        // Start Guide LS RS DPadUp DPadRight DPadDown DPadLeft; LeftX LeftY RightX RightY (Y up) LT RT (0..1)
        auto padButton = [](const std::string& n) {
            const int b = PadButtonFromName(n);
            if (b < 0) throw std::runtime_error("unknown gamepad button '" + n + "' (A B X Y LB RB Back Start Guide LS RS DPadUp DPadRight DPadDown DPadLeft)");
            return b;
        };
        input.set_function("gamepad", [this]() {
            return std::make_tuple(PadNow.Connected, PadNow.Connected ? sol::make_object(*Lua, PadNow.Name) : sol::make_object(*Lua, sol::lua_nil));
        });
        input.set_function("pad_down", [this, padButton](const std::string& n) { return PadNow.Buttons[padButton(n)]; });
        input.set_function("pad_pressed", [this, padButton](const std::string& n) { const int b = padButton(n); return PadNow.Buttons[b] && !PadPrev.Buttons[b]; });
        input.set_function("pad_released", [this, padButton](const std::string& n) { const int b = padButton(n); return !PadNow.Buttons[b] && PadPrev.Buttons[b]; });
        input.set_function("pad_axis", [this](const std::string& n) {
            const int a = PadAxisFromName(n);
            if (a < 0) throw std::runtime_error("unknown gamepad axis '" + n + "' (LeftX LeftY RightX RightY LT RT)");
            return PadNow.Axes[a];
        });

        // Tests: hold a key / replace the gamepad until changed (both seen from the next frame). simulate_gamepad
        // takes button names = true and axis names = values before dead zones (stick Y up, triggers 0..1); nil
        // gives the real pad back
        input.set_function("simulate_key", [this, keyIndex](int k, bool down) { SimKeys[keyIndex(k)] = down; });
        // Rumble on the active gamepad (Core/Rumble): input.rumble(strength, seconds) both motors, or
        // input.rumble{ low, high, seconds }; returns an id for stop_rumble (nil = all). Stopped when Play stops.
        input.set_function("rumble", [](sol::object a, sol::optional<float> secs) -> int {
            if (a.is<sol::table>()) {
                const sol::table t = a.as<sol::table>();
                for (const auto& [k, v] : t) {
                    const std::string key = k.as<std::string>();
                    if (key != "low" && key != "high" && key != "seconds")
                        throw std::runtime_error("input.rumble: unknown key '" + key + "' (low, high, seconds)");
                }
                return Rumble::Play(t.get<sol::optional<float>>("low").value_or(0.0f), t.get<sol::optional<float>>("high").value_or(0.0f),
                                    t.get<sol::optional<float>>("seconds").value_or(0.2f));
            }
            if (!a.is<float>()) throw std::runtime_error("input.rumble(strength, seconds) or input.rumble{ low, high, seconds }");
            const float s = a.as<float>();
            return Rumble::Play(s, s, secs.value_or(0.2f));
        });
        input.set_function("stop_rumble", [](sol::optional<int> id) { Rumble::Stop(id.value_or(0)); });
        input.set_function("rumbling", []() { float l, h; Rumble::Current(l, h); return std::make_tuple(l, h); });   // the motors now
        input.set_function("rumble_enabled", [](sol::optional<bool> on) { if (on) Rumble::SetEnabled(*on); return Rumble::Enabled(); });
        input.set_function("can_rumble", []() { return Rumble::Supported(); });
        input.set_function("simulate_gamepad", [this](sol::optional<sol::table> t) {
            if (!t) { SimPad = false; return; }
            GamepadState p;
            p.Connected = t->get<sol::optional<bool>>("connected").value_or(true);
            p.Id = 0;
            p.Name = t->get<sol::optional<std::string>>("name").value_or("Simulated gamepad");
            for (int b = 0; b < Pad::ButtonCount; b++) p.Buttons[b] = t->get<sol::optional<bool>>(PadButtonName(b)).value_or(false);
            for (int a = 0; a < Pad::AxisCount; a++) p.Axes[a] = t->get<sol::optional<float>>(PadAxisName(a)).value_or(0.0f);
            SimPad = true;
            SimPadState = p;
        });

        sol::table key = lua.create_named_table("Key",
            "Space", 32, "Enter", 257, "Escape", 256, "Tab", 258, "Backspace", 259, "Delete", 261,
            "Right", 262, "Left", 263, "Down", 264, "Up", 265,
            "LeftShift", 340, "LeftCtrl", 341, "LeftAlt", 342, "RightShift", 344, "RightCtrl", 345);
        for (char c = 'A'; c <= 'Z'; c++) key[std::string(1, c)] = (int)c;
        for (int i = 0; i <= 9; i++)      key["Num" + std::to_string(i)] = 48 + i;
        for (int i = 1; i <= 12; i++)     key["F" + std::to_string(i)] = 289 + i;
        lua.create_named_table("Mouse", "Left", Mouse::Left, "Right", Mouse::Right, "Middle", Mouse::Middle);

        BindNavigation();                // nav.* and scene.screen_ray / pick
        BindNavMesh();                   // navmesh.*

        // ---- shared: one table every script sees (globals are per entity), for game-wide state
        lua["shared"] = lua.create_table();
        lua["game"] = lua.create_table();          // saved with the game, kept across level changes
        BindSaves();
        BindNet();

        // ---- logging: log(...) and print(...) both go to the game log, args joined with spaces
        lua.set_function("__engine_log", [](const std::string& s) { LOG_INFO("[lua] {}", s); });
        lua.script(R"(
            function log(...)
                local parts = {}
                for i = 1, select('#', ...) do parts[i] = tostring((select(i, ...))) end
                __engine_log(table.concat(parts, ' '))
            end
            print = log
        )");
    }

    // ---------------------------------------------------------------- navigation and picking
    bool ScriptEngine::Impl::EnsureNav() {
        if (!Nav || !Physics) return false;
        if (!Nav->IsBaked()) {
            if (NavTried) return false;          // a lazy bake failed already: nav.bake() tries again
            NavTried = true;
            if (!Nav->Bake(*Physics, NavConfig)) return false;
        }
        SyncNavLinks();
        return true;
    }

    void ScriptEngine::Impl::GatherNavLinks(std::vector<NavLinkDef>& links, uint64_t& h) {
        links.clear();
        h = 1469598103934665603ull;
        auto mix = [&](const void* p, size_t n) {
            const uint8_t* b = (const uint8_t*)p;
            for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
        };
        for (auto [e, link] : ActiveScene->Registry().view<NavLinkComponent>().each()) {
            if (!link.Enabled && !link.Door) continue;       // a closed door stays (walkers wait at it)
            const glm::mat4 w = ActiveScene->GetWorldMatrix(e);
            NavLinkDef d;
            d.A = glm::vec3(w[3]);
            d.B = glm::vec3(w * glm::vec4(link.End, 1.0f));
            d.Both = link.Bidirectional;
            d.Cost = link.Cost;
            d.Kind = link.Kind;
            d.Entity = (uint32_t)entt::to_integral(e);
            d.Open = link.Enabled;
            mix(&d.A, sizeof d.A); mix(&d.B, sizeof d.B); mix(&d.Both, 1); mix(&d.Cost, 4); mix(&d.Entity, 4); mix(&d.Open, 1);
            mix(d.Kind.data(), d.Kind.size());
            links.push_back(std::move(d));
        }
    }

    void ScriptEngine::Impl::SyncNavLinks() {
        std::vector<NavLinkDef> links;
        uint64_t h = 0;
        GatherNavLinks(links, h);
        if (h != Nav->LinksHash()) Nav->SetLinks(std::move(links), h);
    }

    bool ScriptEngine::Impl::EnsureNavMesh() {
        if (!NavM || !Physics) return false;
        std::vector<NavLinkDef> links;
        uint64_t h = 0;
        GatherNavLinks(links, h);
        if (!NavM->IsBaked()) {
            if (MeshTried) return false;         // a lazy bake failed already: navmesh.bake() tries again
            MeshTried = true;
            NavM->SetLinks(Physics, std::move(links), h);   // (before the bake: the tiles take them in)
            return NavM->Bake(*Physics, MeshConfig);
        }
        if (h != NavM->LinksHash()) NavM->SetLinks(Physics, std::move(links), h);
        return true;
    }

    void ScriptEngine::Impl::DoorWaiting(entt::entity link) {
        auto* c = ActiveScene->Registry().try_get<NavLinkComponent>(link);
        if (!c) return;
        DoorState& d = Doors[link];
        d.Waiting++;
        d.LastUse = NavClock;
        if (c->Door && c->AutoOpen && !c->Enabled && d.AskedAt < 0.0f) d.AskedAt = NavClock;
    }

    void ScriptEngine::Impl::DoorUsed(entt::entity link) {
        if (!ActiveScene->Registry().all_of<NavLinkComponent>(link)) return;
        Doors[link].LastUse = NavClock;
    }

    void ScriptEngine::Impl::UpdateDoors(float dt) {
        NavClock += dt;
        auto& reg = ActiveScene->Registry();
        for (auto it = Doors.begin(); it != Doors.end();)          // links gone
            if (!reg.valid(it->first) || !reg.all_of<NavLinkComponent>(it->first)) it = Doors.erase(it); else ++it;
        for (auto [e, c] : reg.view<NavLinkComponent>().each()) {
            if (!c.Door && !Doors.count(e)) continue;
            DoorState& d = Doors[e];
            bool byItself = false;
            if (c.Door && c.AutoOpen && !c.Enabled && d.AskedAt >= 0.0f && NavClock >= d.AskedAt + c.OpenDelay) {
                c.Enabled = true;
                d.AutoOpened = true;
                d.LastUse = NavClock;
                byItself = true;
            }
            if (c.Enabled) d.AskedAt = -1.0f;
            if (c.Enabled && d.AutoOpened && d.Waiting == 0 && NavClock > d.LastUse + c.HoldOpen) { c.Enabled = false; byItself = true; }
            if (!c.Enabled) d.AutoOpened = false;
            if (d.Seen && c.Enabled != d.WasOpen)                   // whoever changed it (this, a script, the editor)
                Events.push_back({ c.Enabled ? "nav_link_opened" : "nav_link_closed",
                                   sol::make_object(*Lua, Lua->create_table_with("link", MakeEntity(e), "auto", byItself, "kind", c.Kind)) });
            d.Seen = true;
            d.WasOpen = c.Enabled;
            d.WaitingNow = d.Waiting;
            d.Waiting = 0;
        }
    }

    bool ScriptEngine::Impl::UnitAvoidance(const sol::table& t, std::vector<int>& cells, float& cost) {
        const sol::object avoid = t["avoid_units"];
        const bool block = t.get<sol::optional<bool>>("block_units").value_or(false);
        if (!block && (!avoid.valid() || avoid == sol::lua_nil || (avoid.is<bool>() && !avoid.as<bool>()))) return false;
        cost = block ? 0.0f : (avoid.is<bool>() ? 4.0f : avoid.as<float>());
        if (!block && cost <= 0.0f) return false;
        entt::entity self = entt::null;
        if (auto s = t.get<sol::optional<ScriptEntity>>("self"); s && s->Valid()) self = s->Handle;
        UnitCells(self, t["units"], std::max(t.get<sol::optional<float>>("unit_radius").value_or(0.4f), 0.0f), cells);
        std::sort(cells.begin(), cells.end());
        cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
        return true;
    }

    void ScriptEngine::Impl::UnitCells(entt::entity self, const sol::object& list, float radius, std::vector<int>& out) {
        auto& reg = ActiveScene->Registry();
        auto inSelf = [&](entt::entity e) {
            for (entt::entity p = e; p != entt::null; p = ActiveScene->GetParent(p))
                if (p == self) return true;
            return false;
        };
        auto add = [&](const glm::vec3& p, float r) { Nav->CellsNear(p, r, out); };
        if (list.valid() && list.get_type() == sol::type::table) {    // the caller's own units
            for (auto& [k, v] : list.as<sol::table>()) {
                if (v.is<glm::vec3>()) add(v.as<glm::vec3>(), radius);
                else if (v.is<ScriptEntity>()) {
                    const ScriptEntity& u = v.as<ScriptEntity&>();
                    if (u.Valid() && !inSelf(u.Handle)) add(glm::vec3(ActiveScene->GetWorldMatrix(u.Handle)[3]), radius);
                }
                else throw std::runtime_error("nav: units must be entities or vec3 points");
            }
            return;
        }
        std::vector<entt::entity> seen;
        for (auto [e, c] : reg.view<CharacterControllerComponent>().each()) {
            if (inSelf(e)) continue;
            const glm::mat4 w = ActiveScene->GetWorldMatrix(e);
            add(glm::vec3(w[3]), std::max(c.Radius * glm::length(glm::vec3(w[0])), radius));
            seen.push_back(e);
        }
        for (auto [e, n] : reg.view<NpcComponent>().each()) {
            if (n.Dead || inSelf(e) || std::find(seen.begin(), seen.end(), e) != seen.end()) continue;
            add(glm::vec3(ActiveScene->GetWorldMatrix(e)[3]), radius);
            seen.push_back(e);
        }
        for (auto& [id, r] : NavUnits) {
            const entt::entity e = (entt::entity)id;
            if (!reg.valid(e) || inSelf(e) || std::find(seen.begin(), seen.end(), e) != seen.end()) continue;
            add(glm::vec3(ActiveScene->GetWorldMatrix(e)[3]), r > 0.0f ? r : radius);
        }
    }

    // A ray from the game camera (the primary CameraComponent, as GameSession::UpdateGameCamera picks it)
    // through the point x, y (0..1 of the view, top left origin)
    bool ScriptEngine::Impl::ScreenRay(float x, float y, glm::vec3& origin, glm::vec3& dir) const {
        auto& reg = ActiveScene->Registry();
        entt::entity chosen = entt::null;
        for (auto [e, c] : reg.view<CameraComponent>().each()) {
            if (chosen == entt::null) chosen = e;
            if (c.Primary) { chosen = e; break; }
        }
        if (chosen == entt::null) return false;
        glm::vec3 p, scale;
        glm::quat q;
        Scene::Decompose(ActiveScene->GetWorldMatrix(chosen), p, q, scale);
        const float t = std::tan(glm::radians(reg.get<CameraComponent>(chosen).FOV) * 0.5f);
        origin = p;
        dir = glm::normalize(q * glm::vec3((2.0f * x - 1.0f) * t * ViewAspect, (1.0f - 2.0f * y) * t, -1.0f));
        return true;
    }

    // navmesh.*: the navigation mesh (Navigation/NavMesh), beside the grid's nav.*
    void ScriptEngine::Impl::BindNavMesh() {
        sol::state& lua = *Lua;
        sol::table nm = lua.create_named_table("navmesh");
        auto nil = [this]() { return sol::make_object(*Lua, sol::lua_nil); };
        auto settingsTable = [this](const NavMeshSettings& s) {
            sol::table t = Lua->create_table();
            t["cell_size"] = s.CellSize; t["cell_height"] = s.CellHeight;
            t["agent_radius"] = s.AgentRadius; t["agent_height"] = s.AgentHeight;
            t["max_climb"] = s.MaxClimb; t["max_slope"] = s.MaxSlope; t["tile_size"] = s.TileSize;
            t["min_region"] = s.MinRegion; t["merge_region"] = s.MergeRegion;
            t["max_edge_length"] = s.MaxEdgeLength; t["max_edge_error"] = s.MaxEdgeError;
            t["detail_distance"] = s.DetailDistance; t["detail_error"] = s.DetailError;
            t["auto_rebake"] = s.AutoRebake; t["rebake_interval"] = s.RebakeInterval;
            if (!s.AutoBounds) { t["min"] = s.BoundsMin; t["max"] = s.BoundsMax; }
            return t;
        };
        nm.set_function("bake", [this](sol::optional<sol::table> opts) {
            if (!NavM || !Physics) return 0;
            NavMeshSettings s = SceneMeshConfig;
            if (opts) {
                static const char* kKeys[] = { "cell_size", "cell_height", "agent_radius", "agent_height", "max_climb", "max_slope",
                    "tile_size", "min_region", "merge_region", "max_edge_length", "max_edge_error", "detail_distance", "detail_error",
                    "min", "max", "auto_rebake", "rebake_interval" };
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                    if (std::find_if(std::begin(kKeys), std::end(kKeys), [&](const char* n) { return key == n; }) == std::end(kKeys))
                        throw std::runtime_error("navmesh.bake: unknown key '" + key + "'");
                }
                const sol::table& t = *opts;
                auto num = [&](const char* key, float& out) { out = t.get<sol::optional<float>>(key).value_or(out); };
                num("cell_size", s.CellSize); num("cell_height", s.CellHeight);
                num("agent_radius", s.AgentRadius); num("agent_height", s.AgentHeight);
                num("max_climb", s.MaxClimb); num("max_slope", s.MaxSlope);
                s.TileSize = t.get<sol::optional<int>>("tile_size").value_or(s.TileSize);
                num("min_region", s.MinRegion); num("merge_region", s.MergeRegion);
                num("max_edge_length", s.MaxEdgeLength); num("max_edge_error", s.MaxEdgeError);
                num("detail_distance", s.DetailDistance); num("detail_error", s.DetailError);
                auto mn = t.get<sol::optional<glm::vec3>>("min");
                auto mx = t.get<sol::optional<glm::vec3>>("max");
                if (mn && mx) { s.AutoBounds = false; s.BoundsMin = *mn; s.BoundsMax = *mx; }
                s.AutoRebake = t.get<sol::optional<bool>>("auto_rebake").value_or(s.AutoRebake);
                num("rebake_interval", s.RebakeInterval);
            }
            MeshConfig = s;
            MeshTried = true;
            std::vector<NavLinkDef> links;
            uint64_t h = 0;
            GatherNavLinks(links, h);
            NavM->SetLinks(Physics, std::move(links), h);
            return NavM->Bake(*Physics, s) ? NavM->PolygonCount() : 0;
        });
        nm.set_function("baked", [this]() { return NavM && NavM->IsBaked(); });
        nm.set_function("clear", [this]() { if (NavM) NavM->Clear(); MeshTried = true; });   // stays empty until navmesh.bake
        nm.set_function("settings", [this, settingsTable]() {
            return settingsTable(NavM && NavM->IsBaked() ? NavM->Settings() : MeshConfig);
        });
        nm.set_function("info", [this]() {
            sol::table t = Lua->create_table();
            if (!EnsureNavMesh()) { t["tiles"] = 0; t["polygons"] = 0; t["triangles"] = 0; return t; }
            t["tiles"] = NavM->TileCount();
            t["polygons"] = NavM->PolygonCount();
            t["triangles"] = NavM->TriangleCount();
            t["bake_ms"] = NavM->LastBakeMs();
            t["rebake_ms"] = NavM->LastRebakeMs();
            t["rebakes"] = (int)NavM->RebakeCount();
            t["tiles_built"] = NavM->LastTilesBuilt();
            t["min"] = NavM->BoundsMin();
            t["max"] = NavM->BoundsMax();
            return t;
        });
        nm.set_function("find_path", [this, nil](const glm::vec3& from, const glm::vec3& to, sol::optional<sol::table> opts) -> sol::object {
            if (!EnsureNavMesh()) return nil();
            NavPathOptions o;
            if (opts) {
                static const char* kKeys[] = { "closest", "max_cost", "links", "closed_links", "closed_cost" };
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                    if (std::find_if(std::begin(kKeys), std::end(kKeys), [&](const char* n) { return key == n; }) == std::end(kKeys))
                        throw std::runtime_error("navmesh.find_path: unknown option '" + key + "'");
                }
                const sol::table& t = *opts;
                o.Closest = t.get<sol::optional<bool>>("closest").value_or(o.Closest);
                o.MaxCost = t.get<sol::optional<float>>("max_cost").value_or(o.MaxCost);
                o.Links = t.get<sol::optional<bool>>("links").value_or(true);
                o.ClosedLinks = t.get<sol::optional<bool>>("closed_links").value_or(false);
                o.ClosedCost = t.get<sol::optional<float>>("closed_cost").value_or(o.ClosedCost);
            }
            NavPath path;
            if (!NavM->FindPath(from, to, o, path)) return nil();
            sol::table points = Lua->create_table(), costs = Lua->create_table();
            for (size_t i = 0; i < path.Points.size(); i++) points[i + 1] = path.Points[i];
            for (size_t i = 0; i < path.Costs.size(); i++) costs[i + 1] = path.Costs[i];
            sol::table out = Lua->create_table_with("points", points, "costs", costs, "cost", path.Cost, "complete", path.Complete);
            sol::table links = Lua->create_table();
            for (size_t i = 0; i < path.Links.size(); i++) {
                const NavPathLink& pl = path.Links[i];
                const NavLinkDef& l = NavM->Links()[pl.Link];
                const float cost = path.Costs[pl.Point + 1] - path.Costs[pl.Point];
                sol::table t = Lua->create_table_with("index", pl.Point + 1, "kind", l.Kind, "cost", cost, "reverse", pl.Reverse,
                    "from", path.Points[pl.Point], "to", path.Points[pl.Point + 1]);
                t["open"] = l.Open;
                const entt::entity owner = (entt::entity)l.Entity;
                if (ActiveScene->Registry().valid(owner)) t["entity"] = MakeEntity(owner);
                links[i + 1] = t;
            }
            out["links"] = links;
            return out;
        });
        nm.set_function("nearest", [this, nil](const glm::vec3& p, sol::optional<float> radius) -> sol::object {
            glm::vec3 out;
            if (!EnsureNavMesh() || !NavM->Nearest(p, std::max(radius.value_or(2.0f), 0.0f), out)) return nil();
            return sol::make_object(*Lua, out);
        });
        nm.set_function("raycast", [this](const glm::vec3& a, const glm::vec3& b) -> std::tuple<bool, sol::object, sol::object> {
            glm::vec3 hit(0.0f), n(0.0f);
            if (!EnsureNavMesh()) return { false, sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, sol::lua_nil) };
            const bool clear = NavM->Raycast(a, b, &hit, &n);
            return { clear, sol::make_object(*Lua, hit), sol::make_object(*Lua, n) };
        });
        nm.set_function("random_point", [this, nil](sol::optional<glm::vec3> center, sol::optional<float> radius) -> sol::object {
            glm::vec3 out;
            if (!EnsureNavMesh() || !NavM->RandomPoint(center.value_or(glm::vec3(0.0f)), center ? radius.value_or(5.0f) : 0.0f, out)) return nil();
            return sol::make_object(*Lua, out);
        });
        nm.set_function("rebake", [this](const glm::vec3& mn, const glm::vec3& mx) { return EnsureNavMesh() && NavM->Rebake(*Physics, mn, mx); });
        nm.set_function("links", [this]() {
            sol::table out = Lua->create_table();
            if (!EnsureNavMesh()) return out;
            int i = 1;
            for (size_t k = 0; k < NavM->Links().size(); k++) {
                const NavLinkDef& l = NavM->Links()[k];
                sol::table t = Lua->create_table_with("kind", l.Kind, "from", l.A, "to", l.B, "bidirectional", l.Both,
                    "cost", l.Cost > 0.0f ? l.Cost : glm::length(l.B - l.A), "connected", NavM->LinkConnected((int)k));
                t["open"] = l.Open;
                const entt::entity owner = (entt::entity)l.Entity;
                if (ActiveScene->Registry().valid(owner)) t["entity"] = MakeEntity(owner);
                out[i++] = t;
            }
            return out;
        });
    }

    void ScriptEngine::Impl::BindNavigation() {
        sol::state& lua = *Lua;
        sol::table scene = lua["scene"];
        scene.set_function("screen_ray", [this](float x, float y) -> std::tuple<sol::object, sol::object> {
            glm::vec3 o, d;
            if (!ScreenRay(x, y, o, d)) return { sol::lua_nil, sol::lua_nil };
            return { sol::make_object(*Lua, o), sol::make_object(*Lua, d) };
        });
        // Where a world point is on the view (the inverse of screen_ray): x, y (0..1, top left origin), whether it
        // is in front of the camera and inside the view, and its depth (metres along the view direction).
        // Behind the camera x, y are nil. Health bars and floating text follow units with it.
        scene.set_function("view_aspect", [this]() { return ViewAspect; });   // width / height of the game view
        // Tests: the mean colour (0..1, display values) of the last finished picture round (u, v) (0..1, top left),
        // over a square size wide (share of the width, default 0.02); nil if the app gives no picture
        scene.set_function("screen_color", [this](float u, float v, sol::optional<float> size) -> sol::optional<glm::vec3> {
            if (ScreenCacheFrame != UpdateCount) {       // read back once a frame, however many points are asked for
                ScreenCacheFrame = UpdateCount;
                ScreenCacheW = ScreenCacheH = 0;
                if (!Host || !Host->ScreenPixels(ScreenCache, ScreenCacheW, ScreenCacheH)) ScreenCacheW = ScreenCacheH = 0;
            }
            if (ScreenCacheW <= 0 || ScreenCacheH <= 0) return sol::nullopt;
            const std::vector<uint8_t>& px = ScreenCache;
            const int w = ScreenCacheW, h = ScreenCacheH;
            const int half = std::max(0, (int)(size.value_or(0.02f) * w * 0.5f));
            const int cx = std::clamp((int)(u * w), 0, w - 1), cy = std::clamp((int)((1.0f - v) * h), 0, h - 1);
            glm::dvec3 sum(0.0);
            int n = 0;
            for (int y = std::max(cy - half, 0); y <= std::min(cy + half, h - 1); y++)
                for (int x = std::max(cx - half, 0); x <= std::min(cx + half, w - 1); x++) {
                    const uint8_t* q = &px[((size_t)y * w + x) * 4];
                    sum += glm::dvec3(q[0], q[1], q[2]);
                    n++;
                }
            return glm::vec3(sum / (255.0 * std::max(n, 1)));
        });
        // screen_detail(u, v [, size]): the last finished picture at its full size round (u, v) (top-left origin, size a
        // share of the width): { mean, spread } of the luminance (0..1; spread = standard deviation: how much detail)
        scene.set_function("screen_detail", [this](float u, float v, sol::optional<float> size) -> sol::object {
            std::vector<uint8_t> px;
            int w = 0, h = 0;
            if (!Host || !Host->ScreenPixelsFull(px, w, h) || w <= 0 || h <= 0) return sol::make_object(*Lua, sol::lua_nil);
            const int half = std::max(0, (int)(size.value_or(0.02f) * w * 0.5f));
            const int cx = std::clamp((int)(u * w), 0, w - 1), cy = std::clamp((int)((1.0f - v) * h), 0, h - 1);
            double s = 0.0, s2 = 0.0;
            int n = 0;
            for (int y = std::max(cy - half, 0); y <= std::min(cy + half, h - 1); y++)
                for (int x = std::max(cx - half, 0); x <= std::min(cx + half, w - 1); x++) {
                    const uint8_t* q = &px[((size_t)y * w + x) * 4];
                    const double l = (0.2126 * q[0] + 0.7152 * q[1] + 0.0722 * q[2]) / 255.0;
                    s += l; s2 += l * l; n++;
                }
            const double mean = s / std::max(n, 1);
            return sol::make_object(*Lua, Lua->create_table_with("mean", mean, "spread", std::sqrt(std::max(s2 / std::max(n, 1) - mean * mean, 0.0)),
                "width", w, "height", h));
        });
        // order_independent(on | nil): order-independent transparency over the app's setting (PostSettings::OIT; nil = the
        // app's again; cleared when the scripts stop); returns the override (nil = none). The web build always sorts.
        scene.set_function("order_independent", [this](sol::variadic_args va) -> sol::optional<bool> {
            if (va.size() > 0) {
                const sol::object on = va[0];
                if (on.get_type() == sol::type::lua_nil) ActiveScene->OITOverride = -1;
                else if (on.get_type() == sol::type::boolean) ActiveScene->OITOverride = on.as<bool>() ? 1 : 0;
                else throw std::runtime_error("scene.order_independent: takes true, false or nil");
            }
            if (ActiveScene->OITOverride < 0) return sol::nullopt;
            return ActiveScene->OITOverride == 1;
        });
        // taa(on | nil): TAA over the app's setting (nil = the app's again; cleared when the scripts stop)
        scene.set_function("taa", [this](sol::variadic_args va) -> sol::optional<bool> {
            if (va.size() > 0) {
                const sol::object on = va[0];
                if (on.get_type() == sol::type::lua_nil) ActiveScene->ResolutionOverride.Taa = -1;
                else if (on.get_type() == sol::type::boolean) ActiveScene->ResolutionOverride.Taa = on.as<bool>() ? 1 : 0;
                else throw std::runtime_error("scene.taa: takes true, false or nil");
            }
            if (ActiveScene->ResolutionOverride.Taa < 0) return sol::nullopt;
            return ActiveScene->ResolutionOverride.Taa == 1;
        });
        scene.set_function("camera", [this]() -> sol::object {               // the camera the game is seen through (nil = none)
            entt::entity cam = entt::null;
            for (auto [e, c] : ActiveScene->Registry().view<CameraComponent>().each()) {
                if (cam == entt::null) cam = e;
                if (c.Primary) { cam = e; break; }
            }
            return cam == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(cam);
        });
        scene.set_function("world_to_screen", [this](const glm::vec3& world) -> std::tuple<sol::object, sol::object, bool, float> {
            auto& reg = ActiveScene->Registry();
            entt::entity chosen = entt::null;
            for (auto [e, c] : reg.view<CameraComponent>().each()) {
                if (chosen == entt::null) chosen = e;
                if (c.Primary) { chosen = e; break; }
            }
            const sol::object none = sol::make_object(*Lua, sol::lua_nil);
            if (chosen == entt::null) return { none, none, false, 0.0f };
            glm::vec3 p, scale;
            glm::quat q;
            Scene::Decompose(ActiveScene->GetWorldMatrix(chosen), p, q, scale);
            const glm::vec3 local = glm::inverse(q) * (world - p);       // camera space: looking along -Z
            const float depth = -local.z;
            if (depth <= 1e-4f) return { none, none, false, depth };
            const float t = std::tan(glm::radians(reg.get<CameraComponent>(chosen).FOV) * 0.5f);
            const float x = (local.x / depth) / (t * ViewAspect) * 0.5f + 0.5f;
            const float y = 0.5f - (local.y / depth) / t * 0.5f;
            const bool inside = x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f;
            return { sol::make_object(*Lua, x), sol::make_object(*Lua, y), inside, depth };
        });
        // ---- decals: shapes projected onto the ground for this frame only (like ui.*)
        sol::table decal = lua.create_named_table("decal");
        decal.set_function("draw", [this](const glm::vec3& pos, sol::optional<sol::table> opts) {
            if (ActiveScene->Decals.size() >= 4096) throw std::runtime_error("decal.draw: more than 4096 decals this frame");
            Decal d;
            d.Position = pos;
            if (opts) {
                const sol::table& t = *opts;
                const sol::object size = t["size"];
                if (size.is<glm::vec3>()) d.Size = size.as<glm::vec3>();
                else if (size.get_type() == sol::type::number) { const float s = size.as<float>(); d.Size = glm::vec3(s, 1.0f, s); }
                d.Size.y = t.get<sol::optional<float>>("height").value_or(d.Size.y);
                const std::string shape = t.get<sol::optional<std::string>>("shape").value_or("circle");
                if (shape == "circle") d.Kind = Decal::Shape::Circle;
                else if (shape == "ring") { d.Kind = Decal::Shape::Circle; d.Thickness = 0.15f; }
                else if (shape == "square") d.Kind = Decal::Shape::Square;
                else if (shape == "texture") d.Kind = Decal::Shape::Texture;
                else throw std::runtime_error("decal.draw: shape is \"circle\", \"ring\", \"square\" or \"texture\"");
                d.Color = t.get<sol::optional<glm::vec3>>("color").value_or(d.Color);
                d.Alpha = t.get<sol::optional<float>>("alpha").value_or(d.Alpha);
                d.Yaw = t.get<sol::optional<float>>("rotation").value_or(d.Yaw);
                d.Thickness = t.get<sol::optional<float>>("thickness").value_or(d.Thickness);
                d.Fill = t.get<sol::optional<float>>("fill").value_or(d.Fill);
                d.Softness = t.get<sol::optional<float>>("softness").value_or(d.Softness);
                d.Emission = t.get<sol::optional<float>>("emission").value_or(d.Emission);
                if (auto tex = t.get<sol::optional<std::string>>("texture")) {
                    std::string name = *tex;
                    if (name.rfind("texture:", 0) != 0 && name != "checker") name = "texture:" + name;
                    d.Texture = Resources.FindTexture ? Resources.FindTexture(name) : nullptr;
                    if (!d.Texture) throw std::runtime_error("decal.draw: can't load texture " + *tex);
                    d.Kind = Decal::Shape::Texture;
                }
                if (auto nm = t.get<sol::optional<std::string>>("normal_map")) {
                    d.NormalMap = LuaDecalNormal(*nm);
                    d.NormalStrength = std::clamp(t.get<sol::optional<float>>("normal_strength").value_or(1.0f), 0.0f, 4.0f);
                }
                d.OnGlass = t.get<sol::optional<bool>>("on_glass").value_or(false);
            }
            ActiveScene->Decals.push_back(std::move(d));
        });
        decal.set_function("count", [this]() { return ActiveScene->Decals.size(); });

        // Grass (FoliageComponent): bodies press it by themselves; scripts press it where something without a
        // body walks (a character driven by its transform)
        sol::table foliage = lua.create_named_table("foliage");
        foliage.set_function("push", [this](const glm::vec3& pos, sol::optional<float> radius, sol::optional<float> strength) {
            if (ActiveScene->FoliagePushes.size() >= 256) return;     // more than enough for a frame
            ActiveScene->FoliagePushes.push_back({ pos, std::max(radius.value_or(0.5f), 0.01f), std::clamp(strength.value_or(1.0f), 0.0f, 2.0f) });
        });

        // Terrains (TerrainComponent): the ground's height and slope under a point, without physics (any time)
        sol::table terrain = lua.create_named_table("terrain");
        terrain.set_function("height", [this](sol::object a, sol::optional<float> b) -> sol::object {
            float x = 0.0f, z = 0.0f;                      // terrain.height(x, z) or terrain.height(vec3)
            if (a.is<glm::vec3>()) { const glm::vec3 p = a.as<glm::vec3>(); x = p.x; z = p.z; }
            else if (a.is<float>() && b) { x = a.as<float>(); z = *b; }
            float y;
            if (!TerrainSurfaceAt(*ActiveScene, x, z, y)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, y);
        });
        // The surface as the renderer draws it now (levels of detail and their morphs), which may differ from
        // terrain.height by up to the level-of-detail error
        terrain.set_function("drawn_height", [this](sol::object a, sol::optional<float> b) -> sol::object {
            float x = 0.0f, z = 0.0f;
            if (a.is<glm::vec3>()) { const glm::vec3 p = a.as<glm::vec3>(); x = p.x; z = p.z; }
            else if (a.is<float>() && b) { x = a.as<float>(); z = *b; }
            auto& reg = ActiveScene->Registry();
            for (auto e : reg.view<TerrainComponent>()) {
                const auto& t = reg.get<TerrainComponent>(e);
                if (!t.Data) continue;
                const glm::mat4 M = ActiveScene->GetWorldMatrix(e);
                const glm::vec3 l = glm::vec3(glm::inverse(M) * glm::vec4(x, 0.0f, z, 1.0f));
                float h;
                if (!t.Data->DrawnHeight(t.Size, l.x, l.z, h)) continue;
                return sol::make_object(*Lua, (M * glm::vec4(l.x, h, l.z, 1.0f)).y);
            }
            return sol::make_object(*Lua, sol::lua_nil);
        });
        terrain.set_function("normal", [this](sol::object a, sol::optional<float> b) -> sol::object {
            float x = 0.0f, z = 0.0f;
            if (a.is<glm::vec3>()) { const glm::vec3 p = a.as<glm::vec3>(); x = p.x; z = p.z; }
            else if (a.is<float>() && b) { x = a.as<float>(); z = *b; }
            float y;
            glm::vec3 n;
            if (!TerrainSurfaceAt(*ActiveScene, x, z, y, &n)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, n);
        });
        // Changing terrains at run time: the terrain given, else the first whose area holds the point. Data shared with
        // a snapshot (Play, undo) is copied first, so Stop puts the level back as it was.
        struct TerrainPick { entt::entity E = entt::null; TerrainComponent* T = nullptr; glm::mat4 M{ 1.0f }; glm::vec3 Local{ 0.0f }; };
        auto pickTerrain = [this](const glm::vec3& p, sol::object which, TerrainPick& out) -> bool {
            auto& reg = ActiveScene->Registry();
            const bool given = which.valid() && which.is<ScriptEntity>();
            auto test = [&](entt::entity e) {
                auto* t = reg.try_get<TerrainComponent>(e);
                if (!t || !t->Data) return false;
                const glm::mat4 M = ActiveScene->GetWorldMatrix(e);
                const glm::vec3 l = glm::vec3(glm::inverse(M) * glm::vec4(p, 1.0f));
                if (!given && (std::abs(l.x) > t->Size.x * 0.5f || std::abs(l.z) > t->Size.y * 0.5f)) return false;
                out = { e, t, M, l };
                return true;
            };
            if (given) { const entt::entity e = which.as<ScriptEntity>().Handle; return reg.valid(e) && test(e); }
            for (auto e : reg.view<TerrainComponent>()) if (test(e)) return true;
            return false;
        };
        auto ownTerrain = [](TerrainComponent& t) {
            if (t.Data.use_count() > 1) t.Data = std::make_shared<TerrainData>(*t.Data);
            return t.Data.get();
        };
        // layer(e, n) -> { material, tiling, variation, color, roughness, graph (drawn by its shader graph) } (n 1..4);
        // set_layer(e, n, { material = path | "", tiling, variation, color, roughness }) (unknown key = error)
        auto terrainOf = [this](const ScriptEntity& e, int n) -> TerrainComponent& {
            auto* t = ActiveScene->Registry().try_get<TerrainComponent>(e.Handle);
            if (!t) throw std::runtime_error("terrain.layer: not a terrain");
            if (n < 1 || n > TerrainComponent::MaxLayers) throw std::runtime_error("terrain.layer: layers are 1..4");
            return *t;
        };
        terrain.set_function("layer", [this, terrainOf](const ScriptEntity& e, int n) {
            TerrainComponent& t = terrainOf(e, n);
            const TerrainLayer& L = t.Layers[n - 1];
            const MaterialAsset* m = L.LayerMaterial.Asset.get();
            const bool graph = t.Data && (t.Data->Material.GraphLayers & (1 << (n - 1))) != 0;
            return Lua->create_table_with("material", L.LayerMaterial.Path, "tiling", L.Tiling, "variation", L.Variation,
                "color", L.Color, "roughness", L.Roughness, "graph", graph, "graph_ready", m && m->LayerGraph != nullptr);
        });
        terrain.set_function("set_layer", [this, terrainOf](const ScriptEntity& e, int n, sol::table o) {
            TerrainComponent& t = terrainOf(e, n);
            TerrainLayer& L = t.Layers[n - 1];
            for (auto& [k, v] : o) {
                const std::string key = k.as<std::string>();
                if (key == "material") {
                    const std::string path = v.as<std::string>();
                    auto m = path.empty() || !Resources.LoadMaterial ? nullptr : Resources.LoadMaterial(path);
                    if (!path.empty() && (!m || m->Missing)) throw std::runtime_error("terrain.set_layer: no material file '" + path + "'");
                    L.LayerMaterial = MaterialSlot{ path, m };
                }
                else if (key == "tiling") L.Tiling = std::max(v.as<float>(), 0.01f);
                else if (key == "variation") L.Variation = std::clamp(v.as<float>(), 0.0f, 1.0f);
                else if (key == "color") L.Color = v.as<glm::vec3>();
                else if (key == "roughness") L.Roughness = std::clamp(v.as<float>(), 0.0f, 1.0f);
                else throw std::runtime_error("terrain.set_layer: unknown key '" + key + "'");
            }
        });
        terrain.set_function("sculpt", [this, pickTerrain, ownTerrain](const glm::vec3& pos, sol::optional<sol::table> opts) -> bool {
            TerrainBrush b;
            std::string mode = "raise";
            float dt = FrameDt;
            float target = pos.y;
            sol::object which;
            if (opts) {
                mode = opts->get<sol::optional<std::string>>("mode").value_or(mode);
                b.Radius = opts->get<sol::optional<float>>("radius").value_or(b.Radius);
                b.Strength = opts->get<sol::optional<float>>("strength").value_or(b.Strength);
                b.Falloff = opts->get<sol::optional<float>>("falloff").value_or(b.Falloff);
                b.Amount = opts->get<sol::optional<float>>("amount").value_or(0.0f);
                b.Layer = std::clamp(opts->get<sol::optional<int>>("layer").value_or(1), 1, 4) - 1;
                b.NoiseScale = opts->get<sol::optional<float>>("noise_scale").value_or(b.NoiseScale);
                b.Seed = (uint32_t)opts->get<sol::optional<int>>("seed").value_or(1);
                dt = std::max(0.0f, opts->get<sol::optional<float>>("dt").value_or(dt));
                target = opts->get<sol::optional<float>>("target").value_or(target);
                which = opts->get<sol::object>("terrain");
            }
            static const std::pair<const char*, TerrainBrushMode> kModes[] = {
                { "raise", TerrainBrushMode::Raise }, { "lower", TerrainBrushMode::Lower }, { "smooth", TerrainBrushMode::Smooth },
                { "flatten", TerrainBrushMode::Flatten }, { "noise", TerrainBrushMode::Noise }, { "paint", TerrainBrushMode::Paint },
                { "add", TerrainBrushMode::Add }, { "hole", TerrainBrushMode::Hole }, { "fill", TerrainBrushMode::Fill } };
            bool known = false;
            for (const auto& [name, m] : kModes) if (mode == name) { b.Mode = m; known = true; }
            if (!known) throw std::runtime_error("terrain.sculpt: unknown mode '" + mode + "' (raise, lower, smooth, flatten, noise, paint, add, hole, fill)");
            TerrainPick tp;
            if (!pickTerrain(pos, which, tp)) return false;
            // World metres into the terrain's own (its X scale for the radius, Y for heights)
            const float sx = std::max(glm::length(glm::vec3(tp.M[0])), 1e-6f), sy = std::max(glm::length(glm::vec3(tp.M[1])), 1e-6f);
            b.Radius = std::max(b.Radius, 0.01f) / sx;
            b.Amount /= sy;
            b.Target = (glm::inverse(tp.M) * glm::vec4(pos.x, target, pos.z, 1.0f)).y;
            const uint64_t before = tp.T->Data->Revision();
            TerrainData* d = ownTerrain(*tp.T);
            d->ApplyBrush(b, tp.T->Size, glm::vec2(tp.Local.x, tp.Local.z), dt);
            return d->Revision() != before;
        });
        terrain.set_function("set_hole", [this, pickTerrain, ownTerrain](const glm::vec3& pos, sol::optional<float> radius, sol::optional<bool> on, sol::object which) -> bool {
            TerrainPick tp;
            if (!pickTerrain(pos, which, tp)) return false;
            TerrainBrush b;
            b.Mode = on.value_or(true) ? TerrainBrushMode::Hole : TerrainBrushMode::Fill;
            b.Radius = std::max(radius.value_or(1.0f), 0.01f) / std::max(glm::length(glm::vec3(tp.M[0])), 1e-6f);
            b.Falloff = 0.0f;
            const uint64_t before = tp.T->Data->Revision();
            TerrainData* d = ownTerrain(*tp.T);
            d->ApplyBrush(b, tp.T->Size, glm::vec2(tp.Local.x, tp.Local.z), 0.0f);
            return d->Revision() != before;
        });
        terrain.set_function("hole", [this, pickTerrain](const glm::vec3& pos) -> bool {
            TerrainPick tp;
            if (!pickTerrain(pos, sol::object(), tp) || !tp.T->Data->HasHoles()) return false;
            float h;
            return !tp.T->Data->HeightAt(tp.T->Size, tp.Local.x, tp.Local.z, h);
        });
        // The paint weights at a point (4 layers, 0..1, summing to 1), or nil off every terrain
        terrain.set_function("weights", [this, pickTerrain](const glm::vec3& pos) -> sol::object {
            TerrainPick tp;
            if (!pickTerrain(pos, sol::object(), tp)) return sol::make_object(*Lua, sol::lua_nil);
            const glm::vec4 w = tp.T->Data->WeightsAt(tp.Local.x / tp.T->Size.x + 0.5f, tp.Local.z / tp.T->Size.y + 0.5f);
            return sol::make_object(*Lua, Lua->create_table_with(1, w.x, 2, w.y, 3, w.z, 4, w.w));
        });
        terrain.set_function("revision", [this, pickTerrain](const glm::vec3& pos) -> sol::object {
            TerrainPick tp;
            if (!pickTerrain(pos, sol::object(), tp)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, (double)tp.T->Data->Revision());
        });

        scene.set_function("pick", [this](float x, float y, sol::optional<float> maxDist) -> sol::object {
            glm::vec3 o, d;
            RayHit hit;
            if (!Physics || !ScreenRay(x, y, o, d) || !Physics->Raycast(o, d, maxDist.value_or(500.0f), hit))
                return sol::make_object(*Lua, sol::lua_nil);
            return HitTable(hit);
        });

        sol::table nav = lua.create_named_table("nav");
        auto nilOr = [this](int cell) { return cell >= 0 ? sol::make_object(*Lua, cell) : sol::make_object(*Lua, sol::lua_nil); };
        auto checkCell = [this](int cell) {
            if (cell < 0 || cell >= Nav->CellCount()) throw std::runtime_error("invalid nav cell " + std::to_string(cell));
            return cell;
        };

        nav.set_function("bake", [this](sol::optional<sol::table> opts) {
            if (!Nav || !Physics) return 0;
            NavSettings s;
            if (opts) {
                const sol::table& t = *opts;
                s.CellSize = t.get<sol::optional<float>>("cell_size").value_or(s.CellSize);
                s.AgentRadius = t.get<sol::optional<float>>("agent_radius").value_or(s.AgentRadius);
                s.AgentHeight = t.get<sol::optional<float>>("agent_height").value_or(s.AgentHeight);
                s.MaxStep = t.get<sol::optional<float>>("max_step").value_or(s.MaxStep);
                s.MaxSlope = t.get<sol::optional<float>>("max_slope").value_or(s.MaxSlope);
                auto mn = t.get<sol::optional<glm::vec3>>("min");
                auto mx = t.get<sol::optional<glm::vec3>>("max");
                if (mn && mx) { s.AutoBounds = false; s.BoundsMin = *mn; s.BoundsMax = *mx; }
                s.AutoRebake = t.get<sol::optional<bool>>("auto_rebake").value_or(s.AutoRebake);
                s.RebakeInterval = t.get<sol::optional<float>>("rebake_interval").value_or(s.RebakeInterval);
            }
            NavConfig = s;
            NavTried = true;
            return Nav->Bake(*Physics, s) ? Nav->CellCount() : 0;
        });
        nav.set_function("baked", [this]() { return Nav && Nav->IsBaked(); });
        // Bake again where a box (world min, max) is: after changing the level in ways physics doesn't report. Automatic
        // re-bakes (static bodies added / removed / moved, NavObstacle bodies moving) need no call.
        nav.set_function("rebake", [this](const glm::vec3& mn, const glm::vec3& mx) { return EnsureNav() && Nav->Rebake(*Physics, mn, mx); });
        nav.set_function("rebake_count", [this]() { return Nav ? (int)Nav->RebakeCount() : 0; });   // partial bakes since the full one
        nav.set_function("last_rebake_ms", [this]() { return Nav ? Nav->LastRebakeMs() : 0.0f; });
        nav.set_function("cell_size", [this]() { return EnsureNav() ? Nav->Settings().CellSize : NavConfig.CellSize; });

        nav.set_function("find_path", [this](const glm::vec3& from, const glm::vec3& to, sol::optional<sol::table> opts) -> sol::object {
            if (!EnsureNav()) return sol::make_object(*Lua, sol::lua_nil);
            NavPathOptions o;
            if (opts) {
                const sol::table& t = *opts;
                o.Grid = t.get<sol::optional<bool>>("grid").value_or(o.Grid);
                o.Diagonal = t.get<sol::optional<float>>("diagonal").value_or(o.Diagonal);
                o.Closest = t.get<sol::optional<bool>>("closest").value_or(o.Closest);
                o.MaxCost = t.get<sol::optional<float>>("max_cost").value_or(o.MaxCost);
                o.Links = t.get<sol::optional<bool>>("links").value_or(true);
                o.ClosedLinks = t.get<sol::optional<bool>>("closed_links").value_or(false);   // through closed doors (to wait at them)
            }
            std::vector<int> avoid;
            if (opts && UnitAvoidance(*opts, avoid, o.AvoidCost)) o.AvoidCells = &avoid;
            NavPath path;
            if (!Nav->FindPath(from, to, o, path)) return sol::make_object(*Lua, sol::lua_nil);
            sol::table points = Lua->create_table(), cells = Lua->create_table();
            for (size_t i = 0; i < path.Points.size(); i++) points[i + 1] = path.Points[i];
            for (size_t i = 0; i < path.Cells.size(); i++) cells[i + 1] = path.Cells[i];
            sol::table out = Lua->create_table_with("points", points, "cells", cells,
                "cost", path.Cost, "complete", path.Complete);
            sol::table links = Lua->create_table();             // the nav links crossed: points[index] -> points[index + 1]
            for (size_t i = 0; i < path.Links.size(); i++) {
                const NavGrid::Link& l = Nav->Links()[path.Links[i].Link];
                const bool rev = path.Links[i].Reverse;
                sol::table t = Lua->create_table_with("index", path.Links[i].Point + 1, "kind", l.Def.Kind, "cost", l.Cost,
                    "reverse", rev, "from", path.Points[path.Links[i].Point], "to", path.Points[path.Links[i].Point + 1]);
                t["open"] = l.Def.Open;
                const entt::entity owner = (entt::entity)l.Def.Entity;
                if (ActiveScene->Registry().valid(owner)) t["entity"] = MakeEntity(owner);
                links[i + 1] = t;
            }
            out["links"] = links;
            if (o.Grid) {
                sol::table costs = Lua->create_table();
                for (size_t i = 0; i < path.Costs.size(); i++) costs[i + 1] = path.Costs[i];
                out["costs"] = costs;
            }
            return out;
        });

        nav.set_function("reachable", [this](sol::object from, float budget, sol::optional<sol::table> opts) {
            sol::table out = Lua->create_table();
            if (!EnsureNav()) return out;
            int start = -1;
            if (from.is<int>()) start = from.as<int>();
            else if (from.is<glm::vec3>()) {
                const glm::vec3 p = from.as<glm::vec3>();
                start = Nav->CellAt(p);
                if (start < 0) start = Nav->Nearest(p, Nav->Settings().CellSize * 1.5f, false);
            }
            else throw std::runtime_error("nav.reachable: from must be a vec3 or a cell");
            const float diag = opts ? opts->get<sol::optional<float>>("diagonal").value_or(1.41421356f) : 1.41421356f;
            std::vector<int> avoid;
            float avoidCost = 4.0f;
            const bool avoiding = opts && UnitAvoidance(*opts, avoid, avoidCost);
            std::vector<NavReach> reach;
            Nav->Reachable(start, budget, diag, reach, avoiding ? &avoid : nullptr, avoidCost,
                opts ? opts->get<sol::optional<bool>>("links").value_or(true) : true);
            for (size_t i = 0; i < reach.size(); i++) {
                sol::table r = Lua->create_table_with("cell", reach[i].Cell, "cost", reach[i].Cost,
                    "position", Nav->CellPosition(reach[i].Cell));
                if (reach[i].Previous >= 0) r["previous"] = reach[i].Previous;
                out[i + 1] = r;
            }
            return out;
        });

        nav.set_function("cell_at", [this, nilOr](const glm::vec3& p) {
            return nilOr(EnsureNav() ? Nav->CellAt(p) : -1);
        });
        nav.set_function("nearest", [this, nilOr](const glm::vec3& p, sol::optional<float> maxDist, sol::optional<bool> free) {
            return nilOr(EnsureNav() ? Nav->Nearest(p, maxDist.value_or(2.0f), free.value_or(true)) : -1);
        });
        nav.set_function("cell_position", [this, checkCell](int cell) {
            if (!EnsureNav()) throw std::runtime_error("nav: no grid");
            return Nav->CellPosition(checkCell(cell));
        });
        nav.set_function("height", [this](const glm::vec3& p) -> sol::object {
            const int c = EnsureNav() ? Nav->CellAt(p) : -1;
            return c >= 0 ? sol::make_object(*Lua, Nav->CellPosition(c).y) : sol::make_object(*Lua, sol::lua_nil);
        });
        nav.set_function("line_clear", [this](const glm::vec3& a, const glm::vec3& b) {
            return EnsureNav() && Nav->LineClear(a, b);
        });
        nav.set_function("set_blocked", [this, checkCell](int cell, sol::optional<bool> blocked) {
            if (EnsureNav()) Nav->SetBlocked(checkCell(cell), blocked.value_or(true));
        });
        nav.set_function("is_blocked", [this](int cell) { return EnsureNav() && Nav->IsBlocked(cell); });
        nav.set_function("clear_blocked", [this]() { if (EnsureNav()) Nav->ClearBlocked(); });
        // ---- nav links (NavLinkComponents) and units (unit avoidance)
        nav.set_function("links", [this]() {
            sol::table out = Lua->create_table();
            if (!EnsureNav()) return out;
            int i = 1;
            for (const NavGrid::Link& l : Nav->Links()) {
                sol::table t = Lua->create_table_with("kind", l.Def.Kind, "from", l.Def.A, "to", l.Def.B, "bidirectional", l.Def.Both,
                    "cost", l.Cost, "connected", l.CellA >= 0 && l.CellB >= 0);
                t["open"] = l.Def.Open;
                if (l.CellA >= 0) t["from_cell"] = l.CellA;
                if (l.CellB >= 0) t["to_cell"] = l.CellB;
                const entt::entity owner = (entt::entity)l.Def.Entity;
                if (ActiveScene->Registry().valid(owner)) t["entity"] = MakeEntity(owner);
                out[i++] = t;
            }
            return out;
        });
        nav.set_function("add_unit", [this](const ScriptEntity& e, sol::optional<float> radius) {
            if (!e.Valid()) throw std::runtime_error("nav.add_unit: entity no longer exists");
            NavUnits[(uint32_t)entt::to_integral(e.Handle)] = std::max(radius.value_or(0.4f), 0.0f);
        });
        nav.set_function("remove_unit", [this](const ScriptEntity& e) { NavUnits.erase((uint32_t)entt::to_integral(e.Handle)); });
        // The cells units stand on (as find_path{ avoid_units } sees them), sorted
        nav.set_function("unit_cells", [this](sol::optional<sol::table> opts) {
            sol::table out = Lua->create_table();
            if (!EnsureNav()) return out;
            std::vector<int> cells;
            float cost = 0.0f;
            sol::table t = opts ? *opts : Lua->create_table();
            t["avoid_units"] = true;
            UnitAvoidance(t, cells, cost);
            for (size_t i = 0; i < cells.size(); i++) out[i + 1] = cells[i];
            return out;
        });

        // ---- fog of war (Navigation/FogOfWar): needs the nav grid (baked on first use)
        // perception.noise(pos, radius [, { source, kind }]): something perceivers within radius (x their hearing_scale)
        // hear; perception.can_see(e, target) -> visibility 0..1 now (its sight settings, teams ignored)
        sol::table perceptionT = lua.create_named_table("perception");
        perceptionT.set_function("noise", [this](const glm::vec3& pos, float radius, sol::optional<sol::table> opts) {
            PerceptionNoise n;
            n.Position = pos;
            n.Radius = std::max(radius, 0.0f);
            n.Kind = "noise";
            if (opts) {
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key != "source" && key != "kind") throw std::runtime_error("perception.noise: unknown key '" + key + "'");
                }
                if (auto s = opts->get<sol::optional<ScriptEntity>>("source"); s && s->Valid()) n.Source = s->Handle;
                n.Kind = opts->get<sol::optional<std::string>>("kind").value_or(n.Kind);
            }
            Percept.Noise(n);
        });
        perceptionT.set_function("can_see", [this](const ScriptEntity& e, const ScriptEntity& target) -> float {
            if (!e.Valid() || !target.Valid() || !e.Has<PerceptionComponent>()) throw std::runtime_error("perception.can_see: an entity with perception and a target");
            return PerceptionSystem::Visibility(*ActiveScene, e.Handle, e.Get<PerceptionComponent>(), target.Handle, PerceptRay(*ActiveScene));
        });
        sol::table fog = lua.create_named_table("fog");
        fog.set_function("enable", [this](sol::optional<sol::table> opts) {
            if (!Fog || !EnsureNav()) return false;
            FogOfWarState& s = ActiveScene->Fog;
            Fog->Enable(*Nav, s);
            if (opts) {
                s.HiddenColor = opts->get<sol::optional<glm::vec3>>("hidden_color").value_or(s.HiddenColor);
                s.ExploredColor = opts->get<sol::optional<glm::vec3>>("explored_color").value_or(s.ExploredColor);
                s.ExploredAlpha = opts->get<sol::optional<float>>("explored_alpha").value_or(s.ExploredAlpha);
                Fog->FadeSpeed = opts->get<sol::optional<float>>("fade").value_or(Fog->FadeSpeed);
            }
            return true;
        });
        fog.set_function("disable", [this]() { if (Fog) Fog->Disable(ActiveScene->Fog); });
        fog.set_function("enabled", [this]() { return Fog && Fog->IsEnabled(); });
        fog.set_function("reveal", [this](const glm::vec3& pos, float radius, sol::optional<float> eye) {
            if (Fog && Fog->IsEnabled() && EnsureNav()) Fog->Reveal(*Nav, *Physics, pos, radius, eye.value_or(1.6f));
        });
        fog.set_function("explore", [this](const glm::vec3& pos, float radius) { if (Fog) Fog->Explore(pos, radius); });
        fog.set_function("is_visible", [this](const glm::vec3& pos) { return !Fog || Fog->IsVisible(pos); });
        fog.set_function("is_explored", [this](const glm::vec3& pos) { return !Fog || Fog->IsExplored(pos); });
        fog.set_function("reset", [this]() { if (Fog) Fog->Reset(); });
        fog.set_function("save", [this]() { return Fog && Fog->IsEnabled() ? Fog->Save() : std::string(); });
        fog.set_function("load", [this](const std::string& data) { return Fog && Fog->IsEnabled() && Fog->Load(data); });

        // ---- level streaming (Runtime/LevelStreaming): a stream is an entity with a Level Stream, or its name
        sol::table stream = lua.create_named_table("stream");
        auto streamId = [this](const sol::object& s) -> uint64_t {
            entt::entity h = entt::null;
            if (s.is<ScriptEntity>()) h = s.as<ScriptEntity>().Handle;
            else if (s.is<std::string>()) {
                const std::string name = s.as<std::string>();
                for (auto [e, ls, tag] : ActiveScene->Registry().view<LevelStreamComponent, TagComponent>().each())
                    if (tag.Tag == name) { h = e; break; }
                if (h == entt::null) throw std::runtime_error("stream: no level stream named '" + name + "'");
            }
            else throw std::runtime_error("stream: expected an entity or a name");
            if (!ActiveScene->Registry().valid(h) || !ActiveScene->Registry().all_of<LevelStreamComponent>(h))
                throw std::runtime_error("stream: the entity has no Level Stream");
            return ActiveScene->GetID(h);
        };
        // stream.add(e, { scene, size, load, unload, auto }): give an entity a Level Stream (or change its settings)
        stream.set_function("add", [this](const ScriptEntity& e, sol::table o) {
            if (!e.Valid()) throw std::runtime_error("stream.add: the entity no longer exists");
            static const std::set<std::string> known = { "scene", "size", "load", "unload", "auto" };
            for (auto& [key, value] : o)
                if (!key.is<std::string>() || !known.contains(key.as<std::string>()))
                    throw std::runtime_error("stream.add: unknown key '" + (key.is<std::string>() ? key.as<std::string>() : std::string("?")) + "'");
            auto& reg = ActiveScene->Registry();
            LevelStreamComponent l = reg.all_of<LevelStreamComponent>(e.Handle) ? reg.get<LevelStreamComponent>(e.Handle) : LevelStreamComponent{};
            l.Scene = o.get<sol::optional<std::string>>("scene").value_or(l.Scene);
            l.Size = o.get<sol::optional<glm::vec3>>("size").value_or(l.Size);
            l.LoadDistance = o.get<sol::optional<float>>("load").value_or(l.LoadDistance);
            l.UnloadDistance = o.get<sol::optional<float>>("unload").value_or(l.UnloadDistance);
            l.Auto = o.get<sol::optional<bool>>("auto").value_or(l.Auto);
            reg.emplace_or_replace<LevelStreamComponent>(e.Handle, l);
        });
        stream.set_function("settings", [this, streamId](const sol::object& s) {
            const uint64_t id = streamId(s);
            const auto& l = ActiveScene->Registry().get<LevelStreamComponent>(ActiveScene->FindByID(id));
            sol::table t = Lua->create_table();
            t["scene"] = l.Scene; t["size"] = l.Size; t["load"] = l.LoadDistance; t["unload"] = l.UnloadDistance; t["auto"] = l.Auto;
            return t;
        });
        stream.set_function("list", [this]() {
            sol::table out = Lua->create_table();
            if (Streams) for (uint64_t id : Streams->Streams()) out.add(Wrap(ActiveScene->FindByID(id)));
            return out;
        });
        stream.set_function("load", [this, streamId](const sol::object& s, sol::optional<sol::table> opts) {
            const uint64_t id = streamId(s);
            const bool now = opts ? opts->get<sol::optional<bool>>("now").value_or(false) : false;
            return Streams && Streams->Load(id, now);
        });
        stream.set_function("unload", [this, streamId](const sol::object& s) { const uint64_t id = streamId(s); return Streams && Streams->Unload(id); });
        stream.set_function("state", [this, streamId](const sol::object& s) -> std::string {
            const uint64_t id = streamId(s);
            const StreamState st = Streams ? Streams->State(id) : StreamState::Unloaded;
            return st == StreamState::Loaded ? "loaded" : st == StreamState::Loading ? "loading" : "unloaded";
        });
        stream.set_function("progress", [this, streamId](const sol::object& s) { const uint64_t id = streamId(s); return Streams ? Streams->Progress(id) : 0.0f; });
        stream.set_function("count", [this, streamId](const sol::object& s) { const uint64_t id = streamId(s); return Streams ? Streams->EntityCount(id) : 0; });
        stream.set_function("distance", [this, streamId](const sol::object& s) -> sol::object {
            const uint64_t id = streamId(s);
            const float d = Streams ? Streams->Distance(id) : -1.0f;
            return d < 0.0f ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, d);
        });
        stream.set_function("set_viewer", [this](sol::optional<ScriptEntity> e) {
            if (Streams) Streams->SetViewer(e && e->Valid() ? ActiveScene->GetID(e->Handle) : 0);
        });
        stream.set_function("viewer", [this]() -> sol::object {
            const entt::entity h = Streams && Streams->Viewer() ? ActiveScene->FindByID(Streams->Viewer()) : entt::null;
            return h == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(h);
        });
        stream.set_function("of", [this](const ScriptEntity& e) -> sol::object {   // the stream an entity came in with
            const auto* s = e.Valid() ? ActiveScene->Registry().try_get<StreamedComponent>(e.Handle) : nullptr;
            const entt::entity h = s ? ActiveScene->FindByID(s->Stream) : entt::null;
            return h == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(h);
        });

        // ---- line of sight and cover (static level geometry)
        auto sight = [](const sol::optional<sol::table>& opts) {
            NavGrid::SightOptions o;
            if (opts) {
                o.EyeHeight = opts->get<sol::optional<float>>("eye").value_or(o.EyeHeight);
                o.TargetHeight = opts->get<sol::optional<float>>("target").value_or(o.TargetHeight);
            }
            return o;
        };
        nav.set_function("line_of_sight", [this, sight](const glm::vec3& from, const glm::vec3& to, sol::optional<sol::table> opts)
            -> std::tuple<bool, sol::object> {
            if (!EnsureNav()) return { false, sol::make_object(*Lua, sol::lua_nil) };
            glm::vec3 hit(0.0f);
            const bool seen = Nav->LineOfSight(*Physics, from, to, sight(opts), &hit);
            return { seen, seen ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, hit) };
        });
        nav.set_function("cover", [this](const glm::vec3& at, const glm::vec3& from) -> std::tuple<std::string, int> {
            if (!EnsureNav()) return { "none", 0 };
            const NavGrid::Cover c = Nav->CoverAt(*Physics, at, from);
            return { c == NavGrid::Cover::Full ? "full" : c == NavGrid::Cover::Half ? "half" : "none", (int)c };
        });
        nav.set_function("visible_cells", [this, sight](const glm::vec3& from, float range, sol::optional<sol::table> opts) {
            sol::table out = Lua->create_table();
            if (!EnsureNav()) return out;
            std::vector<int> cells;
            Nav->VisibleCells(*Physics, from, range, sight(opts), cells);
            for (size_t i = 0; i < cells.size(); i++)
                out[i + 1] = Lua->create_table_with("cell", cells[i], "position", Nav->CellPosition(cells[i]));
            return out;
        });
    }

    // ---------------------------------------------------------------- save games
    // Lua values <-> JSON. A table whose keys are exactly 1..n is an array, anything else an object.
    // Object keys: strings as they are ("#" in front escaped as "#s#..."), integers as "#<n>".
    // vec3 -> { "$vec3": [x, y, z] }, entity -> { "$entity": uid } (nil if it no longer exists).
    nlohmann::json ScriptEngine::Impl::ToJson(const sol::object& o, int depth) {
        using json = nlohmann::json;
        if (depth > 32) throw std::runtime_error("tables nested more than 32 deep (a table that contains itself?)");
        switch (o.get_type()) {
        case sol::type::lua_nil:
        case sol::type::none:
            return nullptr;
        case sol::type::boolean:
            return o.as<bool>();
        case sol::type::number: {
            lua_State* L = Lua->lua_state();
            o.push(L);
            const bool isInt = lua_isinteger(L, -1);
            const lua_Integer i = isInt ? lua_tointeger(L, -1) : 0;
            const double d = lua_tonumber(L, -1);
            lua_pop(L, 1);
            if (isInt) return (int64_t)i;
            if (!std::isfinite(d)) throw std::runtime_error("can't save inf or nan");
            return d;
        }
        case sol::type::string:
            return o.as<std::string>();
        case sol::type::userdata:
            if (o.is<glm::vec3>()) {
                const glm::vec3 v = o.as<glm::vec3>();
                return json{ { "$vec3", json::array({ v.x, v.y, v.z }) } };
            }
            if (o.is<ScriptEntity>()) {
                const ScriptEntity e = o.as<ScriptEntity>();
                return e.Valid() ? json{ { "$entity", e.Owner->GetID(e.Handle) } } : json(nullptr);
            }
            throw std::runtime_error("can't save this value (tables, numbers, strings, booleans, vec3 and entities can be saved)");
        case sol::type::table: {
            sol::table t = o.as<sol::table>();
            const size_t n = t.size();
            size_t count = 0;
            for (const auto& kv : t) { (void)kv; count++; }
            if (n > 0 && count == n) {
                json arr = json::array();
                for (size_t i = 1; i <= n; i++) { sol::object v = t[i]; arr.push_back(ToJson(v, depth + 1)); }
                return arr;
            }
            json obj = json::object();
            for (const auto& [k, v] : t) {
                std::string key;
                if (k.get_type() == sol::type::string) {
                    key = k.as<std::string>();
                    if (!key.empty() && key[0] == '#') key = "#s" + key;
                }
                else if (k.get_type() == sol::type::number) {
                    lua_State* L = Lua->lua_state();
                    k.push(L);
                    const bool isInt = lua_isinteger(L, -1);
                    const lua_Integer i = isInt ? lua_tointeger(L, -1) : 0;
                    lua_pop(L, 1);
                    if (!isInt) throw std::runtime_error("can't save a table with fractional number keys");
                    key = "#" + std::to_string(i);
                }
                else throw std::runtime_error("can't save a table with keys that are not strings or integers");
                obj[key] = ToJson(v, depth + 1);
            }
            return obj;
        }
        default:
            throw std::runtime_error("can't save a function or coroutine");
        }
    }

    sol::object ScriptEngine::Impl::FromJson(const nlohmann::json& j) {
        sol::state& lua = *Lua;
        switch (j.type()) {
        case nlohmann::json::value_t::boolean:         return sol::make_object(lua, j.get<bool>());
        case nlohmann::json::value_t::number_integer:  return sol::make_object(lua, (lua_Integer)j.get<int64_t>());
        case nlohmann::json::value_t::number_unsigned: return sol::make_object(lua, (lua_Integer)j.get<uint64_t>());
        case nlohmann::json::value_t::number_float:    return sol::make_object(lua, j.get<double>());
        case nlohmann::json::value_t::string:          return sol::make_object(lua, j.get<std::string>());
        case nlohmann::json::value_t::array: {
            sol::table t = lua.create_table((int)j.size(), 0);
            for (size_t i = 0; i < j.size(); i++) t[i + 1] = FromJson(j[i]);
            return t;
        }
        case nlohmann::json::value_t::object: {
            if (j.size() == 1 && j.contains("$vec3")) return sol::make_object(lua, j["$vec3"].get<glm::vec3>());
            if (j.size() == 1 && j.contains("$entity") && !RawEntities) {
                const entt::entity h = ActiveScene->FindByID(j["$entity"].get<uint64_t>());
                return h != entt::null ? MakeEntity(h) : sol::make_object(lua, sol::lua_nil);
            }
            sol::table t = lua.create_table();
            for (auto it = j.begin(); it != j.end(); ++it) {
                const std::string& key = it.key();
                if (key.rfind("#s", 0) == 0) t[key.substr(2)] = FromJson(it.value());
                else if (key.size() > 1 && key[0] == '#') t[(lua_Integer)std::stoll(key.substr(1))] = FromJson(it.value());
                else t[key] = FromJson(it.value());
            }
            return t;
        }
        default:
            return sol::make_object(lua, sol::lua_nil);
        }
    }

    // ---- networking (Network/NetSession.h; the session and replication are the host's: GameSession)
    void ScriptEngine::Impl::BindNet() {
        sol::state& lua = *Lua;
        sol::table net = lua.create_named_table("net");
        auto session = [this](const char* fn) -> NetSession& {
            NetSession* n = Host ? Host->Network() : nullptr;
            if (!n) throw std::runtime_error(std::string("net.") + fn + ": networking needs a game session");
            return *n;
        };
        auto checkKeys = [](const sol::table& t, std::initializer_list<const char*> keys, const char* fn) {
            for (auto& [k, v] : t) {
                const std::string name = k.is<std::string>() ? k.as<std::string>() : "?";
                if (std::find_if(keys.begin(), keys.end(), [&](const char* x) { return name == x; }) == keys.end())
                    throw std::runtime_error(std::string(fn) + ": unknown key \"" + name + "\"");
            }
        };
        auto entityOf = [](const ScriptEntity& se, const char* fn) {
            if (!se.Valid()) throw std::runtime_error(std::string("net.") + fn + ": entity no longer exists");
            return se.Handle;
        };
        auto uidOf = [this](const sol::object& o, const char* fn) -> uint64_t {
            if (o.is<ScriptEntity>()) {
                const ScriptEntity& se = o.as<ScriptEntity>();
                if (!se.Valid()) throw std::runtime_error(std::string(fn) + ": entity no longer exists");
                return se.Owner->GetID(se.Handle);
            }
            if (o.get_type() == sol::type::number) return (uint64_t)o.as<int64_t>();
            throw std::runtime_error(std::string(fn) + ": an entity or its uid");
        };
        auto statusName = [](NetSession::Status s) {
            switch (s) {
            case NetSession::Status::Hosting: return "hosting";
            case NetSession::Status::Connecting: return "connecting";
            case NetSession::Status::Connected: return "connected";
            default: return "offline";
            }
        };
        auto peersOf = [this](const NetSession& n) {
            sol::table out = Lua->create_table();
            int i = 1;
            for (const NetPeerInfo& p : n.Peers())
                out[i++] = Lua->create_table_with("id", p.Id, "name", p.Name, "ping", p.Ping, "host", p.Host, "websocket", p.WebSocket, "secure", p.Secure);
            return out;
        };
        auto sendOpts = [this, checkKeys](NetSession& n, const std::string& name, const sol::object& data, sol::optional<sol::table> o, const char* fn) {
            uint32_t to = NetSession::kAll;
            bool reliable = true;
            if (o) {
                checkKeys(*o, { "to", "reliable" }, fn);
                to = (*o).get<sol::optional<uint32_t>>("to").value_or(NetSession::kAll);
                reliable = (*o).get<sol::optional<bool>>("reliable").value_or(true);
            }
            if (!name.empty() && name[0] == '$') throw std::runtime_error(std::string(fn) + ": names starting with $ are the engine's");
            return n.Send(to, name, ToJson(data), reliable);
        };

        net.set_function("available", []() { return NetSession::Available(); });
        net.set_function("can_host", []() { return NetSession::CanHost(); });   // false in a browser (it joins ws:// addresses)
        net.set_function("can_wss", []() { return WsTlsAvailable(); });          // wss:// can be joined (and, on the desktop, served)
        net.set_function("secure_page", []() { return WsPageSecure(); });        // web: an https page (only wss:// allowed)
        net.set_function("secure_host", [session]() { return session("secure_host").SecureHost(); });
        // What this peer takes along when, as a client, the host moves everyone to another level (level.change's carry)
        net.set_function("follow_carry", [this](sol::optional<sol::table> list) {
            std::vector<uint64_t> ids;
            if (list) for (const auto& [k, v] : *list)
                if (v.is<ScriptEntity>() && v.as<ScriptEntity>().Valid()) ids.push_back(ActiveScene->GetID(v.as<ScriptEntity>().Handle));
            if (Host) Host->SetNetFollowCarry(ids);
        });
        net.set_function("host", [this, session, checkKeys](sol::optional<sol::table> o) -> std::tuple<bool, sol::object> {
            NetSession& n = session("host");
            int port = 0, maxPlayers = 8;
            std::string name;
            bool websocket = true;
            WsTls tls;
            if (o) {
                checkKeys(*o, { "port", "max_players", "name", "websocket", "tls", "tls_password" }, "net.host");
                port = (*o).get<sol::optional<int>>("port").value_or(0);
                maxPlayers = (*o).get<sol::optional<int>>("max_players").value_or(8);
                name = (*o).get<sol::optional<std::string>>("name").value_or("");
                websocket = (*o).get<sol::optional<bool>>("websocket").value_or(true);
                tls.Certificate = (*o).get<sol::optional<std::string>>("tls").value_or("");
                tls.Password = (*o).get<sol::optional<std::string>>("tls_password").value_or("");
                // a .pfx path: absolute, or under the project's Assets
                if (!tls.Certificate.empty() && tls.Certificate != "self-signed" && !std::filesystem::u8path(tls.Certificate).is_absolute())
                    tls.Certificate = AssetDir + tls.Certificate;
            }
            std::string err;
            if (!n.Host((uint16_t)std::clamp(port, 0, 65535), maxPlayers, name, err, websocket, &tls)) return { false, sol::make_object(*Lua, err) };
            return { true, sol::make_object(*Lua, sol::lua_nil) };
        });
        net.set_function("join", [this, session, checkKeys](const std::string& address, sol::optional<sol::table> o) -> std::tuple<bool, sol::object> {
            NetSession& n = session("join");
            int port = 0;
            float timeout = 5.0f;
            std::string name;
            bool verify = true;
            if (o) {
                checkKeys(*o, { "port", "name", "timeout", "verify" }, "net.join");
                port = (*o).get<sol::optional<int>>("port").value_or(0);
                timeout = (*o).get<sol::optional<float>>("timeout").value_or(5.0f);
                name = (*o).get<sol::optional<std::string>>("name").value_or("");
                verify = (*o).get<sol::optional<bool>>("verify").value_or(true);
            }
            std::string err;
            if (!n.Join(address, (uint16_t)std::clamp(port, 0, 65535), name, err, timeout, verify)) return { false, sol::make_object(*Lua, err) };
            return { true, sol::make_object(*Lua, sol::lua_nil) };
        });
        net.set_function("leave", [session](sol::optional<std::string> reason) { session("leave").Leave(reason.value_or("left")); });
        net.set_function("status", [session, statusName]() { return std::string(statusName(session("status").GetStatus())); });
        net.set_function("id", [session]() { return session("id").Id(); });
        net.set_function("is_server", [session]() { return session("is_server").IsServer(); });
        net.set_function("online", [session]() { return session("online").Online(); });
        net.set_function("port", [session]() { return (int)session("port").Port(); });
        net.set_function("peers", [session, peersOf]() { return peersOf(session("peers")); });
        net.set_function("send", [session, sendOpts](const std::string& name, sol::object data, sol::optional<sol::table> o) {
            return sendOpts(session("send"), name, data, o, "net.send");
        });
        net.set_function("spawn", [this, checkKeys](const std::string& prefab, sol::optional<glm::vec3> pos, sol::optional<sol::table> o) -> sol::object {
            if (!Host) throw std::runtime_error("net.spawn: networking needs a game session");
            glm::vec3 rot(0.0f);
            uint32_t owner = 0;
            if (o) {
                checkKeys(*o, { "rotation", "owner" }, "net.spawn");
                rot = (*o).get<sol::optional<glm::vec3>>("rotation").value_or(glm::vec3(0.0f));
                owner = (*o).get<sol::optional<uint32_t>>("owner").value_or(0u);
            }
            const entt::entity e = Host->NetSpawn(prefab, pos.value_or(glm::vec3(0.0f)), glm::quat(rot), owner);
            if (e == entt::null) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Wrap(e));
        });
        net.set_function("despawn", [this, entityOf](const ScriptEntity& se) { return Host && Host->NetDespawn(entityOf(se, "despawn")); });
        net.set_function("set_owner", [this, entityOf](const ScriptEntity& se, uint32_t owner) {
            return Host && Host->NetSetOwner(entityOf(se, "set_owner"), owner);
        });
        net.set_function("owner", [entityOf](const ScriptEntity& se) -> sol::optional<uint32_t> {
            const entt::entity e = entityOf(se, "owner");
            auto* nc = se.Owner->Registry().try_get<NetworkComponent>(e);
            if (!nc) return sol::nullopt;
            return nc->Owner;
        });
        net.set_function("is_mine", [session, entityOf](const ScriptEntity& se) {
            const entt::entity e = entityOf(se, "is_mine");
            NetSession& n = session("is_mine");
            auto* nc = se.Owner->Registry().try_get<NetworkComponent>(e);
            return !n.Online() || !nc || nc->Owner == n.Id();
        });
        // An entity's Network settings (sync, delay, predict, smooth); a table changes them (adding the component)
        net.set_function("settings", [this, entityOf, checkKeys](const ScriptEntity& se, sol::optional<sol::table> t) {
            const entt::entity e = entityOf(se, "settings");
            auto& reg = se.Owner->Registry();
            if (t) {
                checkKeys(*t, { "sync", "delay", "predict", "smooth" }, "net.settings");
                auto& nc = reg.get_or_emplace<NetworkComponent>(e);
                if (auto v = t->get<sol::optional<bool>>("sync")) nc.Sync = *v;
                if (auto v = t->get<sol::optional<float>>("delay")) nc.Delay = std::clamp(*v, 0.0f, 2.0f);
                if (auto v = t->get<sol::optional<float>>("predict")) nc.Predict = std::clamp(*v, 0.0f, 1.0f);
                if (auto v = t->get<sol::optional<float>>("smooth")) nc.Smooth = std::clamp(*v, 0.0f, 2.0f);
            }
            const auto* nc = reg.try_get<NetworkComponent>(e);
            if (!nc) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Lua->create_table_with("sync", nc->Sync, "delay", nc->Delay, "predict", nc->Predict,
                "smooth", nc->Smooth, "owner", nc->Owner, "spawned", !nc->Prefab.empty()));
        });
        net.set_function("send_rate", [this](sol::optional<float> hz) {
            if (!Host) throw std::runtime_error("net.send_rate: networking needs a game session");
            if (hz) Host->SetNetSendRate(*hz);
            return Host->NetSendRate();
        });
        net.set_function("simulate_loss", [session](float share) { session("simulate_loss").SimulateLoss(share); });
        net.set_function("entity", [this](int64_t uid) -> sol::object {
            const entt::entity e = ActiveScene ? ActiveScene->FindByID((uint64_t)uid) : entt::null;
            if (e == entt::null) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Wrap(e));
        });
        net.set_function("stats", [this, session]() {
            const NetStats& s = session("stats").Stats();
            return Lua->create_table_with("bytes_sent", (double)s.BytesSent, "bytes_received", (double)s.BytesReceived,
                "packets_sent", (double)s.PacketsSent, "packets_received", (double)s.PacketsReceived,
                "resent", (double)s.Resent, "dropped", (double)s.Dropped);
        });

        // A second peer in this process (tests and tools): a real client over loopback UDP, driven by the script.
        // It is updated each frame before on_update; its events (incl. the engine's $ messages) wait in events().
        lua.new_usertype<NetTestPeer>("NetTestPeer", sol::no_constructor,
            "status", [statusName](NetTestPeer& p) { return std::string(statusName(p.S->GetStatus())); },
            "id", [](NetTestPeer& p) { return p.S->Id(); },
            "peers", [peersOf](NetTestPeer& p) { return peersOf(*p.S); },
            "send", [sendOpts](NetTestPeer& p, const std::string& name, sol::object data, sol::optional<sol::table> o) {
                return sendOpts(*p.S, name, data, o, "peer:send");
            },
            "events", [this](NetTestPeer& p) {
                sol::table out = Lua->create_table();
                int i = 1;
                for (NetEvent& e : p.Events) out[i++] = Lua->create_table_with("name", e.Name, "data", FromJson(e.Data));
                p.Events.clear();
                return out;
            },
            "state", [uidOf](NetTestPeer& p, sol::object who, sol::optional<float> delay) -> sol::optional<glm::vec3> {
                NetSnapshot s;
                if (!p.S->RemoteState(uidOf(who, "peer:state"), delay.value_or(0.0f), s)) return sol::nullopt;
                return s.Position;
            },
            "send_state", [uidOf](NetTestPeer& p, sol::object who, const glm::vec3& pos, sol::optional<glm::vec3> rot) {
                NetSnapshot s;
                s.Position = pos;
                s.Rotation = glm::quat(rot.value_or(glm::vec3(0.0f)));
                p.S->SendStates({ { uidOf(who, "peer:send_state"), s } });
            },
            "spawn", [](NetTestPeer& p, const std::string& prefab, sol::optional<glm::vec3> pos) -> sol::optional<int64_t> {
                if (!p.S->Online()) return sol::nullopt;
                const glm::vec3 x = pos.value_or(glm::vec3(0.0f));
                const uint64_t uid = Scene::NewID();
                p.S->Send(NetSession::kAll, "$spawn", { { "p", prefab }, { "u", uid }, { "o", p.S->Id() },
                    { "x", nlohmann::json::array({ x.x, x.y, x.z, 0.0f, 0.0f, 0.0f, 1.0f }) } });
                return (int64_t)uid;
            },
            "despawn", [uidOf](NetTestPeer& p, sol::object who) { return p.S->Send(NetSession::kAll, "$despawn", { { "u", uidOf(who, "peer:despawn") } }); },
            "leave", [](NetTestPeer& p, sol::optional<std::string> reason) { p.S->Leave(reason.value_or("left")); },
            // a test peer hosting: send everyone to a level as GameSession's level.change does
            "level", [](NetTestPeer& p, const std::string& scene, sol::optional<std::string> entry) {
                return p.S->IsServer() && p.S->Send(NetSession::kAll, "$level", { { "s", scene }, { "e", entry.value_or("") } });
            },
            "simulate_loss", [](NetTestPeer& p, float share) { p.S->SimulateLoss(share); },
            "stats", [this](NetTestPeer& p) {
                const NetStats& s = p.S->Stats();
                return Lua->create_table_with("bytes_sent", (double)s.BytesSent, "bytes_received", (double)s.BytesReceived,
                    "resent", (double)s.Resent, "dropped", (double)s.Dropped);
            });
        net.set_function("test_peer", [this, checkKeys](sol::optional<std::string> name, sol::optional<sol::table> o) -> std::tuple<sol::object, sol::object> {
            std::string address = "127.0.0.1";
            int port = 0;
            bool host = false, verify = true;
            WsTls tls;
            if (o) {
                checkKeys(*o, { "address", "port", "host", "verify", "tls" }, "net.test_peer");
                address = (*o).get<sol::optional<std::string>>("address").value_or(address);
                port = (*o).get<sol::optional<int>>("port").value_or(0);
                host = (*o).get<sol::optional<bool>>("host").value_or(false);
                verify = (*o).get<sol::optional<bool>>("verify").value_or(true);
                tls.Certificate = (*o).get<sol::optional<std::string>>("tls").value_or("");
                if (!tls.Certificate.empty() && tls.Certificate != "self-signed" && !std::filesystem::u8path(tls.Certificate).is_absolute())
                    tls.Certificate = AssetDir + tls.Certificate;
            }
            const std::string peerName = name.value_or("Test peer");
            for (auto& q : TestPeers)                      // the same name: the one made before (after a level change)
                if (q->Name == peerName && q->S->GetStatus() != NetSession::Status::Offline)
                    return { sol::make_object(*Lua, q), sol::make_object(*Lua, sol::lua_nil) };
            if (!port && Host && Host->Network()) port = Host->Network()->Port();
            auto p = std::make_shared<NetTestPeer>();
            p->Name = peerName;
            p->S = std::make_unique<NetSession>();
            std::string err;
            const bool ok = host ? p->S->Host((uint16_t)std::clamp(port, 0, 65535), 8, peerName, err, true, &tls)
                                 : p->S->Join(address, (uint16_t)std::clamp(port, 0, 65535), peerName, err, 3.0f, verify);
            if (!ok) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, err) };
            TestPeers.push_back(p);
            return { sol::make_object(*Lua, p), sol::make_object(*Lua, sol::lua_nil) };
        });
    }

    void ScriptEngine::Impl::BindSaves() {
        sol::state& lua = *Lua;
        sol::table scene = lua["scene"];

        // ---- replays (Runtime/Replay.h, carried out by the host: GameSession)
        sol::table replay = lua.create_named_table("replay");
        auto call = [this](const std::string& op, const nlohmann::json& args) {
            if (!Host) throw std::runtime_error("replay." + op + ": replays need a game session");
            nlohmann::json r = Host->ReplayCall(op, args);
            if (r.is_object() && r.contains("error")) throw std::runtime_error("replay." + op + ": " + r["error"].get<std::string>());
            return r;
        };
        auto state = [call]() { return call("state", nlohmann::json::object()); };
        auto checkKeys = [](const sol::table& t, std::initializer_list<const char*> keys, const char* fn) {
            for (auto& [k, v] : t) {
                const std::string name = k.is<std::string>() ? k.as<std::string>() : "?";
                if (std::find_if(keys.begin(), keys.end(), [&](const char* x) { return name == x; }) == keys.end())
                    throw std::runtime_error(std::string(fn) + ": unknown key \"" + name + "\"");
            }
        };
        replay.set_function("record", [call]() { call("record", nlohmann::json::object()); return true; });
        replay.set_function("recording", [state]() { return state().value("mode", std::string()) == "recording"; });
        replay.set_function("stop_record", [this, call, checkKeys](sol::optional<sol::table> o) {
            nlohmann::json args = nlohmann::json::object();
            if (o) {
                checkKeys(*o, { "save", "meta" }, "replay.stop_record");
                if (sol::optional<std::string> s = (*o)["save"]) args["save"] = *s;
                if (sol::object m = (*o)["meta"]; m.valid()) args["meta"] = ToJson(m);
            }
            return FromJson(call("stop_record", args));
        });
        replay.set_function("save", [this, call](const std::string& name, sol::optional<sol::object> meta) {
            nlohmann::json args = { { "save", name } };
            if (meta && meta->valid()) args["meta"] = ToJson(*meta);
            return call("save", args).value("path", std::string());
        });
        replay.set_function("play", [call, checkKeys](const std::string& name, sol::optional<sol::table> o) {
            nlohmann::json args = { { "name", name } };
            if (o) {
                checkKeys(*o, { "speed", "tag", "from" }, "replay.play");
                if (sol::optional<double> s = (*o)["speed"]) args["speed"] = *s;
                if (sol::optional<std::string> t = (*o)["tag"]) args["tag"] = *t;
                if (sol::optional<double> f = (*o)["from"]) args["from"] = *f;
            }
            call("play", args);
            return true;
        });
        replay.set_function("playing", [state]() { return state().value("mode", std::string()) == "playing"; });
        replay.set_function("stop", [call]() { call("stop", nlohmann::json::object()); });
        replay.set_function("seek", [call](double t) { call("seek", { { "time", t } }); });
        replay.set_function("speed", [call](sol::optional<double> v) {
            return call("speed", v ? nlohmann::json{ { "speed", *v } } : nlohmann::json::object()).value("speed", 1.0);
        });
        replay.set_function("pause", [call, checkKeys](sol::optional<sol::object> o) {
            nlohmann::json args = { { "paused", true } };
            if (o && o->is<bool>()) args["paused"] = o->as<bool>();
            else if (o && o->is<sol::table>()) {
                sol::table t = o->as<sol::table>();
                checkKeys(t, { "for" }, "replay.pause");
                if (sol::optional<double> s = t["for"]) args["for"] = *s;
            }
            else if (o && o->valid() && o->get_type() != sol::type::lua_nil)
                throw std::runtime_error("replay.pause: give true / false or { for = seconds }");
            return call("pause", args).value("paused", false);
        });
        replay.set_function("resume", [call]() { call("pause", { { "paused", false } }); });
        replay.set_function("paused", [state]() { return state().value("paused", false); });
        replay.set_function("rewind", [call](sol::optional<sol::object> o) {
            nlohmann::json args = { { "rewinding", true } };
            if (o && o->is<bool>()) args["rewinding"] = o->as<bool>();
            else if (o && o->is<double>()) args["speed"] = o->as<double>();
            else if (o && o->is<sol::table>()) {
                sol::table t = o->as<sol::table>();
                for (auto& [k, v] : t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                    if (key != "by" && key != "speed") throw std::runtime_error("replay.rewind: unknown key \"" + key + "\"");
                }
                if (sol::optional<double> b = t["by"]) args["by"] = *b;
                if (sol::optional<double> s = t["speed"]) args["speed"] = *s;
            }
            else if (o && o->valid() && o->get_type() != sol::type::lua_nil)
                throw std::runtime_error("replay.rewind: give true / false, a speed or { by, speed }");
            return call("rewind", args).value("rewinding", false);
        });
        replay.set_function("rewinding", [state]() { return state().value("rewinding", false); });
        replay.set_function("history", [state]() {        // how far back rewinding can go, in seconds of the replay
            const nlohmann::json s = state();
            return std::make_tuple(s.value("history_from", 0.0), s.value("samples", 0));
        });
        replay.set_function("free_camera", [this, call, checkKeys](sol::optional<sol::object> o) {
            nlohmann::json args = nlohmann::json::object();
            if (o && o->is<bool>()) args["on"] = o->as<bool>();
            else if (o && o->is<sol::table>()) {
                sol::table t = o->as<sol::table>();
                checkKeys(t, { "on", "position", "yaw", "pitch", "fov" }, "replay.free_camera");
                if (sol::optional<bool> b = t["on"]) args["on"] = *b;
                if (sol::optional<glm::vec3> p = t["position"]) args["position"] = { p->x, p->y, p->z };
                if (sol::optional<double> v = t["yaw"]) args["yaw"] = *v;
                if (sol::optional<double> v = t["pitch"]) args["pitch"] = *v;
                if (sol::optional<double> v = t["fov"]) args["fov"] = *v;
            }
            else if (o && o->valid() && o->get_type() != sol::type::lua_nil)
                throw std::runtime_error("replay.free_camera: give true / false or a table");
            nlohmann::json r = call("free_camera", args);
            sol::table out = Lua->create_table();
            out["on"] = r.value("on", false);
            out["position"] = glm::vec3(r["position"][0].get<float>(), r["position"][1].get<float>(), r["position"][2].get<float>());
            out["yaw"] = r.value("yaw", 0.0); out["pitch"] = r.value("pitch", 0.0); out["fov"] = r.value("fov", 60.0);
            return out;
        });
        replay.set_function("fly", [call, checkKeys](sol::optional<sol::table> o) {
            nlohmann::json args = nlohmann::json::object();
            if (o) {
                checkKeys(*o, { "move", "look" }, "replay.fly");
                if (sol::optional<glm::vec3> m = (*o)["move"]) args["move"] = { m->x, m->y, m->z };
                else args["move"] = { 0, 0, 0 };
                if (sol::optional<sol::table> l = (*o)["look"]) args["look"] = { l->get<sol::optional<double>>(1).value_or(0.0), l->get<sol::optional<double>>(2).value_or(0.0) };
            }
            call("fly", args);
        });
        replay.set_function("time", [state]() { return state().value("time", 0.0); });
        replay.set_function("length", [state]() { return state().value("length", 0.0); });
        replay.set_function("frame", [state]() { return state().value("frame", 0); });
        replay.set_function("frames", [state]() { return state().value("frames", 0); });
        replay.set_function("desync", [this, state]() -> sol::object {
            const int d = state().value("desync", -1);
            return d < 0 ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, d);
        });
        replay.set_function("info", [this, state]() { return FromJson(state()); });
        replay.set_function("list", [this, call]() { return FromJson(call("list", nlohmann::json::object())["replays"]); });
        replay.set_function("delete", [call](const std::string& name) { return call("delete", { { "name", name } }).value("deleted", false); });
        scene.set_function("is_loading", [this]() { return Loading; });
        scene.set_function("find_uid", [this](int64_t uid) -> sol::object {
            const entt::entity h = ActiveScene->FindByID((uint64_t)uid);
            return h != entt::null ? MakeEntity(h) : sol::make_object(*Lua, sol::lua_nil);
        });

        // ---- video: the player's display and quality settings (Core/VideoSettings.h), through the app's VideoHost
        sol::table video = lua.create_named_table("video");
        video.set_function("available", [this]() { return Video != nullptr; });
        video.set_function("get", [this]() -> sol::object {
            if (!Video) return sol::make_object(*Lua, sol::lua_nil);
            const VideoSettings v = Video->GetVideo();
            sol::table t = Lua->create_table();
            t["fullscreen"] = v.Fullscreen;
            t["vsync"] = v.VSync;
            t["shadows"] = v.Shadows;
            t["ambient_occlusion"] = v.AmbientOcclusion;
            t["bloom"] = v.Bloom;
            t["volumetric_fog"] = v.VolumetricFog;
            t["antialiasing"] = std::string(AntiAliasingName(v.AntiAliasing));
            t["brightness"] = v.Brightness;
            t["render_scale"] = v.RenderScale;
            t["dynamic_resolution"] = v.DynamicResolution;
            t["target_fps"] = v.TargetFps;
            return t;
        });
        video.set_function("set", [this](const std::string& key, sol::object value) {
            if (!Video) return false;
            VideoSettings v = Video->GetVideo();
            auto flag = [&](bool& out) {
                if (!value.is<bool>()) throw std::runtime_error("video.set: " + key + " takes true or false");
                out = value.as<bool>();
            };
            if (key == "fullscreen") flag(v.Fullscreen);
            else if (key == "vsync") flag(v.VSync);
            else if (key == "shadows") flag(v.Shadows);
            else if (key == "ambient_occlusion") flag(v.AmbientOcclusion);
            else if (key == "bloom") flag(v.Bloom);
            else if (key == "volumetric_fog") flag(v.VolumetricFog);
            else if (key == "antialiasing") {
                const int mode = value.is<std::string>() ? AntiAliasingFromName(value.as<std::string>()) : -1;
                if (mode < 0) throw std::runtime_error("video.set: antialiasing takes \"off\", \"fxaa\" or \"taa\"");
                v.AntiAliasing = mode;
            }
            else if (key == "brightness") {
                if (value.get_type() != sol::type::number) throw std::runtime_error("video.set: brightness takes a number");
                v.Brightness = std::clamp((float)value.as<double>(), 0.5f, 2.0f);
            }
            else if (key == "render_scale") {
                if (value.get_type() != sol::type::number) throw std::runtime_error("video.set: render_scale takes a number");
                v.RenderScale = std::clamp((float)value.as<double>(), 0.5f, 1.0f);
            }
            else if (key == "dynamic_resolution") flag(v.DynamicResolution);
            else if (key == "target_fps") {
                if (value.get_type() != sol::type::number) throw std::runtime_error("video.set: target_fps takes a number");
                v.TargetFps = std::clamp((int)std::lround(value.as<double>()), 30, 240);
            }
            else throw std::runtime_error("video.set: unknown setting '" + key + "'");
            Video->SetVideo(v);
            return true;
        });

        // ---- prefs: the game's own player options, in the settings file's "prefs" key
        sol::table prefs = lua.create_named_table("prefs");
        prefs.set_function("get", [this](const std::string& key, sol::object def) -> sol::object {
            auto it = Prefs.find(key);
            if (it == Prefs.end()) return def;
            if (it->is_boolean()) return sol::make_object(*Lua, it->get<bool>());
            if (it->is_number()) return sol::make_object(*Lua, it->get<double>());
            if (it->is_string()) return sol::make_object(*Lua, it->get<std::string>());
            return def;
        });
        prefs.set_function("set", [this](const std::string& key, sol::object value) {
            nlohmann::json v;
            switch (value.get_type()) {
                case sol::type::boolean: v = value.as<bool>(); break;
                case sol::type::number: v = value.as<double>(); break;
                case sol::type::string: v = value.as<std::string>(); break;
                case sol::type::lua_nil: case sol::type::none: break;
                default: throw std::runtime_error("prefs.set: '" + key + "' takes a boolean, number or string");
            }
            if (v.is_null()) Prefs.erase(key); else Prefs[key] = v;
            if (!SettingsFile.empty()) WriteSettingsSection(SettingsFile, "prefs", Prefs);
        });

        sol::table saves = lua.create_named_table("saves");
        // saves.save(slot [, name] [, meta]): meta = any table shown by saves.list / saves.info without loading
        saves.set_function("save", [this](const std::string& slot, sol::optional<std::string> name, sol::optional<sol::table> meta) {
            std::string error = "saving is not available here";
            const nlohmann::json m = meta ? ToJson(sol::object(*meta)) : nlohmann::json();
            const bool ok = Host && Host->SaveGame(slot, name.value_or(slot), m, error);
            return std::make_tuple(ok, ok ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, error));
        });
        saves.set_function("load", [this](const std::string& slot) { return Host && Host->RequestLoad(slot); });
        saves.set_function("delete", [this](const std::string& slot) { return Host && Host->DeleteSave(slot); });
        saves.set_function("list", [this]() {
            return Host ? FromJson(Host->ListSaves()) : sol::make_object(*Lua, Lua->create_table());
        });
        saves.set_function("info", [this](const std::string& slot) -> sol::object {   // one entry of saves.list, nil if none
            if (Host) for (const auto& s : Host->ListSaves()) if (s.value("slot", std::string()) == slot) return FromJson(s);
            return sol::make_object(*Lua, sol::lua_nil);
        });
        saves.set_function("exists", [this](const std::string& slot) {
            if (!Host) return false;
            for (const auto& s : Host->ListSaves()) if (s.value("slot", std::string()) == slot) return true;
            return false;
        });


        // Save migration: saves.version(n) = this game's save data version (saves record it); saves.migration(from, fn)
        // = the step from `from` to from + 1: fn(save, from) changes save.game / save.meta / save.levels[scene].shared /
        // .scripts in place (or returns a new table). Run when an older save loads, before the old level's scripts stop.
        saves.set_function("version", [this](sol::optional<int> v) {
            if (v) {
                if (*v < 0) throw std::runtime_error("saves.version: 0 or more");
                SaveVersion = *v;
            }
            return SaveVersion;
        });
        saves.set_function("migration", [this](int from, sol::protected_function fn) {
            if (from < 0) throw std::runtime_error("saves.migration: the version it starts from is 0 or more");
            if (!fn.valid()) throw std::runtime_error("saves.migration: a function(save, from)");
            Migrations[from] = fn;
        });
        saves.set_function("migrations", [this]() {    // the versions that have a step, in order
            sol::table t = Lua->create_table();
            int i = 1;
            for (auto& [v, fn] : Migrations) t[i++] = v;
            return t;
        });
        // saves.migrate(slot | save table, [from]) -> the script data a load would get after the steps (tests, tools);
        // nil + the error. A table is { game, meta, levels = { [scene] = { shared, scripts } } } at version `from`.
        saves.set_function("migrate", [this](sol::object what, sol::optional<int> from) -> std::tuple<sol::object, sol::object> {
            nlohmann::json save;
            int start = from.value_or(0);
            if (what.is<std::string>()) {
                if (!Host) throw std::runtime_error("saves.migrate: saving is not available here");
                const std::string slot = what.as<std::string>();
                bool found = false;
                for (const auto& s : Host->ListSaves()) if (s.value("slot", std::string()) == slot) { found = true; if (!from) start = s.value("game_version", 0); }
                if (!found) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "no save " + slot) };
                save = Host->ReadSave(slot);
                if (save.is_null()) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "can't read save " + slot) };
            }
            else if (what.is<sol::table>()) {
                RawEntities = true;
                const nlohmann::json view = ToJson(what);
                RawEntities = false;
                // the same shape as a save file, so MigrateSave reads it alike
                save = { { "game", view.value("game", nlohmann::json::object()) }, { "level", "" }, { "visited", nlohmann::json::object() } };
                if (view.contains("meta")) save["meta"] = view["meta"];
                if (auto lv = view.find("levels"); lv != view.end() && lv->is_object())
                    for (auto& [k, v] : lv->items()) save["visited"][k] = v;
            }
            else throw std::runtime_error("saves.migrate: a slot name or a save table");
            std::string error;
            nlohmann::json out;
            if (!MigrateView(save, start, out, error)) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, error) };
            RawEntities = true;
            sol::object o = FromJson(out);
            RawEntities = false;
            return { o, sol::make_object(*Lua, sol::lua_nil) };
        });

        sol::table level = lua.create_named_table("level");
        level.set_function("change", [this](const std::string& file, sol::optional<std::string> entry, sol::optional<sol::table> opts) {
            if (!Host) throw std::runtime_error("level.change is not available here");
            std::vector<uint64_t> carry;
            if (opts) {
                if (auto list = opts->get<sol::optional<sol::table>>("carry"))
                    for (const auto& [k, v] : *list)
                        if (v.is<ScriptEntity>() && v.as<ScriptEntity>().Valid())
                            carry.push_back(ActiveScene->GetID(v.as<ScriptEntity>().Handle));
            }
            Host->RequestLevel(file, entry.value_or(std::string()), carry);
        });
        level.set_function("current", [this]() { return Host ? Host->CurrentLevel() : std::string(); });
        level.set_function("entry", [this]() -> sol::object {
            const std::string e = Host ? Host->LevelEntry() : std::string();
            return e.empty() ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, e);
        });
        level.set_function("play_time", [this]() { return Host ? Host->PlayTime() : 0.0f; });
        level.set_function("arrived", [this]() { return Host && Host->Arrived(); });
        level.set_function("preload", [this](const std::string& file) {
            if (!Host) throw std::runtime_error("level.preload is not available here");
            return Host->PreloadLevel(file);
        });
        level.set_function("loading_screen", [this]() { return Host ? Host->LoadingScreenAlpha() : 0.0f; });
        level.set_function("loading", [this]() -> sol::object {
            const float p = Host ? Host->LevelLoading() : -1.0f;
            return p < 0.0f ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, p);
        });

        // ---- events: one script (or a dialogue) tells every script something happened
        sol::table events = lua.create_named_table("events");
        events.set_function("emit", [this](const std::string& name, sol::optional<sol::object> data) {
            if (Events.size() >= 1024) throw std::runtime_error("events.emit: too many events this frame (an endless loop?)");
            Events.push_back({ name, data ? *data : sol::make_object(*Lua, sol::lua_nil) });
        });

        // ---- sequences (Runtime/Sequence.h): play(name | path | table [, { speed, start, loop, restore_camera, bindings =
        // { TrackTarget = entity } }]) -> id; name "intro" = Sequences/intro.json; sequence_started / sequence_ended events
        sol::table seqT = lua.create_named_table("sequence");
        auto seqPath = [](const std::string& n) {
            return n.find('/') == std::string::npos && n.find(".json") == std::string::npos ? "Sequences/" + n + ".json" : n;
        };
        auto seqId = [this, seqPath](sol::object o) -> std::vector<int> {   // an id, a sequence name / path, or nil = all
            if (o.is<int>()) return Sequences.IsPlaying(o.as<int>()) ? std::vector<int>{ o.as<int>() } : std::vector<int>{};
            std::vector<int> out;
            const bool all = !o.valid() || o.get_type() == sol::type::lua_nil;
            const std::string name = o.is<std::string>() ? seqPath(o.as<std::string>()) : std::string();
            for (int id : Sequences.Ids()) if (all || *Sequences.NameOf(id) == name) out.push_back(id);
            return out;
        };
        seqT.set_function("play", [this, seqPath](sol::object what, sol::optional<sol::table> opts) -> int {
            std::shared_ptr<const Sequence> seq;
            std::string name;
            if (what.is<std::string>()) {
                name = seqPath(what.as<std::string>());
                seq = LoadSequence(name);
            }
            else if (what.is<sol::table>()) {
                auto s = std::make_shared<Sequence>();
                std::string err;
                if (!SequenceFromJson(ToJson(what), *s, &err)) throw std::runtime_error("sequence.play: " + err);
                seq = s;
                name = opts ? opts->get<sol::optional<std::string>>("name").value_or("(table)") : "(table)";
            }
            else throw std::runtime_error("sequence.play: a name, a path or a table");
            SequencePlayer::Options o;
            if (opts) {
                const sol::table& t = *opts;
                o.Speed = t.get<sol::optional<float>>("speed").value_or(1.0f);
                o.Start = t.get<sol::optional<float>>("start").value_or(0.0f);
                o.Loop = t.get<sol::optional<bool>>("loop").value_or(false);
                o.RestoreCamera = t.get<sol::optional<bool>>("restore_camera").value_or(true);
                if (auto b = t.get<sol::optional<sol::table>>("bindings"))
                    for (auto& [k, v] : *b) {
                        if (!k.is<std::string>() || !v.is<ScriptEntity>()) throw std::runtime_error("sequence.play: bindings are name = entity");
                        o.Bindings[k.as<std::string>()] = v.as<ScriptEntity>().Handle;
                    }
            }
            return PlaySequence(seq, name, o);
        });
        seqT.set_function("stop", [this, seqId](sol::object o) {
            int n = 0;
            for (int id : seqId(o)) n += Sequences.Stop(id, *ActiveScene) ? 1 : 0;
            return n;
        });
        seqT.set_function("pause", [this](int id) { return Sequences.SetPaused(id, true); });
        seqT.set_function("resume", [this](int id) { return Sequences.SetPaused(id, false); });
        seqT.set_function("paused", [this](int id) { return Sequences.Paused(id); });
        seqT.set_function("seek", [this](int id, float t) { return Sequences.Seek(id, t, *ActiveScene); });
        seqT.set_function("set_speed", [this](int id, float v) { return Sequences.SetSpeed(id, v); });
        seqT.set_function("playing", [this, seqId](sol::object o) { return !seqId(o).empty(); });
        seqT.set_function("time", [this, seqId](sol::object o) -> float {
            const auto ids = seqId(o);
            return ids.empty() ? -1.0f : Sequences.Time(ids.front());
        });
        seqT.set_function("length", [this, seqPath, seqId](sol::object o) -> float {
            if (o.is<std::string>()) return LoadSequence(seqPath(o.as<std::string>()))->Length;
            const auto ids = seqId(o);
            return ids.empty() ? -1.0f : Sequences.Length(ids.front());
        });
        seqT.set_function("list", [this]() {
            sol::table out = Lua->create_table();
            int n = 1;
            for (int id : Sequences.Ids()) out[n++] = Lua->create_table_with("id", id, "name", *Sequences.NameOf(id), "time", Sequences.Time(id));
            return out;
        });
        // Recording (SequenceRecorder): record(entity | { entities } [, { rate }]) -> id; recording(id) -> seconds or nil;
        // stop_record(id [, { save = name | path, position_tolerance, angle_tolerance }]) -> { tracks, keys, samples,
        // length, path } (saved as a sequence file when asked; tracks target the entities' names)
        seqT.set_function("record", [this](sol::object targets, sol::optional<sol::table> opts) {
            std::vector<entt::entity> list;
            if (targets.is<ScriptEntity>()) list.push_back(targets.as<ScriptEntity>().Handle);
            else if (targets.is<sol::table>()) {
                for (auto& [k, v] : targets.as<sol::table>()) {
                    if (!v.is<ScriptEntity>()) throw std::runtime_error("sequence.record: the list holds something that isn't an entity");
                    list.push_back(v.as<ScriptEntity>().Handle);
                }
            }
            else throw std::runtime_error("sequence.record: give an entity or a list of entities");
            float rate = 30.0f;
            if (opts) for (auto& [key, v] : *opts) {
                const std::string name = key.as<std::string>();
                if (name == "rate") rate = v.as<float>();
                else throw std::runtime_error("sequence.record: unknown option \"" + name + "\"");
            }
            const int id = StartRecording(list, rate);
            if (id == 0) throw std::runtime_error("sequence.record: no entity to record");
            return id;
        });
        seqT.set_function("recording", [this](int id) -> sol::optional<float> {
            auto it = Recorders.find(id);
            if (it == Recorders.end() || !it->second.Active()) return sol::nullopt;
            return it->second.Time();
        });
        seqT.set_function("stop_record", [this, seqPath](int id, sol::optional<sol::table> opts) -> sol::object {
            auto it = Recorders.find(id);
            if (it == Recorders.end()) return sol::make_object(*Lua, sol::lua_nil);
            float posTol = 0.01f, angTol = 0.5f;
            std::string save;
            if (opts) for (auto& [key, v] : *opts) {
                const std::string name = key.as<std::string>();
                if (name == "save") save = v.as<std::string>();
                else if (name == "position_tolerance") posTol = v.as<float>();
                else if (name == "angle_tolerance") angTol = v.as<float>();
                else throw std::runtime_error("sequence.stop_record: unknown option \"" + name + "\"");
            }
            const size_t samples = it->second.Samples();
            const float length = it->second.Time();
            Sequence s;
            s.Length = std::max(length, 0.1f);
            s.Tracks = it->second.Finish(posTol, angTol);
            Recorders.erase(it);
            int keys = 0;
            for (const auto& t : s.Tracks) keys += (int)t.Keys.size();
            sol::table out = Lua->create_table_with("tracks", (int)s.Tracks.size(), "keys", keys, "samples", (int)samples, "length", length);
            if (!save.empty()) {
                const std::string path = seqPath(save);
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(AssetDir + path).parent_path(), ec);
                if (!SaveSequenceFile(AssetDir + path, s)) throw std::runtime_error("sequence.stop_record: can't write " + path);
                out["path"] = path;
            }
            return sol::make_object(*Lua, out);
        });

        // ---- data files: any JSON under Assets as a Lua table (dialogues, item tables, quest lists)
        sol::table dataT = lua.create_named_table("data");
        dataT.set_function("load", [this](const std::string& path) -> std::tuple<sol::object, sol::object> {
            std::ifstream in(Mounts::File(AssetDir, Localization::Get().AssetPath(path)));   // the language's copy if there is one
            if (!in) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "can't open " + path) };
            try {
                nlohmann::json j;
                in >> j;
                return { FromJson(j), sol::make_object(*Lua, sol::lua_nil) };
            }
            catch (const std::exception& ex) {
                return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, path + ": " + ex.what()) };
            }
        });

        // ---- loc: the game's text in the player's language (Runtime/Localization; UI text also takes {@key})
        // profiler.*: the engine's section timings (Core/Profiler), for scripts that measure themselves and for tests
        sol::table prof = lua.create_named_table("profiler");
        prof.set_function("enabled", [](sol::optional<bool> on) {
            if (on) Profiler::SetEnabled(*on);
            return Profiler::Enabled();
        });
        prof.set_function("frames", []() { return (double)Profiler::Frames(); });
        prof.set_function("frame_ms", []() { return Profiler::FrameAvgMs(); });
        prof.set_function("frame_times", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (float f : Profiler::FrameTimes()) t[i++] = f;
            return t;
        });
        auto scopeTable = [this](const std::vector<Profiler::Scope>& all, const Profiler::Scope& s) {
            sol::table t = Lua->create_table();
            t["name"] = std::string(s.Name);
            t["parent"] = s.Parent >= 0 ? sol::make_object(*Lua, std::string(all[(size_t)s.Parent].Name)) : sol::make_object(*Lua, sol::lua_nil);
            t["depth"] = s.Depth;
            t["avg"] = s.AvgMs;
            t["max"] = s.MaxMs;
            t["last"] = s.LastMs;
            t["calls"] = s.Calls;
            t["allocs"] = s.AvgAllocs;
            t["last_allocs"] = s.LastAllocs;
            return t;
        };
        prof.set_function("scopes", [this, scopeTable]() {
            sol::table t = Lua->create_table();
            const auto all = Profiler::Scopes();
            int i = 1;
            for (const auto& s : all) t[i++] = scopeTable(all, s);
            return t;
        });
        // scope(name [, parent]): the first scope of that name (under that parent), or nil
        prof.set_function("scope", [this, scopeTable](const std::string& name, sol::optional<std::string> parent) -> sol::object {
            const auto all = Profiler::Scopes();
            for (const auto& s : all) {
                if (name != s.Name) continue;
                if (parent && (s.Parent < 0 || *parent != all[(size_t)s.Parent].Name)) continue;
                return scopeTable(all, s);
            }
            return sol::lua_nil;
        });
        prof.set_function("gpu", [this]() {
            sol::table t = Lua->create_table();
            for (const auto& g : Profiler::GpuStages()) t[std::string(g.Name)] = g.AvgMs;
            return t;
        });
        prof.set_function("reset", []() { Profiler::Reset(); });
        prof.set_function("report", []() { return Profiler::Report(); });
        // Spike capture: spike_threshold([ms | "auto" | 0 / false]) -> the setting (ms, "auto" or 0)
        prof.set_function("spike_threshold", [this](sol::optional<sol::object> v) -> sol::object {
            if (v && v->valid() && v->get_type() != sol::type::lua_nil) {
                if (v->is<std::string>()) {
                    if (v->as<std::string>() != "auto") throw std::runtime_error("spike_threshold: a number of ms, \"auto\" or 0");
                    Profiler::SetSpikeThreshold(Profiler::kAutoSpikes);
                }
                else if (v->is<bool>()) Profiler::SetSpikeThreshold(v->as<bool>() ? Profiler::kAutoSpikes : 0.0f);
                else if (v->get_type() == sol::type::number) Profiler::SetSpikeThreshold(std::max(0.0f, v->as<float>()));
                else throw std::runtime_error("spike_threshold: a number of ms, \"auto\" or 0");
            }
            const float t = Profiler::SpikeThreshold();
            return t < 0.0f ? sol::make_object(*Lua, std::string("auto")) : sol::make_object(*Lua, t);
        });
        // clock(): seconds on a steady wall clock (for timing a piece of script; scene.real_time only moves once a frame)
        prof.set_function("clock", []() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); });
        prof.set_function("spike_limit", []() { return Profiler::SpikeLimit(); });
        prof.set_function("spike_count", []() { return (double)Profiler::SpikeCount(); });
        auto spikeTable = [this](const Profiler::Spike& sp) {
            sol::table t = Lua->create_table();
            t["frame"] = (double)sp.Frame;
            t["ms"] = sp.Ms;
            t["avg"] = sp.AvgMs;
            t["seconds"] = sp.Seconds;
            sol::table scopes = Lua->create_table();
            int i = 1;
            for (const auto& s : sp.Scopes) {
                sol::table st = Lua->create_table();
                st["name"] = std::string(s.Name);
                st["parent"] = s.Parent >= 0 ? sol::make_object(*Lua, std::string(sp.Scopes[(size_t)s.Parent].Name)) : sol::make_object(*Lua, sol::lua_nil);
                st["depth"] = s.Depth;
                st["ms"] = s.Ms;
                st["calls"] = s.Calls;
                st["allocs"] = s.Allocs;
                scopes[i++] = st;
            }
            t["scopes"] = scopes;
            t["report"] = Profiler::SpikeReport(sp);
            return t;
        };
        prof.set_function("spikes", [this, spikeTable]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (const auto& sp : Profiler::Spikes()) t[i++] = spikeTable(sp);
            return t;
        });
        prof.set_function("worst_spike", [this, spikeTable]() -> sol::object {
            Profiler::Spike sp;
            if (!Profiler::WorstSpike(sp)) return sol::lua_nil;
            return spikeTable(sp);
        });
        prof.set_function("clear_spikes", []() { Profiler::ClearSpikes(); });
        // threads(): { name, main, alive, busy, avg, events } per thread that timed something (Main first)
        prof.set_function("threads", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (const auto& th : Profiler::Threads()) {
                sol::table r = Lua->create_table();
                r["name"] = th.Name; r["main"] = th.Main; r["alive"] = th.Alive;
                r["busy"] = th.BusyMs; r["avg"] = th.AvgBusyMs; r["events"] = th.Events;
                t[i++] = r;
            }
            return t;
        });
        // timeline([back]): a kept frame (0 = the last) = { frame, ms, seconds, threads = { { name, main, busy,
        // events = { { name, start, ms, depth, allocs, open } } } } }, or nil
        prof.set_function("timeline", [this](sol::optional<int> back) -> sol::object {
            Profiler::Timeline tl;
            if (!Profiler::GetTimeline(back.value_or(0), tl)) return sol::lua_nil;
            sol::table t = Lua->create_table();
            t["frame"] = (double)tl.Frame; t["ms"] = tl.Ms; t["seconds"] = tl.Seconds;
            sol::table rows = Lua->create_table();
            int i = 1;
            for (const auto& row : tl.Rows) {
                sol::table r = Lua->create_table();
                r["name"] = row.Thread; r["main"] = row.Main; r["busy"] = row.BusyMs;
                sol::table evs = Lua->create_table();
                int j = 1;
                for (const auto& e : row.Events) {
                    sol::table ev = Lua->create_table();
                    ev["name"] = std::string(e.Name); ev["start"] = e.Start; ev["ms"] = e.Ms; ev["depth"] = e.Depth;
                    ev["allocs"] = e.Allocs; ev["open"] = e.Open;
                    evs[j++] = ev;
                }
                r["events"] = evs;
                rows[i++] = r;
            }
            t["threads"] = rows;
            return t;
        });
        prof.set_function("timeline_count", []() { return Profiler::TimelineCount(); });
        // memory(): C++ allocations = { live, peak, allocs, frees, bytes (since start), frame_allocs, frame_frees,
        // frame_bytes, avg_allocs, avg_bytes, gpu_used / gpu_total (KB; NVIDIA desktop only, else nil) }
        prof.set_function("memory", [this]() {
            const Profiler::Memory m = Profiler::GetMemory();
            sol::table t = Lua->create_table();
            t["live"] = (double)m.Live; t["peak"] = (double)m.Peak;
            t["allocs"] = (double)m.Allocs; t["frees"] = (double)m.Frees; t["bytes"] = (double)m.Bytes;
            t["frame_allocs"] = m.FrameAllocs; t["frame_frees"] = m.FrameFrees; t["frame_bytes"] = (double)m.FrameBytes;
            t["avg_allocs"] = m.AvgAllocs; t["avg_bytes"] = m.AvgBytes;
            int64_t used = 0, total = 0;
            if (QueryGpuMemory(used, total)) { t["gpu_used"] = (double)used; t["gpu_total"] = (double)total; }
            return t;
        });
        prof.set_function("alloc_history", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (float f : Profiler::AllocHistory()) t[i++] = f;
            return t;
        });
        // thread_allocs(): this thread's C++ allocations so far (bracket a piece of script with two calls)
        prof.set_function("thread_allocs", []() { return (double)Profiler::ThreadAllocs(); });

        sol::table loc = lua.create_named_table("loc");
        // loc.get(key, vars): vars.n (a number) picks a plural form; loc.plural(key, n, vars) the same with n given
        auto locText = [this](const std::string& key, sol::optional<double> n, sol::optional<sol::table> vars) {
            const Localization& l = Localization::Get();
            const std::string* s = n ? l.FindPlural(key, *n) : l.Find(key);
            std::string text = s ? *s : key;
            std::unordered_map<std::string, std::string> v;
            sol::function tostr = (*Lua)["tostring"];
            if (n) {                                          // whole numbers without ".0"
                char buf[48];
                if (*n == std::floor(*n) && std::fabs(*n) < 1e15) std::snprintf(buf, sizeof buf, "%lld", (long long)*n);
                else std::snprintf(buf, sizeof buf, "%g", *n);
                v["n"] = buf;
            }
            if (vars) for (auto& [k, val] : *vars) if (k.is<std::string>()) v[k.as<std::string>()] = tostr(val).get<std::string>();
            return Localization::Format(text, v);
        };
        loc.set_function("get", [locText](const std::string& key, sol::optional<sol::table> vars) {
            sol::optional<double> n;
            if (vars) { sol::object o = (*vars)["n"]; if (o.is<double>()) n = o.as<double>(); }
            return locText(key, n, vars);
        });
        loc.set_function("plural", [locText](const std::string& key, double n, sol::optional<sol::table> vars) { return locText(key, n, vars); });
        loc.set_function("is_plural", [](const std::string& key) { return Localization::Get().IsPlural(key); });
        loc.set_function("plural_category", [](double n, sol::optional<std::string> lang) {
            return std::string(Localization::PluralCategory(lang.value_or(Localization::Get().Language()), n));
        });
        loc.set_function("asset", [](const std::string& path) { return Localization::Get().AssetPath(path); });
        loc.set_function("has", [](const std::string& key) { return Localization::Get().Find(key) != nullptr; });
        loc.set_function("expand", [](const std::string& text) { return Localization::Get().Expand(text); });
        loc.set_function("language", []() { return Localization::Get().Language(); });
        loc.set_function("default_language", []() { return Localization::Get().DefaultLanguage(); });
        // "rtl" for languages written right to left (ar, he, fa, ur...), else "ltr"; the current language by default
        loc.set_function("direction", [](sol::optional<std::string> lang) {
            return std::string(TextShaping::IsRtlLanguage(lang.value_or(Localization::Get().Language())) ? "rtl" : "ltr");
        });
        loc.set_function("set_language", [this](const std::string& code) {
            Localization& l = Localization::Get();
            const std::string before = l.Language();
            if (!l.SetLanguage(code)) return false;
            if (before != code && Events.size() < 1024)       // every script's on_event gets "language_changed"
                Events.push_back({ "language_changed", sol::make_object(*Lua, Lua->create_table_with("language", code, "previous", before)) });
            return true;
        });
        loc.set_function("languages", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (const auto& [code, name] : Localization::Get().Languages()) t[i++] = Lua->create_table_with("code", code, "name", name);
            return t;
        });

        BindDatabase();             // db.*, e.npc, e.pickup, scene.spawn_npc / spawn_pickup / pickups / npcs
        BindQuests();               // quest.*
        BindMaterials();            // material.get / set / exists
        BindUIDocuments();          // ui.show
        BindBehaviors();            // e.behavior, e:add_behavior, behavior.*
    }

    // ---------------------------------------------------------------- game database, NPCs, pickups

    // ---------------------------------------------------------------- ui.show: layouts from the UI Editor
    namespace {
        void SetChunkEnv(const sol::protected_function& f, const sol::table& env) {   // a loaded chunk's _ENV (first upvalue)
            lua_State* L = f.lua_state();
            f.push();
            env.push();
            if (!lua_setupvalue(L, -2, 1)) lua_pop(L, 1);
            lua_pop(L, 1);
        }

        // A layout's expressions, run in one environment (made per ui.show call)
        class LuaUIEval final : public UIDocEvaluator {
        public:
            LuaUIEval(ScriptEngine::Impl& m, sol::table env, std::string path) : M(m), Env(std::move(env)), Path(std::move(path)) {}

            std::string Text(const std::string& text) override {
                std::string out;
                size_t i = 0;
                while (i < text.size()) {
                    const size_t start = text.find("{=", i);
                    if (start == std::string::npos) { out += text.substr(i); break; }
                    const size_t end = text.find('}', start + 2);
                    if (end == std::string::npos) { out += text.substr(i); break; }
                    out += text.substr(i, start - i);
                    const auto v = Eval(text.substr(start + 2, end - start - 2), true);
                    out += v ? ToString(*v) : std::string("?");
                    i = end + 1;
                }
                return out;
            }
            bool Bool(const std::string& expr, bool fallback) override {
                const auto v = Eval(expr, true);
                if (!v) return fallback;                          // failed (reported once)
                if (!v->valid()) return false;                    // nil
                return v->get_type() != sol::type::lua_nil && v->get_type() != sol::type::none &&
                       !(v->get_type() == sol::type::boolean && !v->as<bool>());
            }
            float Number(const std::string& expr, float fallback) override {
                const auto v = Eval(expr, true);
                return v && v->valid() && v->get_type() == sol::type::number ? v->as<float>() : fallback;
            }
            int BeginRepeat(const std::string& expr) override {
                Frame f;
                f.Index = Env.raw_get<sol::object>("index");
                f.Item = Env.raw_get<sol::object>("item");
                const auto v = Eval(expr, true);
                int n = 0;
                if (v && v->valid() && v->get_type() == sol::type::number) n = (int)v->as<double>();
                else if (v && v->valid() && v->get_type() == sol::type::table) { f.List = v->as<sol::table>(); n = (int)f.List.size(); }
                Stack.push_back(std::move(f));
                return n;
            }
            void SetRepeat(int index) override {
                if (Stack.empty()) return;
                const Frame& f = Stack.back();
                Env.raw_set("index", index);
                if (f.List.valid()) Env.raw_set("item", f.List.raw_get<sol::object>(index));
                else Env.raw_set("item", sol::lua_nil);
            }
            void EndRepeat() override {
                if (Stack.empty()) return;
                Env.raw_set("index", Stack.back().Index);
                Env.raw_set("item", Stack.back().Item);
                Stack.pop_back();
            }
            void Run(const std::string& code) override { Eval(code, false); }
            void Event(const std::string& name, const UINode& node, int index) override;

        private:
            struct Frame { sol::object Index, Item; sol::table List; };
            ScriptEngine::Impl& M;
            sol::table Env;
            std::string Path;
            std::vector<Frame> Stack;

            std::optional<sol::object> Eval(const std::string& code, bool expression);   // nullopt: it failed
            static std::string ToString(const sol::object& v) {
                if (!v.valid()) return "";                    // nil
                switch (v.get_type()) {
                case sol::type::lua_nil: case sol::type::none: return "";
                case sol::type::number: {
                    const double d = v.as<double>();
                    char buf[64];
                    if (std::floor(d) == d && std::abs(d) < 1e15) std::snprintf(buf, sizeof buf, "%lld", (long long)d);
                    else std::snprintf(buf, sizeof buf, "%g", d);
                    return buf;
                }
                case sol::type::string: return v.as<std::string>();
                case sol::type::boolean: return v.as<bool>() ? "true" : "false";
                default: {
                    sol::state_view lua(v.lua_state());
                    sol::protected_function ts = lua["tostring"];
                    auto r = ts(v);
                    return r.valid() ? r.get<std::string>() : "?";
                }
                }
            }
        };
    }

    // A chunk is compiled once per text (with no environment) and pointed at this call's environment each time
    std::optional<sol::object> LuaUIEval::Eval(const std::string& code, bool expression) {
        sol::state& lua = *M.Lua;
        const std::string key = (expression ? "e:" : "s:") + code;
        auto it = M.UICode.find(key);
        if (it == M.UICode.end()) {
            sol::load_result chunk = lua.load(expression ? "return " + code : code, "=" + Path, sol::load_mode::text);
            if (!chunk.valid()) {
                sol::error err = chunk;
                if (M.UICodeFailed.insert(Path + "|" + key).second) M.ReportError("ui " + Path + ": " + err.what());
                M.UICode[key] = sol::protected_function();
                return std::nullopt;
            }
            it = M.UICode.emplace(key, chunk.get<sol::protected_function>()).first;
        }
        if (!it->second.valid()) return std::nullopt;
        SetChunkEnv(it->second, Env);
        sol::protected_function_result r = it->second();
        if (!r.valid()) {
            sol::error err = r;
            if (M.UICodeFailed.insert(Path + "|" + key).second) M.ReportError("ui " + Path + " (" + code + "): " + err.what());
            return std::nullopt;
        }
        if (r.return_count() == 0) return sol::make_object(lua, sol::lua_nil);
        return r.get<sol::object>(0);
    }

    void LuaUIEval::Event(const std::string& name, const UINode& node, int index) {
        if (M.Events.size() >= 1024) return;
        sol::table data = M.Lua->create_table_with("ui", Path, "widget", node.Name, "index", index);
        M.Events.push_back({ name, data });
    }

    void ScriptEngine::Impl::BindUIDocuments() {
        sol::state& lua = *Lua;
        // vars first, then the script's own globals (which fall back to the shared ones); assignments go to the script
        UIProxy = lua.safe_script(R"(
            return function(vars, env)
                return setmetatable({}, {
                    __index = function(_, k)
                        if vars ~= nil then local v = vars[k]; if v ~= nil then return v end end
                        return env[k]
                    end,
                    __newindex = env })
            end)").get<sol::protected_function>();

        sol::table ui = lua["ui"];
        ui.set_function("show", [this](sol::this_environment te, const std::string& path, sol::optional<sol::table> opts)
            -> std::tuple<sol::object, int> {
            sol::object none = sol::make_object(*Lua, sol::lua_nil);
            if (!Resources.LoadUIDocument) return { none, 0 };
            auto doc = Resources.LoadUIDocument(path);
            if (!doc) return { none, 0 };
            sol::table callerEnv = te ? sol::table(static_cast<sol::environment&>(te)) : sol::table(Lua->globals());
            sol::object vars = opts ? opts->get<sol::object>("vars") : none;
            auto made = UIProxy(vars, callerEnv);
            if (!made.valid()) return { none, 0 };
            sol::table env = made.get<sol::table>();
            const std::string id = opts ? opts->get<sol::optional<std::string>>("id").value_or(path) : path;
            LuaUIEval eval(*this, env, path);
            const UIDocResult r = DrawUIDocument(UIC, *doc, eval, id, UI);
            if (r.Clicked.empty()) return { none, 0 };
            return { sol::make_object(*Lua, r.Clicked), r.Index };
        });
    }

    void ScriptEngine::Impl::RefreshDatabase() {
        auto db = Resources.LoadDatabase ? Resources.LoadDatabase() : nullptr;
        if (!db) db = std::make_shared<GameDatabase>();
        if (db != Db) { Db = db; DbJson = Db->ToJson(); }
    }

    NpcComponent& ScriptEngine::Impl::Npc(const ScriptEntity& e) {
        auto& n = e.Get<NpcComponent>();
        if (!n.Ready) Characters::Prepare(n, DB(), Rng);
        return n;
    }

    void ScriptEngine::Impl::PrepareNpcs(Scene& scene) {
        for (auto [e, n] : scene.Registry().view<NpcComponent>().each())
            if (!n.Ready) Characters::Prepare(n, DB(), Rng);
    }

    void ScriptEngine::Impl::TickNpcs(Scene& scene, float dt) {
        std::vector<entt::entity> died;
        for (auto [e, n] : scene.Registry().view<NpcComponent>().each())
            if (n.Ready && Characters::Tick(n, DB(), dt)) died.push_back(e);
        for (entt::entity e : died) Kill(e);
    }

    sol::object ScriptEngine::Impl::Record(const char* table, const std::string& id) {
        if (auto it = DbJson.find(table); it != DbJson.end())
            for (const auto& r : *it)
                if (r.value("id", std::string()) == id) return FromJson(r);
        return sol::make_object(*Lua, sol::lua_nil);
    }

    void ScriptEngine::Impl::Outcome(entt::entity h, const std::string& item, const Characters::Outcome& o) {
        for (const auto& [name, amount] : o.Events)
            Events.push_back({ name, sol::make_object(*Lua, Lua->create_table_with("entity", Wrap(h), "item", item, "amount", amount)) });
        if (o.Died) Kill(h);
    }

    void ScriptEngine::Impl::Kill(entt::entity h) {
        auto& reg = ActiveScene->Registry();
        if (!reg.valid(h) || !reg.all_of<NpcComponent>(h)) return;
        auto& n = reg.get<NpcComponent>(h);
        if (!n.Ready) Characters::Prepare(n, DB(), Rng);
        if (n.Dead) return;
        const std::string id = n.Id;
        const auto drops = Characters::Die(n);
        const glm::vec3 pos = glm::vec3(ActiveScene->GetWorldMatrix(h)[3]);
        // the loot lands in a ring round its feet
        sol::table list = Lua->create_table();
        std::uniform_real_distribution<float> U(0.0f, 1.0f);
        const float turn = U(Rng) * 6.2831853f;
        for (size_t i = 0; i < drops.size(); i++) {
            const float a = turn + 6.2831853f * (float)i / (float)drops.size();
            const float r = drops.size() == 1 ? 0.5f : 0.7f + 0.3f * U(Rng);
            const entt::entity p = Characters::MakePickup(*ActiveScene, DB(), drops[i].Item, drops[i].Count,
                                                          pos + glm::vec3(std::cos(a) * r, 0.0f, std::sin(a) * r), Resources, Prefabs);
            list.add(Wrap(p));
        }
        const NpcDef* def = DB().Npc(id);
        auto data = [&]() {
            return sol::make_object(*Lua, Lua->create_table_with("entity", Wrap(h), "npc", id, "position", pos, "drops", list));
        };
        Events.push_back({ "npc_died", data() });
        if (def && !def->DeathEvent.empty()) Events.push_back({ def->DeathEvent, data() });
        if (auto* rc = reg.try_get<RagdollComponent>(h)) {   // it goes limp and stays (scripts can remove it later)
            rc->Active = true;
            return;
        }
        if (!def || def->RemoveOnDeath) PendingDestroy.push_back(h);
    }

    // ---- material files: read their values, change them for everything using them (until Play stops)
    void ScriptEngine::Impl::BindMaterials() {
        sol::state& lua = *Lua;
        sol::table mt = lua.create_named_table("material");
        auto load = [this](const std::string& path) {
            auto m = Resources.LoadMaterial ? Resources.LoadMaterial(path) : nullptr;
            if (!m || m->Missing) throw std::runtime_error("no material file '" + path + "'");
            return m;
        };
        mt.set_function("exists", [this](const std::string& path) {
            auto m = Resources.LoadMaterial && !path.empty() ? Resources.LoadMaterial(path) : nullptr;
            return m && !m->Missing;
        });
        // Every value after the parent's (MaterialAsset.h names the keys; colours are vec3)
        mt.set_function("get", [this, load](const std::string& path) {
            auto m = load(path);
            nlohmann::json j = MaterialDescToJson(m->Desc);
            sol::table t = Lua->create_table();
            for (auto it = j.begin(); it != j.end(); ++it) {
                const auto& v = it.value();
                if (v.is_array() && v.size() == 3) t[it.key()] = glm::vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
                else t[it.key()] = FromJson(v);
            }
            if (!m->Parent().empty()) t["parent"] = m->Parent();
            t["error"] = m->Error;                          // "" = fine (a graph that fails to compile says so)
            t["terrain_graph"] = m->LayerGraph != nullptr;  // usable on a terrain layer
            return t;
        });
        // A shader graph file: { ok, errors, node_errors { [id] = text }, uses (sub-graph files), subgraph, inputs / outputs
        // ({ name, type }), params (names, sub-graphs' included), nodes (count after expanding sub-graphs) }
        mt.set_function("graph_info", [this](const std::string& path) {
            auto g = LoadShaderGraphFile(path);
            if (!g) throw std::runtime_error("material.graph_info: can't read '" + path + "'");
            const SGCompiled c = CompileShaderGraph(*g);
            sol::table t = Lua->create_table();
            t["ok"] = c.Ok;
            sol::table errs = Lua->create_table(), nerrs = Lua->create_table(), uses = Lua->create_table(), params = Lua->create_table();
            for (const std::string& e : c.Errors) errs.add(e);
            for (const auto& [id, e] : c.NodeErrors) nerrs[id] = e;
            for (const std::string& u : c.Uses) uses.add(u);
            for (const SGParam& p : c.Params) if (!p.Name.empty() && p.Name[0] != '_') params.add(p.Name);
            t["errors"] = errs; t["node_errors"] = nerrs; t["uses"] = uses; t["params"] = params;
            t["subgraph"] = g->IsSubgraph;
            auto ports = [&](const std::vector<SGPort>& v) {
                sol::table l = Lua->create_table();
                for (const SGPort& p : v) l.add(Lua->create_table_with("name", p.Name, "type", p.Type));
                return l;
            };
            t["inputs"] = ports(g->Inputs);
            t["outputs"] = ports(g->Outputs);
            t["nodes"] = (int)(ShaderGraphHasSubgraphs(*g) ? ResolveShaderGraph(*g).Graph.Nodes.size() : g->Nodes.size());
            t["code"] = c.Code;
            return t;
        });
        // A shader graph material's param, for everything using the file; put back when Play stops
        mt.set_function("set_param", [this, load](const std::string& path, const std::string& name, sol::object value) {
            auto m = load(path);
            if (!m->Desc.IsGraph()) throw std::runtime_error("material.set_param: " + path + " doesn't use a shader graph");
            nlohmann::json v;
            if (value.is<glm::vec3>()) { const glm::vec3 c = value.as<glm::vec3>(); v = nlohmann::json::array({ c.x, c.y, c.z }); }
            else v = ToJson(value);
            if (!v.is_number() && !v.is_string() && !v.is_array()) throw std::runtime_error("material.set_param: a number, a list, a vec3 or a texture path");
            if (!MaterialOriginals.count(path)) MaterialOriginals[path] = m->File;
            nlohmann::json file = m->File;
            if (!file.contains("params") || !file["params"].is_object()) file["params"] = nlohmann::json::object();
            file["params"][name] = v;
            if (Resources.SetMaterialFile) Resources.SetMaterialFile(path, file);
        });
        // One value, for every part and terrain layer using the file; put back when Play stops (nothing is saved)
        mt.set_function("set", [this, load](const std::string& path, const std::string& key, sol::object value) {
            auto m = load(path);
            static const MaterialDesc def;
            const nlohmann::json known = MaterialDescToJson(def);
            const auto slot = known.find(key);
            if (slot == known.end() || key == "shader") throw std::runtime_error("material.set: unknown key '" + key + "'");
            nlohmann::json v;
            if (value.is<glm::vec3>()) { const glm::vec3 c = value.as<glm::vec3>(); v = nlohmann::json::array({ c.x, c.y, c.z }); }
            else if (value.get_type() == sol::type::table) v = ToJson(value);
            else v = ToJson(value);
            if (slot->type_name() != std::string(v.type_name()) && !(slot->is_number() && v.is_number()))
                throw std::runtime_error("material.set: " + key + " takes a " + slot->type_name());
            if (!MaterialOriginals.count(path)) MaterialOriginals[path] = m->File;
            nlohmann::json file = m->File;
            file[key] = v;
            if (Resources.SetMaterialFile) Resources.SetMaterialFile(path, file);
        });
    }

    // ---------------------------------------------------------------- quests
    const QuestDef* ScriptEngine::Impl::QuestDefOf(const std::string& id) {
        if (auto it = InlineQuests.find(id); it != InlineQuests.end()) return &it->second;
        if (Resources.LoadQuests) QuestFile = Resources.LoadQuests();
        return QuestFile ? QuestFile->Quest(id) : nullptr;
    }

    std::vector<const QuestDef*> ScriptEngine::Impl::AllQuestDefs() {
        std::vector<const QuestDef*> out;
        if (Resources.LoadQuests) QuestFile = Resources.LoadQuests();
        if (QuestFile) for (const auto& q : QuestFile->Quests) if (!InlineQuests.count(q.Id)) out.push_back(&q);
        for (const auto& [id, q] : InlineQuests) out.push_back(&q);
        return out;
    }

    sol::object ScriptEngine::Impl::QuestRun(const std::string& code, bool expression, const std::string& where) {
        const std::string key = (expression ? "e:" : "s:") + code;
        if (QuestCodeFailed.count(key)) return sol::make_object(*Lua, sol::lua_nil);
        auto it = QuestCode.find(key);
        if (it == QuestCode.end()) {
            sol::load_result r = Lua->load(expression ? "return (" + code + ")" : code, "=" + where);
            if (!r.valid()) {
                sol::error err = r;
                ReportError("[script] " + where + ": " + err.what());
                QuestCodeFailed.insert(key);
                return sol::make_object(*Lua, sol::lua_nil);
            }
            it = QuestCode.emplace(key, r.get<sol::protected_function>()).first;
        }
        sol::protected_function_result res = it->second();
        if (!res.valid()) {
            sol::error err = res;
            ReportError("[script] " + where + ": " + err.what());
            QuestCodeFailed.insert(key);               // reported once
            return sol::make_object(*Lua, sol::lua_nil);
        }
        return res.get<sol::object>();
    }

    void ScriptEngine::Impl::QuestApply(std::vector<QuestChange>& changes) {
        for (size_t i = 0; i < changes.size(); i++) {
            const QuestChange c = changes[i];
            const QuestDef* def = QuestDefOf(c.Quest);
            if (!def) continue;
            using W = QuestChange::What;
            switch (c.Kind) {
            case W::Started:
                Events.push_back({ "quest_started", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "title", def->Title)) });
                if (!def->OnStart.empty()) QuestRun(def->OnStart, false, "quest " + c.Quest + " onStart");
                break;
            case W::Updated:
                Events.push_back({ "quest_updated", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "objective", c.Objective,
                                                                                                  "count", c.Count, "target", c.Target)) });
                break;
            case W::ObjectiveDone: {
                sol::table t = Lua->create_table_with("quest", c.Quest, "objective", c.Objective);
                if (const QuestObjective* o = def->Objective(c.Objective); o && !o->Group.empty()) t["group"] = o->Group;
                Events.push_back({ "objective_completed", sol::make_object(*Lua, t) });
                break;
            }
            case W::ObjectiveMissed:
                Events.push_back({ "objective_missed", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "objective", c.Objective,
                                                                                                     "count", c.Count, "target", c.Target)) });
                break;
            case W::Completed: {
                Events.push_back({ "quest_completed", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "title", def->Title)) });
                if (!def->OnComplete.empty()) QuestRun(def->OnComplete, false, "quest " + c.Quest + " onComplete");
                std::vector<std::string> next = def->Next;          // the quest's own, then those of the branches taken
                for (const auto& o : def->Objectives)
                    if (Quests.ObjectiveDone(c.Quest, o.Id)) next.insert(next.end(), o.Next.begin(), o.Next.end());
                for (const std::string& n : next)
                    if (const QuestDef* nd = QuestDefOf(n)) Quests.Start(*nd, changes);
                    else ReportError("[script] quest " + c.Quest + ": next quest '" + n + "' doesn't exist");
                break;
            }
            case W::Failed:
                Events.push_back({ "quest_failed", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "title", def->Title, "reason", c.Reason)) });
                if (!def->OnFail.empty()) QuestRun(def->OnFail, false, "quest " + c.Quest + " onFail");
                break;
            }
        }
    }

    void ScriptEngine::Impl::QuestOnEvent(const std::string& name, const sol::object& data) {
        if (Quests.All().empty()) return;
        std::string npc;
        if (name == "npc_died" && data.is<sol::table>()) npc = data.as<sol::table>().get<sol::optional<std::string>>("npc").value_or("");
        std::vector<QuestChange> changes;
        std::vector<std::string> active;
        for (const auto& [id, s] : Quests.All()) if (s.Status == QuestStatus::Active) active.push_back(id);
        for (const std::string& id : active) {
            const QuestDef* def = QuestDefOf(id);
            if (!def) continue;
            for (const auto& o : def->Objectives) {
                const bool hit = (o.Kind == ObjectiveKind::Event && o.Event == name) ||
                                 (o.Kind == ObjectiveKind::Kill && !npc.empty() && o.Npc == npc);
                if (hit && Quests.Status(id) == QuestStatus::Active) Quests.Progress(*def, o.Id, 1, changes);
            }
        }
        QuestApply(changes);
    }

    void ScriptEngine::Impl::UpdateQuests(float dt) {
        Quests.Time += dt;
        if (Quests.All().empty()) return;
        std::vector<QuestChange> changes;
        std::vector<std::string> active;
        for (const auto& [id, s] : Quests.All()) if (s.Status == QuestStatus::Active) active.push_back(id);
        // timers every frame (cheap: only quests that have them)
        for (const std::string& id : active)
            if (const QuestDef* def = QuestDefOf(id); def && def->HasTimers()) Quests.Expire(*def, changes);
        if (!changes.empty()) {
            QuestApply(changes);
            changes.clear();
            active.clear();
            for (const auto& [id, s] : Quests.All()) if (s.Status == QuestStatus::Active) active.push_back(id);
        }
        QuestCheckTimer -= dt;
        if (QuestCheckTimer > 0.0f) return;
        QuestCheckTimer = 0.25f;
        for (const std::string& id : active) {
            const QuestDef* def = QuestDefOf(id);
            if (!def) continue;
            for (const auto& o : def->Objectives) {
                if (o.Kind != ObjectiveKind::Check || o.Check.empty() || Quests.ObjectiveDone(id, o.Id) || Quests.Status(id) != QuestStatus::Active) continue;
                const sol::object v = QuestRun(o.Check, true, "quest " + id + " objective " + o.Id);
                if (v.valid() && v.get_type() != sol::type::lua_nil && !(v.is<bool>() && !v.as<bool>()))
                    Quests.CompleteObjective(*def, o.Id, changes);
            }
        }
        QuestApply(changes);
    }

    sol::table ScriptEngine::Impl::QuestTable(const QuestDef& def) {
        const QuestState* s = Quests.State(def.Id);
        const QuestStatus status = s ? s->Status : QuestStatus::Inactive;
        sol::table t = Lua->create_table_with("id", def.Id, "title", def.Title, "description", def.Description, "category", def.Category,
                                              "giver", def.Giver, "rewards", def.Rewards, "status", QuestStatusName(status),
                                              "tracked", Quests.Tracked == def.Id, "auto_complete", def.AutoComplete);
        if (s) { t["started"] = s->Started; t["order"] = s->Order; if (s->Finished >= 0.0f) t["finished"] = s->Finished; }
        if (s && status == QuestStatus::Failed) t["reason"] = s->Reason;
        t["time_limit"] = def.TimeLimit;
        t["timeout"] = def.TimeoutCompletes ? "complete" : "fail";
        if (const float left = Quests.TimeLeft(def); left >= 0.0f) t["time_left"] = left;
        sol::table objs = Lua->create_table();
        int i = 1;
        for (const auto& o : def.Objectives) {
            const int count = Quests.Count(def.Id, o.Id);
            const bool done = Quests.ObjectiveDone(def.Id, o.Id);
            std::string text = o.Text;
            for (auto [key, val] : { std::pair<std::string, int>{ "{count}", count }, { "{target}", o.Target } })
                for (size_t p = text.find(key); p != std::string::npos; p = text.find(key, p)) text.replace(p, key.size(), std::to_string(val));
            const bool missed = Quests.ObjectiveMissed(def.Id, o.Id);
            const bool shown = !o.Hidden || count > 0 || done || missed || (status != QuestStatus::Active && status != QuestStatus::Inactive);
            sol::table ot = Lua->create_table_with("id", o.Id, "text", text, "kind", ObjectiveKindName(o.Kind), "count", count, "target", o.Target,
                                                   "done", done, "optional", o.Optional, "hidden", o.Hidden, "shown", shown,
                                                   "marker", o.Marker, "missed", missed, "closed", Quests.ObjectiveClosed(def, o.Id),
                                                   "group", o.Group, "time_limit", o.TimeLimit);
            if (const float left = Quests.TimeLeft(def, o.Id); left >= 0.0f) ot["time_left"] = left;
            sol::table onext = Lua->create_table();
            for (size_t k = 0; k < o.Next.size(); k++) onext[k + 1] = o.Next[k];
            ot["next"] = onext;
            objs[i++] = ot;
        }
        t["objectives"] = objs;
        sol::table notes = Lua->create_table();
        if (s) { int n = 1; for (const auto& note : s->Notes) notes[n++] = Lua->create_table_with("time", note.Time, "text", note.Text); }
        t["notes"] = notes;
        sol::table next = Lua->create_table();
        for (size_t k = 0; k < def.Next.size(); k++) next[k + 1] = def.Next[k];
        t["next"] = next;
        return t;
    }

    void ScriptEngine::Impl::BindQuests() {
        sol::state& lua = *Lua;
        sol::table q = lua.create_named_table("quest");
        auto need = [this](const std::string& id) -> const QuestDef& {
            const QuestDef* d = QuestDefOf(id);
            if (!d) throw std::runtime_error("quest: no quest '" + id + "' (Assets/Data/quests.json or quest.define)");
            return *d;
        };
        auto needObjective = [](const QuestDef& d, const std::string& obj) {
            if (!d.Objective(obj)) throw std::runtime_error("quest " + d.Id + ": no objective '" + obj + "'");
        };
        q.set_function("exists", [this](const std::string& id) { return QuestDefOf(id) != nullptr; });
        q.set_function("start", [this, need](const std::string& id) {
            std::vector<QuestChange> ch;
            const bool ok = Quests.Start(need(id), ch);
            QuestApply(ch);
            return ok;
        });
        q.set_function("complete", [this, need](const std::string& id) {
            std::vector<QuestChange> ch;
            const bool ok = Quests.Complete(need(id), ch);
            QuestApply(ch);
            return ok;
        });
        q.set_function("fail", [this, need](const std::string& id, sol::optional<std::string> reason) {
            std::vector<QuestChange> ch;
            const bool ok = Quests.Fail(need(id), ch, reason.value_or(""));
            QuestApply(ch);
            return ok;
        });
        q.set_function("reset", [this, need](const std::string& id) { need(id); return Quests.Reset(id); });
        q.set_function("status", [this, need](const std::string& id) { need(id); return std::string(QuestStatusName(Quests.Status(id))); });
        q.set_function("active", [this, need](const std::string& id) { need(id); return Quests.Status(id) == QuestStatus::Active; });
        q.set_function("completed", [this, need](const std::string& id) { need(id); return Quests.Status(id) == QuestStatus::Completed; });
        q.set_function("progress", [this, need, needObjective](const std::string& id, const std::string& obj, sol::optional<int> n) {
            const QuestDef& d = need(id);
            needObjective(d, obj);
            std::vector<QuestChange> ch;
            Quests.Progress(d, obj, n.value_or(1), ch);
            QuestApply(ch);
            return Quests.Count(id, obj);
        });
        q.set_function("set_progress", [this, need, needObjective](const std::string& id, const std::string& obj, int n) {
            const QuestDef& d = need(id);
            needObjective(d, obj);
            std::vector<QuestChange> ch;
            Quests.Progress(d, obj, n, ch, true);
            QuestApply(ch);
            return Quests.Count(id, obj);
        });
        q.set_function("complete_objective", [this, need, needObjective](const std::string& id, const std::string& obj) {
            const QuestDef& d = need(id);
            needObjective(d, obj);
            std::vector<QuestChange> ch;
            const bool ok = Quests.CompleteObjective(d, obj, ch);
            QuestApply(ch);
            return ok;
        });
        // time_left(id [, objective]): seconds left on the quest's or the objective's timer, nil when none runs
        q.set_function("time_left", [this, need, needObjective](const std::string& id, sol::optional<std::string> obj) -> sol::object {
            const QuestDef& d = need(id);
            if (obj) needObjective(d, *obj);
            const float t = Quests.TimeLeft(d, obj.value_or(""));
            return t < 0.0f ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, t);
        });
        // branch(id, group): the objective of that group that was done (the way the player went), nil if none yet
        q.set_function("branch", [this, need](const std::string& id, const std::string& group) -> sol::object {
            const QuestDef& d = need(id);
            bool known = false;
            for (const auto& o : d.Objectives) known = known || o.Group == group;
            if (!known) throw std::runtime_error("quest " + id + ": no objective group '" + group + "'");
            const std::string b = Quests.Branch(d, group);
            return b.empty() ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, b);
        });
        q.set_function("objective", [this, need, needObjective](const std::string& id, const std::string& obj) {
            const QuestDef& d = need(id);
            needObjective(d, obj);
            sol::table objs = QuestTable(d)["objectives"];
            for (size_t i = 0; i < d.Objectives.size(); i++) if (d.Objectives[i].Id == obj) return objs.get<sol::table>(i + 1);
            return Lua->create_table();
        });
        q.set_function("get", [this](const std::string& id) -> sol::object {
            const QuestDef* d = QuestDefOf(id);
            return d ? sol::make_object(*Lua, QuestTable(*d)) : sol::make_object(*Lua, sol::lua_nil);
        });
        // list([status | "all"]): the quests with that status (default: every started one), in the order they started
        // ("all" adds the not-started ones after, in file order)
        q.set_function("list", [this](sol::optional<std::string> which) {
            const std::string w = which.value_or("started");
            QuestStatus st = QuestStatus::Active;
            const bool byStatus = w != "all" && w != "started";
            if (byStatus && !QuestStatusFromName(w, st)) throw std::runtime_error("quest.list: unknown status '" + w + "' (inactive, active, completed, failed, started, all)");
            std::vector<const QuestDef*> defs = AllQuestDefs();
            std::stable_sort(defs.begin(), defs.end(), [this](const QuestDef* a, const QuestDef* b) {
                const QuestState* sa = Quests.State(a->Id);
                const QuestState* sb = Quests.State(b->Id);
                const int oa = sa ? sa->Order : 1 << 30, ob = sb ? sb->Order : 1 << 30;
                return oa < ob;
            });
            sol::table t = Lua->create_table();
            int i = 1;
            for (const QuestDef* d : defs) {
                const QuestStatus s = Quests.Status(d->Id);
                if (byStatus ? s != st : (w == "started" && s == QuestStatus::Inactive)) continue;
                t[i++] = QuestTable(*d);
            }
            return t;
        });
        q.set_function("track", [this](sol::optional<std::string> id) {
            if (id && !id->empty() && Quests.Status(*id) != QuestStatus::Active) return false;
            Quests.Tracked = id.value_or("");
            return true;
        });
        // tracked(): the quest the HUD follows: the one chosen, else the active one started last; nil if none
        q.set_function("tracked", [this]() -> sol::object {
            std::string id = Quests.Tracked;
            if (id.empty() || Quests.Status(id) != QuestStatus::Active) {
                id.clear();
                int best = -1;
                for (const auto& [qid, s] : Quests.All())
                    if (s.Status == QuestStatus::Active && s.Order > best && QuestDefOf(qid)) { best = s.Order; id = qid; }
            }
            const QuestDef* d = id.empty() ? nullptr : QuestDefOf(id);
            return d ? sol::make_object(*Lua, QuestTable(*d)) : sol::make_object(*Lua, sol::lua_nil);
        });
        q.set_function("note", [this, need](const std::string& id, const std::string& text) { need(id); return Quests.AddNote(id, text); });
        q.set_function("revision", [this]() { return Quests.Revision(); });
        q.set_function("time", [this]() { return Quests.Time; });
        // define(table): a quest for this Play only (tests, generated quests), in the file's JSON form; replaces one of that id
        q.set_function("define", [this](sol::table t) {
            QuestDef d;
            std::string error;
            if (!QuestBook::QuestFromJson(ToJson(t), d, &error)) throw std::runtime_error("quest.define: " + error);
            if (d.Id.empty()) throw std::runtime_error("quest.define: the quest needs an id");
            for (const auto& o : d.Objectives) if (o.Id.empty()) throw std::runtime_error("quest.define: " + d.Id + ": an objective needs an id");
            InlineQuests[d.Id] = d;
            QuestCode.clear();
            QuestCodeFailed.clear();
            return d.Id;
        });
        q.set_function("ids", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (const QuestDef* d : AllQuestDefs()) t[i++] = d->Id;
            return t;
        });
        // markers{ all, givers }: where quests point now: the open (shown) objectives of the tracked quest (all = every
        // active one) with a marker, or a kill objective's living NPCs; givers = quests not started whose giver NPC is here
        q.set_function("markers", [this](sol::optional<sol::table> opts) {
            bool all = false, givers = true;
            if (opts) {
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key != "all" && key != "givers") throw std::runtime_error("quest.markers: unknown key '" + key + "'");
                }
                all = opts->get<sol::optional<bool>>("all").value_or(false);
                givers = opts->get<sol::optional<bool>>("givers").value_or(true);
            }
            std::vector<std::string> ids;
            if (all) { for (const auto& [qid, s] : Quests.All()) if (s.Status == QuestStatus::Active) ids.push_back(qid); }
            else {
                std::string id = Quests.Tracked;
                if (id.empty() || Quests.Status(id) != QuestStatus::Active) {
                    id.clear();
                    int best = -1;
                    for (const auto& [qid, s] : Quests.All())
                        if (s.Status == QuestStatus::Active && s.Order > best && QuestDefOf(qid)) { best = s.Order; id = qid; }
                }
                if (!id.empty()) ids.push_back(id);
            }
            auto& reg = ActiveScene->Registry();
            sol::table out = Lua->create_table();
            int n = 1;
            auto add = [&](const char* kind, const std::string& quest, const std::string& objective, const std::string& text,
                           const glm::vec3& pos, entt::entity e, const char* icon, const glm::vec3& color) {
                sol::table t = Lua->create_table_with("kind", kind, "quest", quest, "objective", objective, "text", text,
                                                      "position", pos, "icon", icon, "color", color);
                if (e != entt::null) t["entity"] = Wrap(e);
                out[n++] = t;
            };
            for (const std::string& id : ids) {
                const QuestDef* d = QuestDefOf(id);
                if (!d) continue;
                for (const auto& o : d->Objectives) {
                    const int count = Quests.Count(id, o.Id);
                    if (Quests.ObjectiveDone(id, o.Id) || (o.Hidden && count == 0)) continue;
                    if (Quests.ObjectiveMissed(id, o.Id) || Quests.ObjectiveClosed(*d, o.Id)) continue;
                    std::string text = o.Text;
                    for (auto [key, val] : { std::pair<std::string, int>{ "{count}", count }, { "{target}", o.Target } })
                        for (size_t p = text.find(key); p != std::string::npos; p = text.find(key, p)) text.replace(p, key.size(), std::to_string(val));
                    glm::vec3 pos;
                    entt::entity e = entt::null;
                    if (!o.Marker.empty()) {
                        if (MarkerTarget(o.Marker, pos, e)) add("objective", id, o.Id, text, pos, e, "diamond", glm::vec3(1.0f, 0.82f, 0.25f));
                    } else if (o.Kind == ObjectiveKind::Kill) {
                        for (auto [h, npc] : reg.view<NpcComponent>().each())
                            if (npc.Id == o.Npc && !npc.Dead)
                                add("objective", id, o.Id, text, glm::vec3(ActiveScene->GetWorldMatrix(h)[3]), h, "diamond", glm::vec3(1.0f, 0.35f, 0.25f));
                    }
                }
            }
            if (givers)
                for (const QuestDef* d : AllQuestDefs()) {
                    if (d->Giver.empty() || Quests.Status(d->Id) != QuestStatus::Inactive) continue;
                    for (auto [h, npc] : reg.view<NpcComponent>().each())
                        if (npc.Id == d->Giver && !npc.Dead)
                            add("giver", d->Id, "", d->Title, glm::vec3(ActiveScene->GetWorldMatrix(h)[3]), h, "exclaim", glm::vec3(1.0f, 0.82f, 0.25f));
                }
            return out;
        });

        // ---- markers: the scene's map markers (MapMarkerComponent), for the minimap / HUD to draw
        sol::table mk = lua.create_named_table("markers");
        mk.set_function("list", [this]() {
            sol::table out = Lua->create_table();
            int n = 1;
            auto& reg = ActiveScene->Registry();
            for (auto [h, m] : reg.view<MapMarkerComponent>().each()) {
                if (!m.Visible) continue;
                if (const auto* r = reg.try_get<MeshRendererComponent>(h); r && r->Hidden) continue;
                const glm::vec3 p = glm::vec3(ActiveScene->GetWorldMatrix(h)[3]);
                out[n++] = Lua->create_table_with("entity", Wrap(h), "position", p, "top", p + glm::vec3(0.0f, m.Height, 0.0f),
                    "icon", m.Icon, "color", m.Color, "label", Localization::Get().Expand(m.Label), "size", m.Size,
                    "world", m.World, "map", m.Map, "range", m.Range, "edge", m.Edge);
            }
            return out;
        });

        // project(pos [, margin]) -> { x, y, depth, on_screen, edge_x, edge_y, angle }: where a world point is on screen
        // through the game camera (x, y 0..1; on_screen = in front and inside, margin = 0..0.5 kept clear at the sides), and
        // the point on the screen's edge (inside the margin) in its direction, also when it is behind the camera; angle =
        // radians clockwise from up towards it. nil without a camera.
        mk.set_function("project", [this](const glm::vec3& world, sol::optional<float> marginOpt) -> sol::object {
            auto& reg = ActiveScene->Registry();
            entt::entity cam = entt::null;
            for (auto [e, c] : reg.view<CameraComponent>().each()) {
                if (cam == entt::null) cam = e;
                if (c.Primary) { cam = e; break; }
            }
            if (cam == entt::null) return sol::make_object(*Lua, sol::lua_nil);
            glm::vec3 p, scale;
            glm::quat q;
            Scene::Decompose(ActiveScene->GetWorldMatrix(cam), p, q, scale);
            const glm::vec3 local = glm::inverse(q) * (world - p);
            const float depth = -local.z;
            const float t = std::tan(glm::radians(reg.get<CameraComponent>(cam).FOV) * 0.5f);
            const float margin = std::clamp(marginOpt.value_or(0.04f), 0.0f, 0.45f);
            float x = 0.5f, y = 0.5f;
            bool on = false;
            if (depth > 1e-4f) {
                x = (local.x / depth) / (t * ViewAspect) * 0.5f + 0.5f;
                y = 0.5f - (local.y / depth) / t * 0.5f;
                on = x >= margin && x <= 1.0f - margin && y >= margin && y <= 1.0f - margin;
            }
            // the direction on screen: from the middle towards it (behind: the way to turn), aspect-correct
            glm::vec2 d(local.x / (t * ViewAspect), -local.y / t);
            if (depth <= 1e-4f) { if (glm::length(d) < 1e-5f) d = glm::vec2(0.0f, 1.0f); }
            else d /= depth;
            if (glm::length(d) < 1e-6f) d = glm::vec2(0.0f, -1.0f);
            const float half = 0.5f - margin;
            const float k = half / std::max(std::abs(d.x) * 0.5f, std::abs(d.y) * 0.5f);   // NDC half-extents 1 -> 0.5 of the view
            const float ex = on ? x : 0.5f + d.x * 0.5f * k, ey = on ? y : 0.5f + d.y * 0.5f * k;
            const float angle = std::atan2(d.x * ViewAspect, -d.y);
            return sol::make_object(*Lua, Lua->create_table_with("x", x, "y", y, "depth", depth, "on_screen", on,
                "edge_x", ex, "edge_y", ey, "angle", angle));
        });

        // ---- minimap: the level's map picture (Scene::Map; Scene Settings > Minimap)
        sol::table mp = lua.create_named_table("minimap");
        mp.set_function("info", [this]() -> sol::object {
            const auto& m = ActiveScene->Map;
            if (m.Size <= 0.0f || m.Image.empty()) return sol::make_object(*Lua, sol::lua_nil);
            const std::string image = m.Revision > 0 ? m.Image + "?" + std::to_string(m.Revision) : m.Image;
            return sol::make_object(*Lua, Lua->create_table_with("image", image, "file", m.Image,
                "center", glm::vec3(m.Center.x, 0.0f, m.Center.y), "size", m.Size, "fog", m.Fog, "reveal", m.Reveal));
        });
        // Fog of war on the map (Scene Settings > Minimap > Fog of war; minimap.set{ fog, reveal }): the explored part of
        // each map picture, kept with the campaign. reveal(pos [, radius = the map's reveal]) -> true if more was uncovered;
        // explored(pos) -> 0..1 (1 without a map); explored_share() -> 0..1 of the map; clear_explored() (this map's)
        mp.set_function("reveal", [this](const glm::vec3& p, sol::optional<float> radius) {
            return RevealMap(p, radius.value_or(ActiveScene->Map.Reveal));
        });
        mp.set_function("explored", [this](const glm::vec3& p) { return ExploredAt(p); });
        mp.set_function("explored_share", [this]() {
            const auto& m = ActiveScene->Map;
            auto it = Explored.find(m.Image);
            if (m.Size <= 0.0f || it == Explored.end() || it->second.Cells.empty()) return 0.0f;
            size_t seen = 0;
            for (uint8_t c : it->second.Cells) seen += c >= 128 ? 1 : 0;
            return (float)seen / (float)it->second.Cells.size();
        });
        mp.set_function("clear_explored", [this]() {
            auto it = Explored.find(ActiveScene->Map.Image);
            if (it == Explored.end()) return;
            it->second.Cells.assign((size_t)kExploredRes * kExploredRes, 0);
            PublishExplored(it->first, it->second);
        });
        // set{ image, center, size, fog, reveal } (or nil: no map) for this Play
        mp.set_function("set", [this](sol::optional<sol::table> t) {
            auto& m = ActiveScene->Map;
            if (!t) { m = Scene::MapSettings{ {}, {}, 0.0f, m.Revision + 1 }; return; }
            for (auto& [k, v] : *t) {
                const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                if (key != "image" && key != "center" && key != "size" && key != "fog" && key != "reveal")
                    throw std::runtime_error("minimap.set: unknown key '" + key + "'");
            }
            m.Image = t->get<sol::optional<std::string>>("image").value_or(m.Image);
            if (auto c = t->get<sol::optional<glm::vec3>>("center")) m.Center = glm::vec2(c->x, c->z);
            m.Size = std::max(t->get<sol::optional<float>>("size").value_or(m.Size), 0.0f);
            m.Fog = t->get<sol::optional<bool>>("fog").value_or(m.Fog);
            m.Reveal = std::clamp(t->get<sol::optional<float>>("reveal").value_or(m.Reveal), 1.0f, 10000.0f);
            m.Revision++;
        });
        // to_map(pos) -> u, v: where a world point is on the picture (0..1; u east, v south); nil without a map
        mp.set_function("to_map", [this](const glm::vec3& p) -> std::tuple<sol::object, sol::object> {
            const auto& m = ActiveScene->Map;
            if (m.Size <= 0.0f) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, sol::lua_nil) };
            return { sol::make_object(*Lua, (p.x - m.Center.x) / m.Size + 0.5f), sol::make_object(*Lua, (p.z - m.Center.y) / m.Size + 0.5f) };
        });
        // bake{ path ("Maps/<scene>.png"), center (vec3; default the level's middle), size (m), resolution (px) }:
        // draws the level from straight above into the picture and makes it the level's map -> true, or false + why
        mp.set_function("bake", [this](sol::optional<sol::table> t) -> std::tuple<bool, std::string> {
            if (!Baker) return { false, "this app can't bake maps" };
            std::string path = "Maps/map.png";
            glm::vec2 center(0.0f);
            float size = 0.0f;
            int px = 1024;
            bool hasCenter = false;
            if (t) {
                for (auto& [k, v] : *t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key != "path" && key != "center" && key != "size" && key != "resolution") throw std::runtime_error("minimap.bake: unknown key '" + key + "'");
                }
                path = t->get<sol::optional<std::string>>("path").value_or(path);
                if (auto c = t->get<sol::optional<glm::vec3>>("center")) { center = glm::vec2(c->x, c->z); hasCenter = true; }
                size = t->get<sol::optional<float>>("size").value_or(0.0f);
                px = std::clamp(t->get<sol::optional<int>>("resolution").value_or(px), 64, 4096);
            }
            if (size <= 0.0f || !hasCenter) {          // the level's extent: every mesh and terrain, a little margin
                glm::vec3 lo, hi;
                if (!ActiveScene->LevelBounds(lo, hi)) return { false, "the level has nothing to draw" };
                if (!hasCenter) center = glm::vec2((lo.x + hi.x) * 0.5f, (lo.z + hi.z) * 0.5f);
                if (size <= 0.0f) size = std::max(hi.x - lo.x, hi.z - lo.z) * 1.05f + 2.0f;
            }
            const std::string err = Baker(AssetDir + path, center, size, px);
            if (!err.empty()) return { false, err };
            auto& m = ActiveScene->Map;
            m.Image = path; m.Center = center; m.Size = size; m.Revision++;
            return { true, "" };
        });
    }

    void ScriptEngine::Impl::BindDatabase() {
        sol::state& lua = *Lua;
        RefreshDatabase();

        // ---- db: the design data (read-only; Assets/Data/database.json, edited in the editor's Database window)
        sol::table db = lua.create_named_table("db");
        db.set_function("item", [this](const std::string& id) { return Record("items", id); });
        db.set_function("npc", [this](const std::string& id) { return Record("npcs", id); });
        db.set_function("stat", [this](const std::string& id) { return Record("stats", id); });
        auto all = [this](const char* table) {
            auto it = DbJson.find(table);
            return it != DbJson.end() ? FromJson(*it) : sol::make_object(*Lua, Lua->create_table());
        };
        db.set_function("items", [all]() { return all("items"); });
        db.set_function("npcs", [all]() { return all("npcs"); });
        db.set_function("stats", [all]() { return all("stats"); });
        db.set_function("death_stat", [this]() { return DB().DeathStat; });

        auto trigger = [](const std::string& s) {
            if (s == "use") return EffectTrigger::Use;
            if (s == "equip") return EffectTrigger::Equip;
            if (s == "hit") return EffectTrigger::Hit;
            throw std::runtime_error("trigger must be \"use\", \"equip\" or \"hit\"");
        };

        // ---- e.npc: an NPC's live state
        lua.new_usertype<NpcRef>("Npc", sol::no_constructor,
            "id", sol::readonly_property([](const NpcRef& r) { return r.E.Get<NpcComponent>().Id; }),
            "name", sol::readonly_property([this](const NpcRef& r) {
                const NpcDef* d = DB().Npc(r.E.Get<NpcComponent>().Id);
                return d ? d->Name : r.E.Get<NpcComponent>().Id;
            }),
            "data", sol::readonly_property([this](const NpcRef& r) { return Record("npcs", r.E.Get<NpcComponent>().Id); }),
            "dead", sol::readonly_property([this](const NpcRef& r) { return Npc(r.E).Dead; }),
            "alive", sol::readonly_property([this](const NpcRef& r) { return !Npc(r.E).Dead; }),
            "stat", [this](const NpcRef& r, const std::string& s) { return Characters::Value(Npc(r.E), DB(), s); },
            "base", [this](const NpcRef& r, const std::string& s) { return Characters::Base(Npc(r.E), DB(), s); },
            "set", [this](const NpcRef& r, const std::string& s, float v) {
                auto& n = Npc(r.E);
                if (n.Dead) return false;
                const bool died = Characters::SetBase(n, DB(), s, v);
                if (died) Kill(r.E.Handle);
                return died;
            },
            "add", [this](const NpcRef& r, const std::string& s, float d) {
                auto& n = Npc(r.E);
                if (n.Dead) return false;
                const bool died = Characters::AddBase(n, DB(), s, d);
                if (died) Kill(r.E.Handle);
                return died;
            },
            // damage: off the death stat (health); returns true if this killed it
            "damage", [this](const NpcRef& r, float amount) {
                auto& n = Npc(r.E);
                if (n.Dead || amount <= 0.0f) return false;
                const bool died = Characters::AddBase(n, DB(), DB().DeathStat, -amount);
                if (died) Kill(r.E.Handle);
                return died;
            },
            "heal", [this](const NpcRef& r, float amount) {
                auto& n = Npc(r.E);
                if (!n.Dead && amount > 0.0f) Characters::AddBase(n, DB(), DB().DeathStat, amount);
            },
            "kill", [this](const NpcRef& r) { Npc(r.E); Kill(r.E.Handle); },
            "inventory", [this](const NpcRef& r) {
                sol::table t = Lua->create_table();
                for (const auto& it : Npc(r.E).Inventory) {
                    const ItemDef* d = DB().Item(it.Item);
                    t.add(Lua->create_table_with("item", it.Item, "count", it.Count, "equipped", it.Equipped,
                                                 "drop", it.Drop, "name", d ? d->Name : it.Item));
                }
                return t;
            },
            "count", [this](const NpcRef& r, const std::string& item) { return Characters::Count(Npc(r.E), item); },
            "give", [this](const NpcRef& r, const std::string& item, sol::optional<int> n) {
                if (!DB().Item(item)) throw std::runtime_error("no item \"" + item + "\" in the database");
                return Characters::Give(Npc(r.E), DB(), item, n.value_or(1));
            },
            "take", [this](const NpcRef& r, const std::string& item, sol::optional<int> n) {
                return Characters::Take(Npc(r.E), item, n.value_or(1));
            },
            "equip", [this](const NpcRef& r, const std::string& item) -> std::tuple<bool, sol::object> {
                Characters::Outcome o;
                std::string err;
                if (!Characters::Equip(Npc(r.E), DB(), item, true, o, &err)) return { false, sol::make_object(*Lua, err) };
                Outcome(r.E.Handle, item, o);
                return { true, sol::make_object(*Lua, sol::lua_nil) };
            },
            "unequip", [this](const NpcRef& r, const std::string& item) -> std::tuple<bool, sol::object> {
                Characters::Outcome o;
                std::string err;
                if (!Characters::Equip(Npc(r.E), DB(), item, false, o, &err)) return { false, sol::make_object(*Lua, err) };
                return { true, sol::make_object(*Lua, sol::lua_nil) };
            },
            // the item equipped in a slot, or nil
            "equipped", [this](const NpcRef& r, const std::string& slot) -> sol::object {
                for (const auto& it : Npc(r.E).Inventory) {
                    const ItemDef* d = it.Equipped ? DB().Item(it.Item) : nullptr;
                    if (d && d->Slot == slot) return sol::make_object(*Lua, it.Item);
                }
                return sol::make_object(*Lua, sol::lua_nil);
            },
            "use", [this](const NpcRef& r, const std::string& item) -> std::tuple<bool, sol::object> {
                Characters::Outcome o;
                std::string err;
                if (!Characters::Use(Npc(r.E), DB(), item, o, &err)) return { false, sol::make_object(*Lua, err) };
                Outcome(r.E.Handle, item, o);
                return { true, sol::make_object(*Lua, sol::lua_nil) };
            },
            // an item's effects of one trigger on this NPC, without it carrying the item (a weapon's "hit")
            "apply", [this, trigger](const NpcRef& r, const std::string& item, sol::optional<std::string> when) {
                if (!DB().Item(item)) throw std::runtime_error("no item \"" + item + "\" in the database");
                const auto o = Characters::Apply(Npc(r.E), DB(), item, trigger(when.value_or("hit")));
                Outcome(r.E.Handle, item, o);
                return o.Died;
            },
            // a running effect: +amount to a stat for `seconds` (nil or 0: for good), or per second with over_time
            "add_effect", [this](const NpcRef& r, const std::string& stat, float amount, sol::optional<float> seconds, sol::optional<bool> overTime) {
                auto& n = Npc(r.E);
                if (n.Dead) return;
                const float s = seconds.value_or(0.0f);
                n.Effects.push_back({ stat, "script", amount, s > 0.0f ? s : -1.0f, overTime.value_or(false) });
            },
            "effects", [this](const NpcRef& r) {
                sol::table t = Lua->create_table();
                for (const auto& e : Npc(r.E).Effects)
                    t.add(Lua->create_table_with("stat", e.Stat, "amount", e.Amount, "source", e.Source,
                                                 "remaining", e.Remaining, "over_time", e.OverTime));
                return t;
            },
            // take n of an item out of its inventory and put it on the ground next to it; the pickup entity
            "drop", [this](const NpcRef& r, const std::string& item, sol::optional<int> count) -> sol::object {
                const int n = count.value_or(1);
                if (!Characters::Take(Npc(r.E), item, n)) return sol::make_object(*Lua, sol::lua_nil);
                const glm::vec3 pos = glm::vec3(ActiveScene->GetWorldMatrix(r.E.Handle)[3]);
                std::uniform_real_distribution<float> U(0.0f, 6.2831853f);
                const float a = U(Rng);
                return MakeEntity(Characters::MakePickup(*ActiveScene, DB(), item, n, pos + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * 0.7f,
                                                         Resources, Prefabs));
            });

        sol::usertype<ScriptEntity> entity = lua["Entity"];
        entity["npc"] = sol::readonly_property([](const ScriptEntity& e) -> sol::optional<NpcRef> {
            if (e.Has<NpcComponent>()) return NpcRef{ e };
            return sol::nullopt;
        });
        // make this entity an NPC of the database (state from its definition; its looks are not changed)
        entity["add_npc"] = [this](const ScriptEntity& e, const std::string& id) {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            if (!DB().Npc(id)) throw std::runtime_error("no NPC \"" + id + "\" in the database");
            e.Owner->Registry().emplace_or_replace<NpcComponent>(e.Handle, NpcComponent{ id });
            Npc(e);
            return NpcRef{ e };
        };
        entity["pickup"] = sol::readonly_property([this](const ScriptEntity& e) -> sol::object {
            if (!e.Has<PickupComponent>()) return sol::make_object(*Lua, sol::lua_nil);
            const auto& p = e.Get<PickupComponent>();
            const ItemDef* d = DB().Item(p.Item);
            return sol::make_object(*Lua, Lua->create_table_with("item", p.Item, "count", p.Count, "name", d ? d->Name : p.Item));
        });

        sol::table scene = lua["scene"];
        // a new NPC of the database at a position (its model, graph, script and body from the database)
        scene.set_function("spawn_npc", [this](const std::string& id, sol::optional<glm::vec3> pos, sol::optional<float> yaw) {
            if (!DB().Npc(id)) throw std::runtime_error("no NPC \"" + id + "\" in the database");
            const entt::entity e = Characters::MakeNpc(*ActiveScene, DB(), id, Resources, Prefabs);
            auto& t = ActiveScene->Registry().get<TransformComponent>(e);
            if (pos) t.Position = *pos;
            if (yaw) t.Rotation.y = *yaw;
            Characters::Prepare(ActiveScene->Registry().get<NpcComponent>(e), DB(), Rng);
            return Wrap(e);
        });
        scene.set_function("spawn_pickup", [this](const std::string& item, sol::optional<int> count, sol::optional<glm::vec3> pos) {
            if (!DB().Item(item)) throw std::runtime_error("no item \"" + item + "\" in the database");
            return Wrap(Characters::MakePickup(*ActiveScene, DB(), item, count.value_or(1), pos.value_or(glm::vec3(0.0f)), Resources, Prefabs));
        });
        // the pickups (items lying in the world), nearest first; within `radius` of `pos` if given
        scene.set_function("pickups", [this](sol::optional<glm::vec3> pos, sol::optional<float> radius) {
            std::vector<std::pair<float, entt::entity>> found;
            for (auto [e, p] : ActiveScene->Registry().view<PickupComponent>().each()) {
                float d = 0.0f;
                if (pos) {
                    d = glm::length(glm::vec3(ActiveScene->GetWorldMatrix(e)[3]) - *pos);
                    if (radius && d > *radius) continue;
                }
                found.push_back({ d, e });
            }
            std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            sol::table t = Lua->create_table();
            for (const auto& f : found) t.add(Wrap(f.second));
            return t;
        });
        // every NPC (optionally only those with this database id), alive ones only unless `dead` is true
        scene.set_function("npcs", [this](sol::optional<std::string> id, sol::optional<bool> dead) {
            sol::table t = Lua->create_table();
            for (auto [e, n] : ActiveScene->Registry().view<NpcComponent>().each()) {
                if (id && !id->empty() && n.Id != *id) continue;
                if (n.Dead && !dead.value_or(false)) continue;
                t.add(Wrap(e));
            }
            return t;
        });
    }

    // Every queued event goes to every script with on_event(self, name, data). Events emitted meanwhile
    // are delivered in the same call, a few rounds deep at most.
    void ScriptEngine::Impl::DispatchEvents() {
        for (int round = 0; round < 8 && !Events.empty(); round++) {
            std::vector<QueuedEvent> batch;
            batch.swap(Events);
            std::vector<entt::entity> handles;
            for (auto& [h, inst] : Instances) handles.push_back(h);
            for (const QueuedEvent& ev : batch) QuestOnEvent(ev.Name, ev.Data);   // their own events go out next round
            for (const QueuedEvent& ev : batch)
                for (entt::entity h : handles) {
                    auto it = Instances.find(h);
                    if (it == Instances.end() || !it->second.Enabled || !it->second.OnEvent.valid()) continue;
                    Check(it->second.OnEvent(it->second.Self, ev.Name, ev.Data), it->second, "on_event");
                }
        }
        if (!Events.empty()) {
            ReportError("[script] events: still emitting after 8 rounds (events that emit each other?); dropped "
                + std::to_string(Events.size()));
            Events.clear();
        }
    }

    // Scripts/Lib/*.lua (in name order) run once in the shared globals when scripts start: code every
    // script can call, without each one loading it. The engine's libraries first (EngineAssets/Scripts/Lib:
    // the dialogue runner), then the project's own (Assets/Scripts/Lib), which may build on them.
    void ScriptEngine::Impl::LoadLibraries() {
        namespace fs = std::filesystem;
        std::vector<std::string> roots = { EngineDir, AssetDir };
        {   // then each DLC / mod's own (lowest priority first)
            const auto mounts = Mounts::List();
            for (auto it = mounts.rbegin(); it != mounts.rend(); ++it) roots.push_back(it->Folder);
        }
        for (const std::string& root : roots) {
            std::error_code ec;
            if (root.empty()) continue;
            const fs::path dir = fs::u8path(root) / "Scripts" / "Lib";
            if (!fs::is_directory(dir, ec)) continue;
            std::vector<fs::path> files;
            for (const auto& f : fs::directory_iterator(dir, ec))
                if (f.path().extension() == ".lua") files.push_back(f.path());
            std::sort(files.begin(), files.end());
            for (const fs::path& f : files) {
                auto r = Lua->safe_script_file(f.string(), sol::script_pass_on_error);
                if (!r.valid()) {
                    sol::error err = r;
                    ReportError("[script] Scripts/Lib/" + f.filename().string() + " (load): " + err.what());
                }
            }
        }
    }

    // ---------------------------------------------------------------- instances
    void ScriptEngine::Impl::ReportError(const std::string& msg) {
        ENGINE_ERROR("{}", msg);
        Errors.push_back(msg);
        if (Errors.size() > 8) Errors.erase(Errors.begin());
    }

    bool ScriptEngine::Impl::Check(const sol::protected_function_result& r, ScriptInstance& inst, const char* what) {
        if (r.valid()) return true;
        sol::error err = r;
        ReportError(std::string("[script] ") + inst.Path + " (" + what + "): " + err.what());
        inst.Enabled = false;   // one error report, not one per frame
        return false;
    }

    RawInput ScriptEngine::Impl::GatherRaw() {
        RawInput r;
        for (int k = kKeyFirst; k < kKeyCount; k++) if (Input::IsKeyDown(k) || SimKeys[k]) r.Keys.push_back((uint16_t)k);
        for (int b = 0; b < kMouseCount; b++) if (Input::IsMouseButtonDown(b)) r.Mouse |= 1u << b;
        r.Pad = SimPad ? SimPadState : Input::Gamepad();
        if (SimPointer) { r.PtrX = Sim.X; r.PtrY = Sim.Y; r.PtrInside = Sim.Inside; r.PtrDown = Sim.Down; r.PtrRight = Sim.RightDown; r.Wheel = Sim.Wheel; }
        else { r.PtrX = DevPtrX; r.PtrY = DevPtrY; r.PtrInside = DevPtrInside; r.PtrDown = DevPtrDown; r.PtrRight = DevPtrRight; r.Wheel = DevWheel; }
        // Mouse look: how far the held cursor moved since the last frame (nothing while it is free)
        if (SimMouse) { r.MouseDX = SimMouseDX; r.MouseDY = SimMouseDY; }
        else if (MouseLockApplied) {
            const auto [x, y] = Input::GetMousePosition();
            if (MousePrevValid) { r.MouseDX = x - MousePrevX; r.MouseDY = y - MousePrevY; }
            MousePrevX = x; MousePrevY = y; MousePrevValid = true;
        }
        if (KeyboardAllowed) r.Text = Input::TextEvents();
        r.Text.insert(r.Text.end(), SimText.begin(), SimText.end());
        SimText.clear();
        r.Aspect = DevAspect;
        return r;
    }

    void ScriptEngine::Impl::SampleInput(const RawInput& raw) {
        KeyPrev = KeyNow;
        MousePrev = MouseNow;
        PadPrev = PadNow;
        // While a text field has the keyboard the game sees no keys; keys still held when it lets go stay up until
        // released (the Enter that submitted a name doesn't also press "interact")
        const bool typing = UIC.KeyboardFocused();
        std::array<bool, kKeyCount> held{};
        for (uint16_t k : raw.Keys) if (k < kKeyCount) held[k] = true;
        for (int k = kKeyFirst; k < kKeyCount; k++) {
            const bool down = held[k];
            if (typing) KeyMasked[k] = down;
            else if (!down) KeyMasked[k] = false;
            KeyNow[k] = down && !typing && !KeyMasked[k];
        }
        for (int b = 0; b < kMouseCount; b++)       MouseNow[b] = (raw.Mouse >> b) & 1u;
        PadNow = raw.Pad;
        ApplyGamepadDeadZones(PadNow, Actions.StickDeadZone, Actions.TriggerDeadZone);

        InputFrame frame;
        frame.Keys = KeyNow.data();   frame.KeyCount = kKeyCount;
        frame.Mouse = MouseNow.data(); frame.MouseCount = kMouseCount;
        frame.Pad = &PadNow;
        Actions.Update(frame);

        // The device used last (for button prompts): a key or mouse press, or a pad button / a stick pushed past half
        bool keyboard = false, pad = false;
        for (int k = kKeyFirst; k < kKeyCount && !keyboard; k++) keyboard = KeyNow[k] && !KeyPrev[k];
        for (int b = 0; b < kMouseCount && !keyboard; b++)       keyboard = MouseNow[b] && !MousePrev[b];
        if (PadNow.Connected) {
            for (int b = 0; b < Pad::ButtonCount && !pad; b++) pad = PadNow.Buttons[b] && !PadPrev.Buttons[b];
            for (int a = 0; a < Pad::AxisCount && !pad; a++)
                pad = std::abs(PadNow.Axes[a]) >= 0.5f && std::abs(PadPrev.Axes[a]) < 0.5f;
        }
        if (pad) LastDevice = "gamepad";
        else if (keyboard) LastDevice = "keyboard";
    }

    void ScriptEngine::Impl::LoadInputMap() {
        std::string error;
        std::vector<std::string> warnings;
        if (!BaseActions.LoadFile(Mounts::File(AssetDir, InputMap::kPath), error, warnings)) ReportError("[input] " + error);
        BaseActions.AddMissing(nlohmann::json::parse(InputMap::UIDefaultJson()), warnings);   // ui_up ... ui_secondary unless the file has them
        for (const auto& w : warnings) ReportError("[input] " + w);
        Actions = BaseActions;
        ApplyInputOverrides();
    }

    void ScriptEngine::Impl::ApplyInputOverrides() {
        InputMap next = BaseActions;
        std::vector<std::string> warnings;
        next.ApplyOverrides(InputOverrides, warnings);
        for (const auto& w : warnings) LOG_WARN("[input] player bindings: {}", w);   // a stale settings file: not a script error
        next.CopyStateFrom(Actions);
        Actions = std::move(next);
        // What actually applied (drops entries for actions the project no longer has)
        InputOverrides = Actions.OverridesFrom(BaseActions);
    }

    void ScriptEngine::Impl::StartInstance(entt::entity handle, const std::string& path) {
        if (path.empty()) { Failed.insert(handle); return; }

        ScriptInstance inst;
        inst.Path = path;
        inst.Env = sol::environment(*Lua, sol::create, Lua->globals());   // own globals, falls back to shared ones

        auto loaded = Lua->safe_script_file(Mounts::File(AssetDir, path), inst.Env, sol::script_pass_on_error);
        if (!loaded.valid()) {
            sol::error err = loaded;
            ReportError("[script] " + path + " (load): " + err.what());
            Failed.insert(handle);
            return;
        }

        inst.Self = MakeEntity(handle);
        inst.OnUpdate = inst.Env["on_update"];
        inst.OnDestroy = inst.Env["on_destroy"];
        inst.OnCollisionBegin = inst.Env["on_collision_begin"];
        inst.OnCollisionEnd = inst.Env["on_collision_end"];
        inst.OnTriggerEnter = inst.Env["on_trigger_enter"];
        inst.OnTriggerExit = inst.Env["on_trigger_exit"];
        inst.OnAnimEvent = inst.Env["on_anim_event"];
        inst.OnSave = inst.Env["on_save"];
        inst.OnLoad = inst.Env["on_load"];
        inst.OnEvent = inst.Env["on_event"];

        sol::protected_function onCreate = inst.Env["on_create"];
        auto& stored = Instances.emplace(handle, std::move(inst)).first->second;
        if (onCreate.valid()) Check(onCreate(stored.Self), stored, "on_create");

        // A restored level (or a stream back from memory): hand the script what its on_save returned
        if (RestoreScripts.empty() && LaterRestore.empty()) return;
        const std::string uid = std::to_string(ActiveScene->GetID(handle));
        nlohmann::json found;
        if (auto d = RestoreScripts.find(uid); d != RestoreScripts.end()) found = *d;
        else if (auto l = LaterRestore.find(uid); l != LaterRestore.end()) { found = std::move(*l); LaterRestore.erase(l); }
        auto it = Instances.find(handle);
        if (found.is_null() || it == Instances.end() || !it->second.Enabled || !it->second.OnLoad.valid()) return;
        sol::object value;
        try { value = FromJson(found); }
        catch (const std::exception& ex) { ReportError("[script] " + path + " (on_load data): " + ex.what()); return; }
        Check(it->second.OnLoad(it->second.Self, value), it->second, "on_load");
    }

    void ScriptEngine::Impl::DestroyInstance(entt::entity handle, bool callOnDestroy) {
        auto it = Instances.find(handle);
        if (it == Instances.end()) return;
        if (callOnDestroy && it->second.Enabled && it->second.OnDestroy.valid())
            Check(it->second.OnDestroy(it->second.Self), it->second, "on_destroy");
        Instances.erase(handle);   // by key: on_destroy may have touched the map
    }

    void ScriptEngine::Impl::StartNewInstances(entt::registry& reg) {
        // Collect first: on_create may spawn entities, which changes the view
        std::vector<std::pair<entt::entity, std::string>> todo;
        for (auto h : reg.view<ScriptComponent>())
            if (!Instances.contains(h) && !Failed.contains(h)) todo.emplace_back(h, reg.get<ScriptComponent>(h).Path);
        for (auto& [h, path] : todo)
            if (reg.valid(h)) StartInstance(h, path);
    }

    void ScriptEngine::Impl::FlushDestroys(Scene& scene) {
        // on_destroy may destroy more entities, so loop until nothing is left
        while (!PendingDestroy.empty()) {
            auto pending = std::move(PendingDestroy);
            PendingDestroy.clear();
            for (auto h : pending) {
                if (!scene.Registry().valid(h)) continue;
                DestroyInstance(h, true);
                scene.DestroyEntity(Entity(h, &scene));
            }
        }

        // Swapped scripts: end the old instance; StartNewInstances starts the new file next frame
        auto restart = std::move(PendingRestart);
        PendingRestart.clear();
        for (auto h : restart) {
            DestroyInstance(h, scene.Registry().valid(h));
            Failed.erase(h);
        }
    }

    // ---------------------------------------------------------------- ScriptEngine
    // music.* (AudioEngine's music player). A bare name is Music/<name>.json.
    void ScriptEngine::Impl::BindMusic(sol::state& lua) {
        sol::table music = lua.create_named_table("music");
        auto trackPath = [](const std::string& name) {
            if (name.find('/') == std::string::npos && name.find('.') == std::string::npos) return "Music/" + name + ".json";
            return name;
        };
        auto syncOf = [](const std::string& s) {
            if (s == "now") return MusicSync::Now;
            if (s == "beat") return MusicSync::Beat;
            if (s == "bar") return MusicSync::Bar;
            if (s == "end") return MusicSync::End;
            throw std::runtime_error("music: unknown sync '" + s + "' (now, beat, bar, end)");
        };
        auto checkKeys = [](const sol::table& t, std::initializer_list<const char*> keys, const char* fn) {
            for (auto& [k, v] : t) {
                bool ok = false;
                if (k.is<std::string>()) for (const char* n : keys) if (k.as<std::string>() == n) ok = true;
                if (!ok) throw std::runtime_error(std::string(fn) + ": unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
            }
        };
        // music.play(track, { fade = 1, sync = "bar" | "beat" | "now" | "end", volume = 1, intensity }) -> ok, error
        music.set_function("play", [this, trackPath, syncOf, checkKeys](const std::string& track, sol::optional<sol::table> opts) {
            MusicPlayOptions o;
            if (opts) {
                checkKeys(*opts, { "fade", "sync", "volume", "intensity" }, "music.play");
                o.Fade = std::max(opts->get<sol::optional<float>>("fade").value_or(o.Fade), 0.0f);
                if (auto s = opts->get<sol::optional<std::string>>("sync")) o.Sync = syncOf(*s);
                o.Volume = std::max(opts->get<sol::optional<float>>("volume").value_or(o.Volume), 0.0f);
                if (auto i = opts->get<sol::optional<float>>("intensity")) o.Intensity = std::clamp(*i, 0.0f, 1.0f);
            }
            std::string err;
            const bool ok = Audio && Audio->PlayMusic(trackPath(track), o, &err);
            if (!Audio) err = "no audio";
            return std::make_tuple(ok, ok ? sol::optional<std::string>() : sol::optional<std::string>(err));
        });
        // music.stop({ fade = 1, sync = "now" })
        music.set_function("stop", [this, syncOf, checkKeys](sol::optional<sol::table> opts) {
            float fade = 1.0f;
            MusicSync sync = MusicSync::Now;
            if (opts) {
                checkKeys(*opts, { "fade", "sync" }, "music.stop");
                fade = std::max(opts->get<sol::optional<float>>("fade").value_or(fade), 0.0f);
                if (auto s = opts->get<sol::optional<std::string>>("sync")) sync = syncOf(*s);
            }
            if (Audio) Audio->StopMusic(fade, sync);
        });
        // music.intensity([value [, seconds = 1]]) -> the intensity now (layers follow it over `seconds`)
        music.set_function("intensity", [this](sol::optional<float> v, sol::optional<float> seconds) {
            if (!Audio) return 0.0f;
            if (v) Audio->SetMusicIntensity(*v, seconds.value_or(1.0f));
            return Audio->GetMusicState().Intensity;
        });
        // music.layer(name, volume [, seconds = 1]) -> false if the track has no such layer
        music.set_function("layer", [this](const std::string& name, float volume, sol::optional<float> seconds) {
            return Audio && Audio->SetMusicLayer(name, volume, seconds.value_or(1.0f));
        });
        // music.stinger(sound, { sync = "beat", volume = 1 }) -> ok, error: a one-shot on the music bus, on the beat
        music.set_function("stinger", [this, syncOf, checkKeys](const std::string& sound, sol::optional<sol::table> opts) {
            MusicSync sync = MusicSync::Beat;
            float volume = 1.0f;
            if (opts) {
                checkKeys(*opts, { "sync", "volume" }, "music.stinger");
                if (auto s = opts->get<sol::optional<std::string>>("sync")) sync = syncOf(*s);
                volume = std::max(opts->get<sol::optional<float>>("volume").value_or(volume), 0.0f);
            }
            std::string err;
            const bool ok = Audio && Audio->PlayStinger(sound, sync, volume, &err);
            if (!Audio) err = "no audio";
            return std::make_tuple(ok, ok ? sol::optional<std::string>() : sol::optional<std::string>(err));
        });
        music.set_function("playing", [this]() -> sol::optional<std::string> {   // the current track (also while pending), or nil
            if (!Audio) return sol::nullopt;
            const MusicState s = Audio->GetMusicState();
            if (s.Track.empty()) return sol::nullopt;
            return s.Track;
        });
        // music.state() = { track, playing, pending, time, length, bpm, beats_per_bar, beat, bar, beats (time in beats),
        // intensity, intensity_target, fading, layers = { name = level }, targets = { name = level it goes to } }
        music.set_function("state", [this](sol::this_state ts) {
            sol::state_view L(ts);
            sol::table t = L.create_table();
            const MusicState s = Audio ? Audio->GetMusicState() : MusicState{};
            if (!s.Track.empty()) t["track"] = s.Track;
            t["playing"] = s.Playing; t["pending"] = s.Pending;
            t["time"] = s.Time; t["length"] = s.Length; t["bpm"] = s.Bpm; t["beats_per_bar"] = s.BeatsPerBar;
            t["beat"] = s.Beat; t["bar"] = s.Bar; t["beats"] = s.Time * s.Bpm / 60.0;
            t["intensity"] = s.Intensity; t["intensity_target"] = s.IntensityTarget; t["fading"] = s.Fading;
            sol::table layers = L.create_table(), targets = L.create_table();
            for (const MusicLayerState& l : s.Layers) { layers[l.Name] = l.Level; targets[l.Name] = l.Target; }
            t["layers"] = layers;
            t["targets"] = targets;
            return t;
        });
    }

    ScriptEngine::ScriptEngine(std::string assetDir, std::string engineDir, PhysicsWorld* physics, AudioEngine* audio) : m_Impl(std::make_unique<Impl>()) {
        m_Impl->EngineDir = std::move(engineDir);
        m_Impl->AssetDir = std::move(assetDir);
        m_Impl->Physics = physics;
        m_Impl->Audio = audio;
    }

    ScriptEngine::~ScriptEngine() {
        if (m_Impl && m_Impl->Lua) ScriptDebugger::Get().Detach(m_Impl->Lua->lua_state());
    }

    void ScriptEngine::SetResources(const ResourceRegistry& resources) { m_Impl->Resources = resources; }
    void ScriptEngine::SetPrefabs(PrefabLibrary* prefabs) { m_Impl->Prefabs = prefabs; }
    void ScriptEngine::SetNavigation(NavGrid* nav) { m_Impl->Nav = nav; }
    void ScriptEngine::SetNavMesh(NavMesh* mesh) { m_Impl->NavM = mesh; }
    void ScriptEngine::SetNavMeshSettings(const NavMeshSettings& s) { m_Impl->SceneMeshConfig = s; m_Impl->MeshConfig = s; }
    void ScriptEngine::SetFog(FogOfWar* fog) { m_Impl->Fog = fog; }
    void ScriptEngine::SetStreams(LevelStreamer* streams) { m_Impl->Streams = streams; }
    void ScriptEngine::DestroyLater(entt::entity e) { m_Impl->PendingDestroy.push_back(e); }
    void ScriptEngine::AddScriptRestore(const nlohmann::json& scripts) {
        if (scripts.is_object()) m_Impl->LaterRestore.update(scripts);
    }
    void ScriptEngine::SetViewAspect(float aspect) {
        if (aspect <= 0.0f) return;
        m_Impl->DevAspect = aspect;
        if (!m_Impl->ReplayIn) m_Impl->ViewAspect = aspect;   // (a replay keeps its own)
    }
    void ScriptEngine::SetMapBaker(MapBaker baker) { m_Impl->Baker = std::move(baker); }

    bool ScriptEngine::Impl::MarkerTarget(const std::string& m, glm::vec3& pos, entt::entity& entity) const {
        entity = entt::null;
        float x, y, z;
        char rest;
        if (std::sscanf(m.c_str(), " %f , %f , %f %c", &x, &y, &z, &rest) == 3) { pos = glm::vec3(x, y, z); return true; }
        auto& reg = ActiveScene->Registry();
        for (auto h : reg.view<TagComponent>())
            if (reg.get<TagComponent>(h).Tag == m) { entity = h; pos = glm::vec3(ActiveScene->GetWorldMatrix(h)[3]); return true; }
        return false;
    }
    void ScriptEngine::SetHost(ScriptHost* host) { m_Impl->Host = host; }
    void ScriptEngine::SetVideo(VideoHost* video) { m_Impl->Video = video; }

    void ScriptEngine::SetSettingsFile(const std::string& file) {
        m_Impl->SettingsFile = file;
        nlohmann::json p;
        if (ReadSettingsSection(file, "prefs", p) && p.is_object()) m_Impl->Prefs = p;
    }

    void ScriptEngine::SetRestore(nlohmann::json state, bool loading) {
        m_Impl->PendingRestore = std::move(state);
        m_Impl->HasPendingRestore = true;
        m_Impl->PendingLoading = loading;
    }

    nlohmann::json ScriptEngine::CaptureState(const std::function<bool(uint64_t)>& include, bool scriptsOnly) {
        Impl& m = *m_Impl;
        nlohmann::json out = { { "game", nlohmann::json::object() }, { "shared", nlohmann::json::object() },
                               { "scripts", nlohmann::json::object() } };
        if (!m.Lua || !m.ActiveScene) return out;
        for (const char* name : { "game", "shared" }) {
            if (scriptsOnly) break;
            try { sol::object v = (*m.Lua)[name]; out[name] = m.ToJson(v); }
            catch (const std::exception& ex) { m.ReportError(std::string("[script] saving ") + name + ": " + ex.what()); }
        }
        if (!scriptsOnly) {                               // the quest log travels with `game` (levels, saves, restarts)
            if (!out["game"].is_object()) out["game"] = nlohmann::json::object();
            out["game"]["$quests"] = m.Quests.ToJson();
            if (!m.Explored.empty()) {                    // the explored parts of each map, with the campaign
                nlohmann::json ex = nlohmann::json::object();
                for (const auto& [file, mask] : m.Explored) ex[file] = ExploredToText(mask.Cells);
                out["game"]["$explored"] = ex;
            }
        }
        auto& reg = m.ActiveScene->Registry();
        std::vector<entt::entity> handles;               // on_save may (wrongly) start or stop scripts
        for (auto& [h, inst] : m.Instances) handles.push_back(h);
        for (entt::entity h : handles) {
            auto it = m.Instances.find(h);
            if (it == m.Instances.end() || !reg.valid(h) || reg.all_of<TransientComponent>(h)) continue;
            ScriptInstance& inst = it->second;
            if (!inst.Enabled || !inst.OnSave.valid()) continue;
            const uint64_t uid = m.ActiveScene->GetID(h);
            if (include && !include(uid)) continue;
            auto result = inst.OnSave(inst.Self);
            if (!m.Check(result, inst, "on_save")) continue;
            sol::object value = result;
            if (value.get_type() == sol::type::lua_nil || value.get_type() == sol::type::none) continue;
            try { out["scripts"][std::to_string(uid)] = m.ToJson(value); }
            catch (const std::exception& ex) { m.ReportError("[script] " + inst.Path + " (on_save): " + ex.what()); }
        }
        // Running behaviour trees: "bt:<uid>" beside the scripts' data, so every path that keeps those keeps these
        for (auto& [h, run] : m.Behaviors) {
            if (!reg.valid(h) || reg.all_of<TransientComponent>(h) || !run.Run.Tree() || !run.Blackboard.valid()) continue;
            if (run.Path.rfind("inline:", 0) == 0) continue;            // inline trees don't outlive the Play
            const uint64_t uid = m.ActiveScene->GetID(h);
            if (include && !include(uid)) continue;
            try {
                out["scripts"]["bt:" + std::to_string(uid)] = { { "path", run.Path }, { "bb", m.ToJson(sol::object(run.Blackboard)) },
                                                                { "run", run.Run.Save() } };
            }
            catch (const std::exception& ex) { m.ReportError("[script] behaviour tree " + run.Path + " (saving its blackboard): " + ex.what()); }
        }
        return out;
    }

    bool ScriptEngine::IsRunning() const { return m_Impl->Lua != nullptr; }
    uint32_t ScriptEngine::InstanceCount() const { return (uint32_t)m_Impl->Instances.size(); }
    const std::vector<std::string>& ScriptEngine::RecentErrors() const { return m_Impl->Errors; }
    const std::vector<ScriptUIItem>& ScriptEngine::UIItems() const { return m_Impl->UI; }

    void ScriptEngine::SetPointer(float x, float y, bool inside, bool down, float wheel, bool rightDown) {
        Impl& m = *m_Impl;                                // used by the next Update (through RawInput)
        m.DevPtrX = x; m.DevPtrY = y; m.DevPtrInside = inside; m.DevPtrDown = down; m.DevWheel = wheel; m.DevPtrRight = rightDown;
    }

    void ScriptEngine::SetReplayInput(const RawInput* input) { m_Impl->ReplayIn = input; }
    const RawInput& ScriptEngine::LastInput() const { return m_Impl->LastRaw; }
    void ScriptEngine::SetDeterministic(bool on) { m_Impl->Deterministic = on; }
    void ScriptEngine::SetRandomSeed(uint32_t seed) { m_Impl->HasSeed = true; m_Impl->Seed = seed; }

    void ScriptEngine::SetUIFonts(ImFont* bold, ImFont* regular) { m_Impl->UIC.SetFonts(bold, regular); }
    void ScriptEngine::SetKeyboard(bool allowed) { m_Impl->KeyboardAllowed = allowed; }

    void ScriptEngine::SetInputOverrides(const nlohmann::json& overrides) {
        Impl& m = *m_Impl;
        m.InputOverrides = overrides.is_object() ? overrides : nlohmann::json::object();
        if (m.Lua) m.ApplyInputOverrides();          // running: at once (else at Start, when input.json is read)
    }
    const nlohmann::json& ScriptEngine::InputOverrides() const { return m_Impl->InputOverrides; }
    const InputMap& ScriptEngine::InputActions() const { return m_Impl->Actions; }
    const InputMap& ScriptEngine::DefaultInputActions() const { return m_Impl->BaseActions; }
    const QuestLog& ScriptEngine::Quests() const { return m_Impl->Quests; }
    bool ScriptEngine::QuestCommand(const std::string& command, const std::string& id) {
        Impl& m = *m_Impl;
        if (!m.Lua) return false;
        const QuestDef* d = m.QuestDefOf(id);
        if (!d) return false;
        std::vector<QuestChange> ch;
        bool ok = false;
        if (command == "start") ok = m.Quests.Start(*d, ch);
        else if (command == "complete") ok = m.Quests.Complete(*d, ch);
        else if (command == "fail") ok = m.Quests.Fail(*d, ch);
        else if (command == "reset") ok = m.Quests.Reset(id);
        m.QuestApply(ch);
        return ok;
    }
    bool ScriptEngine::WantsKeyboard() const { return m_Impl->Lua && m_Impl->UIC.WantsKeyboard(); }
    bool ScriptEngine::ImeCaret(float& x, float& y, float& h) const { return m_Impl->Lua && m_Impl->UIC.ImeCaret(x, y, h); }
    bool ScriptEngine::WantsBack() const { return m_Impl->Lua && m_Impl->UIC.WantsBack(); }

    bool ScriptEngine::ConsumeQuitRequest() {
        const bool q = m_Impl->QuitRequested;
        m_Impl->QuitRequested = false;
        return q;
    }

    bool ScriptEngine::ConsumeRestartRequest() {
        const bool r = m_Impl->RestartRequested;
        m_Impl->RestartRequested = false;
        return r;
    }

    void ScriptEngine::SetMouseLookAllowed(bool allowed) {
        m_Impl->MouseLockAllowed = allowed;
        m_Impl->ApplyMouseLock();
    }

    bool ScriptEngine::MouseLocked() const { return m_Impl->MouseLockApplied; }

    float ScriptEngine::AdvanceTimeScale(float realDt) {
        Impl& m = *m_Impl;
        m.RealDt = realDt;
        m.RealTime += realDt;
        float scale = m.TimeScale;
        if (m.HitStopLeft > 0.0f) {
            scale *= m.HitStopScale;
            m.HitStopLeft -= realDt;               // counted in real time, so a freeze always ends
            if (m.HitStopLeft <= 0.0f) { m.HitStopLeft = 0.0f; m.HitStopScale = 1.0f; }
        }
        return scale;
    }

    std::shared_ptr<const Sequence> ScriptEngine::Impl::LoadSequence(const std::string& path) {
        if (auto it = SequenceOverrides.find(path); it != SequenceOverrides.end()) return it->second;
        auto s = std::make_shared<Sequence>();
        std::string err;
        if (!LoadSequenceFile(Mounts::File(AssetDir, path), *s, &err)) throw std::runtime_error("sequence " + path + ": " + err);
        return s;
    }

    std::shared_ptr<const Sequence> ScriptEngine::Impl::SubSequence(const std::string& path) {
        if (auto it = SequenceOverrides.find(path); it != SequenceOverrides.end()) return it->second;
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(Mounts::File(AssetDir, path), ec);
        if (ec) {
            if (SubWarned.insert(path).second) ENGINE_WARN("Sequence: no sub-sequence file {}", path);
            return nullptr;
        }
        auto& c = SubSequences[path];
        if (!c.Seq || c.Time != time) {
            auto s = std::make_shared<Sequence>();
            std::string err;
            if (!LoadSequenceFile(Mounts::File(AssetDir, path), *s, &err)) {
                if (SubWarned.insert(path).second) ENGINE_WARN("Sequence: sub-sequence {}: {}", path, err);
                c.Seq = nullptr;
                return nullptr;
            }
            c.Seq = std::move(s);
            c.Time = time;
        }
        return c.Seq;
    }

    int ScriptEngine::Impl::PlaySequence(std::shared_ptr<const Sequence> seq, const std::string& name, const SequencePlayer::Options& o) {
        Sequences.SetLoad([this](const std::string& path) { return SubSequence(path); });
        const int id = Sequences.Play(std::move(seq), name, *ActiveScene, o);
        if (id && Events.size() < 1024)
            Events.push_back({ "sequence_started", sol::make_object(*Lua, Lua->create_table_with("sequence", name, "id", id)) });
        return id;
    }

    void ScriptEngine::Impl::UpdateSequences(Scene& scene, float dt) {
        SequenceHooks hooks;
        hooks.Load = [this](const std::string& path) { return SubSequence(path); };
        hooks.Sound = [this, &scene](const SeqKey& k, entt::entity at) {
            if (!Audio) return;
            AudioBus bus = AudioBus::SFX;
            if (!AudioBusFromName(k.Bus, bus)) bus = AudioBus::SFX;
            if (at != entt::null && scene.Registry().valid(at)) Audio->PlayAt(k.Text, glm::vec3(scene.GetWorldMatrix(at)[3]), k.Value, 1.0f, bus);
            else Audio->Play(k.Text, k.Value, 1.0f, bus);
        };
        hooks.Event = [this](const std::string& seq, const SeqKey& k) {
            if (Events.size() >= 1024) return;
            nlohmann::json data = k.Data.is_object() ? k.Data : nlohmann::json::object();
            data["sequence"] = seq;
            data["time"] = k.Time;
            Events.push_back({ k.Text, FromJson(data) });
        };
        std::vector<SequencePlayer::Ended> ended;
        Sequences.Update(scene, dt, hooks, ended);
        for (const auto& e : ended)
            if (Events.size() < 1024)
                Events.push_back({ "sequence_ended", sol::make_object(*Lua, Lua->create_table_with("sequence", e.Name, "id", e.Id)) });
    }

    int ScriptEngine::Impl::StartRecording(const std::vector<entt::entity>& entities, float rate) {
        if (!ActiveScene) return 0;
        std::vector<SequenceRecorder::Target> targets;
        for (entt::entity e : entities) {
            if (!ActiveScene->Registry().valid(e)) continue;
            const auto* tag = ActiveScene->Registry().try_get<TagComponent>(e);
            targets.push_back({ tag ? tag->Tag : std::string(), e });
        }
        if (targets.empty()) return 0;
        const int id = NextRecorder++;
        Recorders[id].Start(*ActiveScene, std::move(targets), rate);
        return id;
    }
    int ScriptEngine::StartRecording(const std::vector<entt::entity>& entities, float rate) {
        return m_Impl->Lua ? m_Impl->StartRecording(entities, rate) : 0;
    }
    float ScriptEngine::RecordingTime(int id) const {
        auto it = m_Impl->Recorders.find(id);
        return it != m_Impl->Recorders.end() && it->second.Active() ? it->second.Time() : -1.0f;
    }
    std::vector<SeqTrack> ScriptEngine::StopRecording(int id, float& length, float positionTolerance, float angleTolerance) {
        auto it = m_Impl->Recorders.find(id);
        length = 0.0f;
        if (it == m_Impl->Recorders.end()) return {};
        length = it->second.Time();
        std::vector<SeqTrack> tracks = it->second.Finish(positionTolerance, angleTolerance);
        m_Impl->Recorders.erase(it);
        return tracks;
    }

    int ScriptEngine::PlaySequence(const std::string& path, float start) {
        Impl& m = *m_Impl;
        if (!m.Lua || !m.ActiveScene) return 0;
        try {
            SequencePlayer::Options o;
            o.Start = start;
            return m.PlaySequence(m.LoadSequence(path), path, o);
        }
        catch (const std::exception& ex) { m.ReportError(std::string("[script] ") + ex.what()); return 0; }
    }
    void ScriptEngine::StopSequence(const std::string& path) {
        if (m_Impl->Lua && m_Impl->ActiveScene) m_Impl->Sequences.StopNamed(path, *m_Impl->ActiveScene);
    }
    float ScriptEngine::SequenceTime(const std::string& path) const { return m_Impl->Sequences.TimeNamed(path); }
    void ScriptEngine::SetSequenceOverride(const std::string& path, std::shared_ptr<const Sequence> seq) {
        if (seq) m_Impl->SequenceOverrides[path] = std::move(seq);
        else m_Impl->SequenceOverrides.erase(path);
    }

    void ScriptEngine::EmitEvent(const std::string& name, const nlohmann::json& data) {
        Impl& m = *m_Impl;
        if (!m.Lua || m.Events.size() >= 1024) return;
        m.Events.push_back({ name, m.FromJson(data) });
    }

    bool ScriptEngine::Impl::MigrateView(const nlohmann::json& save, int from, nlohmann::json& view, std::string& error) {
        using json = nlohmann::json;
        if (!Lua) { error = "the scripts aren't running"; return false; }
        view = { { "version", from }, { "game", save.value("game", json::object()) }, { "levels", json::object() } };
        if (save.contains("meta")) view["meta"] = save["meta"];
        if (auto v = save.find("visited"); v != save.end() && v->is_object())
            for (auto& [k, lvl] : v->items())
                view["levels"][k] = { { "shared", lvl.value("shared", json::object()) }, { "scripts", lvl.value("scripts", json::object()) } };
        const std::string level = save.value("level", std::string());
        if (!level.empty() && save.contains("current")) {
            const json& cur = save["current"];
            view["levels"][level] = { { "shared", cur.value("shared", json::object()) }, { "scripts", cur.value("scripts", json::object()) } };
        }
        if (from >= SaveVersion) return true;
        struct Raw { bool& f; Raw(bool& b) : f(b) { f = true; } ~Raw() { f = false; } } raw(RawEntities);
        sol::object t = FromJson(view);
        for (int v = from; v < SaveVersion; v++) {
            auto it = Migrations.find(v);
            if (it == Migrations.end()) continue;       // no step: nothing changed between those versions
            sol::protected_function_result r = it->second(t, v);
            if (!r.valid()) {
                sol::error err = r;
                error = "saves.migration(" + std::to_string(v) + "): " + err.what();
                return false;
            }
            if (r.return_count() > 0 && r.get<sol::object>(0).is<sol::table>()) t = r.get<sol::object>(0);
            if (!t.is<sol::table>()) { error = "saves.migration(" + std::to_string(v) + ") left no save table"; return false; }
            t.as<sol::table>()["version"] = v + 1;
        }
        view = ToJson(t);
        if (!view.is_object()) { error = "a migration made the save something other than a table"; return false; }
        view["version"] = SaveVersion;
        return true;
    }

    int ScriptEngine::GameSaveVersion() const { return m_Impl->SaveVersion; }

    bool ScriptEngine::MigrateSave(nlohmann::json& save, int from, std::string& error) {
        using json = nlohmann::json;
        Impl& m = *m_Impl;
        json view;
        if (!m.MigrateView(save, from, view, error)) return false;
        auto table = [](const json& j) { return j.is_object() || j.is_array() ? j : json::object(); };
        save["game"] = table(view.value("game", json::object()));
        if (view.contains("meta")) save["meta"] = view["meta"]; else save.erase("meta");
        const std::string level = save.value("level", std::string());
        if (auto lv = view.find("levels"); lv != view.end() && lv->is_object())
            for (auto& [k, v] : lv->items()) {
                json* target = nullptr;
                if (k == level && save.contains("current")) target = &save["current"];
                else if (save.contains("visited") && save["visited"].contains(k)) target = &save["visited"][k];
                if (!target || !v.is_object()) continue;   // (a migration can't add a level the player never saw)
                if (v.contains("shared")) (*target)["shared"] = table(v["shared"]);
                if (v.contains("scripts")) (*target)["scripts"] = table(v["scripts"]);
            }
        save["gameVersion"] = m.SaveVersion;
        return true;
    }

    void ScriptEngine::Start(Scene& scene) {
        Impl& m = *m_Impl;
        if (m.Lua) Stop(scene);

        m.ActiveScene = &scene;
        m.Time = 0.0f;
        m.RealTime = m.RealDt = 0.0f;
        m.TimeScale = 1.0f;
        m.HitStopLeft = 0.0f;
        m.HitStopScale = 1.0f;
        m.MouseLockWanted = false;
        m.ApplyMouseLock();
        m.SimMouse = false;
        m.MouseDX = m.MouseDY = 0.0f;
        m.NavTried = false;
        m.NavConfig = NavSettings{};
        m.MeshTried = false;
        m.MeshConfig = m.SceneMeshConfig;
        m.NavUnits.clear();
        m.Doors.clear();
        m.NavClock = 0.0f;
        m.UIC.Reset();
        m.UIC.SetDirection("auto");
        m.SimPreeditOn = false;
        m.DragPayload = sol::object();
        m.SimPointer = false;
        m.UIWarned = false;
        m.Errors.clear();
        Localization::Get().Ensure(m.AssetDir);   // string tables (re-read when changed; the language stays)
        m.Subs.SetAssetDir(m.AssetDir);            // Data/subtitles.json
        m.Subs.Clear();
        if (m.Audio) m.Audio->TakeStarted();       // (sounds of before Play)
        m.Lua = std::make_unique<sol::state>();
        m.BindApi();
        // the script debugger (breakpoints, stepping; Scripting/ScriptDebugger) and its error handler, which every
        // protected call made from now on uses (it breaks on errors when asked, and passes the message on)
        ScriptDebugger::Get().Attach(m.Lua->lua_state(), m.AssetDir, m.EngineDir);
        sol::protected_function::set_default_handler((*m.Lua)["__mdb_error_handler"]);
        m.SimPad = false;
        m.SimKeys.fill(false);
        m.LoadInputMap();
        if (m.HasSeed) {            // the same rolls every time (replays): math.random and the engine's own (loot, chances)
            (*m.Lua)["math"]["randomseed"]((lua_Integer)m.Seed);
            m.Rng.seed(m.Seed);
            m.HasSeed = false;
        }
        {   // twice: keys, buttons and actions already held when Play starts don't count as pressed. Records and replays
            // start from nothing held, so both see the same first presses
            RawInput held;
            if (!m.Deterministic) {
                for (int k = kKeyFirst; k < kKeyCount; k++) if (Input::IsKeyDown(k) || m.SimKeys[k]) held.Keys.push_back((uint16_t)k);
                for (int b = 0; b < kMouseCount; b++) if (Input::IsMouseButtonDown(b)) held.Mouse |= 1u << b;
                held.Pad = Input::Gamepad();
            }
            m.SampleInput(held);
            m.SampleInput(held);
        }

        // A restored level or a level change: `game` and `shared` come back before any on_create
        m.Quests.Clear();
        m.ClearExplored();
        if (m.HasPendingRestore) {
            nlohmann::json& r = m.PendingRestore;
            if (auto g = r.find("game"); g != r.end() && g->is_object())
                if (auto q = g->find("$quests"); q != g->end()) { m.Quests.FromJson(*q); g->erase(q); }
            if (auto g = r.find("game"); g != r.end() && g->is_object())
                if (auto ex = g->find("$explored"); ex != g->end()) {
                    if (ex->is_object())
                        for (auto it = ex->begin(); it != ex->end(); ++it) {
                            if (!it.value().is_string()) continue;
                            auto& mask = m.Explored[it.key()];
                            mask.Cells = ExploredFromText(it.value().get<std::string>());
                            m.PublishExplored(it.key(), mask);
                        }
                    g->erase(ex);
                }
            for (const char* name : { "game", "shared" }) {
                auto it = r.find(name);
                if (it == r.end() || !(it->is_object() || it->is_array())) continue;
                try { (*m.Lua)[name] = m.FromJson(*it); }
                catch (const std::exception& ex) { m.ReportError(std::string("[script] restoring ") + name + ": " + ex.what()); }
            }
            if (auto it = r.find("scripts"); it != r.end() && it->is_object()) {
                m.RestoreScripts = *it;
                for (auto& [k, v] : it->items()) if (k.rfind("bt:", 0) == 0) m.RestoreBehaviors[k] = v;
            }
            m.Loading = m.PendingLoading;
            m.HasPendingRestore = false;
            m.PendingRestore = nullptr;
        }

        m.LoadLibraries();          // Scripts/Lib/*.lua: shared code (e.g. the dialogue runner) in the globals
        m.PrepareNpcs(scene);       // NPCs come to life before any on_create reads their stats

        // Start everything now so on_create runs before the first frame
        m.StartNewInstances(scene.Registry());
        m.FlushDestroys(scene);
        m.Loading = false;
        m.RestoreScripts = nlohmann::json::object();
        ENGINE_INFO("Scripts started: {} running", m.Instances.size());
    }

    void ScriptEngine::Update(Scene& scene, float dt) {
        Impl& m = *m_Impl;
        if (!m.Lua) return;
        m.ActiveScene = &scene;
        m.Time += dt;
        m.FrameDt = dt;
        m.UpdateCount++;
        for (auto& p : m.TestPeers) {       // net.test_peer: the second peer takes its frame too
            p->S->Update(dt);
            for (NetEvent& e : p->S->TakeEvents()) if (p->Events.size() < 4096) p->Events.push_back(std::move(e));
        }
        // This frame's input: the devices and test hooks, or a replay's frame (the real cursor isn't tracked meanwhile,
        // so mouse look doesn't jump when the replay ends)
        if (m.ReplayIn) { m.LastRaw = *m.ReplayIn; m.SimText.clear(); m.MousePrevValid = false; }
        else m.LastRaw = m.GatherRaw();
        const RawInput& raw = m.LastRaw;
        m.MouseDX = raw.MouseDX; m.MouseDY = raw.MouseDY;
        m.ViewAspect = raw.Aspect;
        m.PtrClicked = raw.PtrDown && !m.PtrDown && raw.PtrInside;   // pressed this frame, over the view
        m.PtrX = raw.PtrX; m.PtrY = raw.PtrY; m.PtrInside = raw.PtrInside; m.PtrDown = raw.PtrDown;
        m.PtrWheel = raw.Wheel; m.PtrRightDown = raw.PtrRight;
        // Subtitles: sounds started since last frame queue their cues (Data/subtitles.json); lines age
        if (m.Audio) for (const AudioStarted& s : m.Audio->TakeStarted()) {
            m.Subs.OnSound(s, m.Audio->ListenerPosition());
            if (s.Spatial && s.Bus == AudioBus::SFX)          // AI hearing: 3D sound effects, heard within half their reach
                m.Percept.Noise({ s.Position, s.Reach * 0.5f, s.Entity, "sound", s.Clip });
        }
        m.Subs.Update(dt, m.Audio ? m.Audio->ListenerPosition() : glm::vec3(0.0f), m.Audio ? m.Audio->ListenerForward() : glm::vec3(0, 0, -1));
        m.UIC.SetReduceMotion(m.Access.ReduceMotion);
        m.UI.clear();               // a paused game keeps showing the last frame's UI (and decals)
        scene.Decals.clear();       // decal.draw is per frame too
        if (m.Fog) m.Fog->BeginFrame();   // fog.reveal is per frame too
        {
            const UIPointerState p{ raw.PtrX, raw.PtrY, raw.PtrInside, raw.PtrDown, raw.PtrRight, raw.Wheel };
            m.SampleInput(raw);    // before the UI frame: its navigation comes from the ui_* actions
            m.UIC.SetTextEvents(raw.Text);
            if (m.SimPreeditOn) m.UIC.SetPreedit(m.SimPreedit, m.SimPreeditCursor);
            else if (m.KeyboardAllowed && !m.ReplayIn) m.UIC.SetPreedit(Input::Preedit(), Input::PreeditCursor());
            else m.UIC.SetPreedit("", 0);
            m.UIC.SetNav(m.NavInput());
            m.UIC.BeginFrame(m.UI, m.ViewAspect, p, dt);
            if (m.UIC.DragEndedLastFrame()) m.DragPayload = sol::object();
        }
        auto& reg = scene.Registry();

        // Drop instances whose entity was deleted from C++ (editor Delete, G) or lost its script
        for (auto it = m.Instances.begin(); it != m.Instances.end();) {
            if (!reg.valid(it->first) || !reg.all_of<ScriptComponent>(it->first)) it = m.Instances.erase(it);
            else ++it;
        }

        // Start scripted entities that appeared while playing (spawned, cloned, add_script)
        m.StartNewInstances(reg);

        // NPCs: new ones come to life, running effects advance (deaths drop their loot)
        m.RefreshDatabase();
        m.PrepareNpcs(scene);
        m.TickNpcs(scene, dt);

        // Snapshot the handles: on_update may add or remove instances (add_script, clone + start)
        std::vector<entt::entity> handles;
        handles.reserve(m.Instances.size());
        for (auto& [h, inst] : m.Instances) handles.push_back(h);
        for (auto h : handles) {
            auto it = m.Instances.find(h);
            if (it == m.Instances.end() || !it->second.Enabled || !it->second.OnUpdate.valid()) continue;
            m.Check(it->second.OnUpdate(it->second.Self, dt), it->second, "on_update");
        }

        m.UpdatePerception(scene, dt);  // what the AI sees and hears, before its trees decide
        m.UpdateBehaviors(scene, dt);   // after on_update (scripts set the blackboard), before sequences
        m.UpdateDoors(dt);              // door links: open when asked (after the walkers asked), close when unused
        m.UpdateSequences(scene, dt);   // after on_update: a cutscene wins over scripts moving the same things
        m.UpdateLipSync(scene, dt);     // after sequences (which may start sounds)
        m.UpdateQuests(dt);         // play time, check objectives (their events go out with the rest)
        if (m.Audio)                // music_started / music_bar / music_ended (seen by the audio engine's last update)
            for (const MusicEvent& me : m.Audio->TakeMusicEvents()) {
                nlohmann::json d = { { "track", me.Track } };
                if (me.Name != "music_started") d["bar"] = me.Bar;
                EmitEvent(me.Name, d);
            }
        for (Online::Event& e : Online::TakeEvents()) EmitEvent(e.Name, e.Data);   // achievements, the overlay
        m.DispatchEvents();         // events.emit from on_update (on_event may destroy things too)
        if (m.Fog) m.Fog->EndFrame(scene.Fog, dt);   // what was revealed this frame: explored, faded, drawn
        m.FlushDestroys(scene);
        if (const int open = m.UIC.EndFrame(); open > 0 && !m.UIWarned) {   // a begin_* without its end_*
            m.UIWarned = true;
            m.ReportError("[script] ui: " + std::to_string(open) + " ui.begin_* call(s) without ui.end_* (closed automatically)");
        }
    }

    void ScriptEngine::DispatchCollisions(Scene& scene) {
        Impl& m = *m_Impl;
        if (!m.Lua || !m.Physics) return;
        m.ActiveScene = &scene;

        // Recordings sample here: after the physics step, so they see where bodies ended this frame
        for (auto& [id, rec] : m.Recorders) rec.Sample(scene, m.FrameDt);

        // Copy: a callback can't change this frame's events, but be safe against re-entry anyway
        const std::vector<CollisionEvent> events = m.Physics->Events();

        auto deliver = [&](entt::entity self, entt::entity other, const CollisionEvent& ev, bool selfIsA) {
            auto it = m.Instances.find(self);
            if (it == m.Instances.end() || !it->second.Enabled) return;
            if (!scene.Registry().valid(self)) return;
            ScriptInstance& inst = it->second;
            sol::object o = m.MakeEntity(other);

            if (ev.Trigger) {
                auto& fn = ev.Begin ? inst.OnTriggerEnter : inst.OnTriggerExit;
                if (fn.valid()) m.Check(fn(inst.Self, o), inst, ev.Begin ? "on_trigger_enter" : "on_trigger_exit");
            }
            else if (ev.Begin) {
                if (!inst.OnCollisionBegin.valid()) return;
                // Event normal points A -> B; scripts get it pointing from other to self
                const glm::vec3 n = selfIsA ? -ev.Normal : ev.Normal;
                sol::table hit = m.Lua->create_table_with("point", ev.Point, "normal", n);
                m.Check(inst.OnCollisionBegin(inst.Self, o, hit), inst, "on_collision_begin");
            }
            else if (inst.OnCollisionEnd.valid()) {
                m.Check(inst.OnCollisionEnd(inst.Self, o), inst, "on_collision_end");
            }
        };

        for (const auto& ev : events) {
            deliver(ev.A, ev.B, ev, true);
            deliver(ev.B, ev.A, ev, false);
        }
        // Joints that broke: on_joint_break(self, other, force) to both ends (other is nil for the world)
        const std::vector<JointBreak> breaks = m.Physics->JointBreaks();
        for (const JointBreak& b : breaks) {
            auto call = [&](entt::entity self, entt::entity other) {
                auto it = m.Instances.find(self);
                if (it == m.Instances.end() || !it->second.Enabled || !scene.Registry().valid(self)) return;
                ScriptInstance& inst = it->second;
                sol::protected_function fn = inst.Env["on_joint_break"];
                if (!fn.valid()) return;
                sol::object o = other != entt::null ? m.MakeEntity(other) : sol::make_object(*m.Lua, sol::lua_nil);
                m.Check(fn(inst.Self, o, b.Force), inst, "on_joint_break");
            };
            call(b.Entity, b.Other);
            if (b.Other != entt::null) call(b.Other, b.Entity);
        }
        // Water: on_water_enter(self, water, speed) / on_water_exit(self, water) on the body, "water_entered" /
        // "water_left" { entity, water, speed, point } to everyone, and a splash for a fast fall in
        const std::vector<WaterEvent> water = m.Physics->WaterEvents();
        for (const WaterEvent& w : water) {
            auto& reg = scene.Registry();
            if (auto it = m.Instances.find(w.Entity); it != m.Instances.end() && it->second.Enabled && reg.valid(w.Entity)) {
                ScriptInstance& inst = it->second;
                sol::protected_function fn = inst.Env[w.Entered ? "on_water_enter" : "on_water_exit"];
                sol::object o = reg.valid(w.Water) ? m.MakeEntity(w.Water) : sol::make_object(*m.Lua, sol::lua_nil);
                if (fn.valid()) m.Check(w.Entered ? fn(inst.Self, o, w.Speed) : fn(inst.Self, o), inst, w.Entered ? "on_water_enter" : "on_water_exit");
            }
            if (m.Events.size() < 1024) {
                sol::table d = m.Lua->create_table();
                if (reg.valid(w.Entity)) d["entity"] = m.MakeEntity(w.Entity);
                if (reg.valid(w.Water)) d["water"] = m.MakeEntity(w.Water);
                d["speed"] = w.Speed;
                d["point"] = w.Point;
                m.Events.push_back({ w.Entered ? "water_entered" : "water_left", d });
            }
            const auto* wc = reg.valid(w.Water) ? reg.try_get<WaterComponent>(w.Water) : nullptr;
            if (!w.Entered || !wc || !wc->Splashes || w.Speed < wc->SplashSpeed) continue;
            // a splash: droplets thrown up (more for faster, heavier things), a ripple ring, the sound
            Entity s = scene.CreateEntity("Splash burst");
            s.Get<TransformComponent>().Position = w.Point;
            auto& pe = s.Add<ParticleEmitterComponent>();
            ApplyParticlePreset(pe, "Splash");
            pe.Emitting = false;
            pe.Burst = (int)std::clamp(w.Speed * std::cbrt(std::max(w.Mass, 0.1f)) * 8.0f, 12.0f, 120.0f);
            pe.Speed = { 1.0f + 0.25f * w.Speed, 1.6f + 0.45f * w.Speed };
            pe.DestroyWhenDone = true;
            s.Add<TransientComponent>();
            scene.AddRipple(w.Point, std::clamp(w.Speed / 3.0f, 0.5f, 3.0f));
            if (!wc->SplashSound.empty() && m.Audio)
                m.Audio->PlayAt(wc->SplashSound, w.Point, std::clamp(w.Speed / 8.0f, 0.2f, 1.0f), 1.0f, AudioBus::SFX);
        }
        m.FlushDestroys(scene);
    }

    void ScriptEngine::DispatchAnimationEvents(Scene& scene) {
        Impl& m = *m_Impl;
        if (!m.Lua) return;
        m.ActiveScene = &scene;

        // Copy first: a callback may change animators (play another clip, add events)
        std::vector<std::tuple<entt::entity, std::string, std::string>> fired;
        for (auto [e, an] : scene.Registry().view<AnimatorComponent>().each())
            for (const auto& [name, clip] : an.Fired) fired.emplace_back(e, name, clip);

        for (const auto& [e, name, clip] : fired) {
            if (!scene.Registry().valid(e)) continue;
            if (name.rfind("sound:", 0) == 0) {           // a sound at the entity, no script needed
                if (m.Audio) m.Audio->PlayAt(name.substr(6), glm::vec3(scene.GetWorldMatrix(e)[3]), 1.0f, 1.0f);
                continue;
            }
            auto it = m.Instances.find(e);
            if (it == m.Instances.end() || !it->second.Enabled || !it->second.OnAnimEvent.valid()) continue;
            ScriptInstance& inst = it->second;
            m.Check(inst.OnAnimEvent(inst.Self, name, clip), inst, "on_anim_event");
        }
        m.FlushDestroys(scene);
    }

    void ScriptEngine::Stop(Scene& scene) {
        Impl& m = *m_Impl;
        if (!m.Lua) return;
        if (m.HangBefore >= 0.0f) { CrashHandler::SetHangSeconds(m.HangBefore); m.HangBefore = -1.0f; }
        m.Subs.Clear();
        ScriptDebugger::Get().Detach(m.Lua->lua_state());
        m.ActiveScene = &scene;
        // (test peers stay through a level change, so a test can go on with them in the next level)
        if (!(m.Host && m.Host->ChangingLevel())) {
            for (auto& p : m.TestPeers) p->S->Leave("stopped");
            m.TestPeers.clear();
        }
        m.LaterRestore = nlohmann::json::object();
        m.MouseLockWanted = false;       // Stop always gives the cursor back
        Rumble::Stop();                  // and stills the pad
        m.Percept.Clear();               // noises not heard yet
        if (!(m.Host && m.Host->ChangingLevel())) scene.ResolutionOverride = {};   // scripts' render scale (kept through level changes)
        if (!(m.Host && m.Host->ChangingLevel())) scene.OITOverride = -1;          // scripts' order-independent transparency
        m.ApplyMouseLock();
        m.DragPayload = sol::object();   // before the Lua state goes
        scene.Decals.clear();

        std::vector<entt::entity> handles;
        for (auto& [h, inst] : m.Instances) handles.push_back(h);
        for (auto h : handles)
            m.DestroyInstance(h, scene.Registry().valid(h));

        m.Instances.clear();
        m.Failed.clear();
        m.PendingDestroy.clear();   // the scene is about to be restored anyway
        m.PendingRestart.clear();
        m.UI.clear();
        m.QuitRequested = false;
        m.RestartRequested = false;
        m.Events.clear();           // they hold Lua values
        for (auto& [h, run] : m.Behaviors) if (scene.Registry().valid(h)) m.StopBehavior(h, run);
        m.Behaviors.clear();        // so do these
        m.BehaviorCode.clear();
        m.BehaviorFailed.clear();
        m.BehaviorResolved.clear();
        m.RestoreBehaviors = nlohmann::json::object();
        for (auto it = m.BehaviorOverrides.begin(); it != m.BehaviorOverrides.end();)   // inline trees last one Play
            it = it->first.rfind("inline:", 0) == 0 ? m.BehaviorOverrides.erase(it) : std::next(it);
        m.Sequences.Clear();        // the scene is about to be restored
        m.LipCues.clear();
        m.Recorders.clear();
        m.InlineQuests.clear();     // quest.define lasts one Play
        m.QuestCode.clear();
        m.QuestCodeFailed.clear();
        m.Quests.Clear();        // (the editor takes its recording before Stop)
        m.UICode.clear();           // so do these
        for (auto& [path, original] : m.MaterialOriginals)   // material.set lasts one Play
            if (m.Resources.SetMaterialFile) m.Resources.SetMaterialFile(path, original);
        m.MaterialOriginals.clear();
        m.Migrations.clear();       // their functions belong to this state
        m.UIProxy = sol::protected_function();
        m.Lua.reset();
        m.ActiveScene = nullptr;
    }

    // ---------------------------------------------------------------- behaviour trees (AI/BehaviorTree)

    std::shared_ptr<const BehaviorTree> ScriptEngine::Impl::LoadBehaviorTree(const std::string& path, std::string* error) {
        if (std::find(BehaviorResolving.begin(), BehaviorResolving.end(), path) != BehaviorResolving.end()) {
            if (error) *error = path + " uses itself";
            return nullptr;
        }
        if ((int)BehaviorResolving.size() >= kMaxSubtreeDepth) {
            if (error) *error = "sub-trees nested deeper than " + std::to_string(kMaxSubtreeDepth);
            return nullptr;
        }
        auto raw = LoadRawBehaviorTree(path, error);
        if (!raw) { BehaviorResolved.erase(path); return nullptr; }
        auto& c = BehaviorResolved[path];
        if (c.Tree && c.Raw == raw) {
            bool same = true;
            BehaviorResolving.push_back(path);
            for (const auto& [dep, tree] : c.Deps) {
                std::string ignored;
                if (LoadBehaviorTree(dep, &ignored) != tree) { same = false; break; }
            }
            BehaviorResolving.pop_back();
            if (same) return BehaviorResolved[path].Tree;
        }
        std::vector<std::pair<std::string, std::shared_ptr<const BehaviorTree>>> deps;
        std::vector<std::string> problems;
        BehaviorResolving.push_back(path);
        auto tree = ResolveBehaviorTree(raw, [&](const std::string& file, std::string& err) {
            auto t = LoadBehaviorTree(file, &err);
            deps.emplace_back(file, t);
            return t;
        }, problems);
        BehaviorResolving.pop_back();
        for (const auto& p : problems)
            if (BehaviorFailed.insert(path + "#" + p).second) ReportError("[script] behaviour tree " + path + ": " + p);
        auto& stored = BehaviorResolved[path];         // the recursion may have rehashed the map
        stored.Raw = raw;
        stored.Tree = tree;
        stored.Deps = std::move(deps);
        return tree;
    }

    std::shared_ptr<const BehaviorTree> ScriptEngine::Impl::LoadRawBehaviorTree(const std::string& path, std::string* error) {
        if (auto it = BehaviorOverrides.find(path); it != BehaviorOverrides.end()) return it->second;
        auto& c = BehaviorFiles[path];
        if (c.Tree && c.Checked >= 0.0f && RealTime - c.Checked < 0.5f) return c.Tree;   // a file is looked at twice a second at most
        c.Checked = RealTime;
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path file = fs::u8path(Mounts::File(AssetDir, path));
        const auto stamp = fs::last_write_time(file, ec);
        if (ec) { if (error) *error = "no file Assets/" + path; c.Tree = nullptr; return nullptr; }
        if (c.Tree && c.Stamp == stamp) return c.Tree;
        std::ifstream in(file, std::ios::binary);
        const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
        auto t = std::make_shared<BehaviorTree>();
        std::string err = j.is_discarded() ? "not valid JSON" : "";
        if (err.empty() && !BehaviorTreeFromJson(j, *t, err)) {}
        if (!err.empty()) { if (error) *error = path + ": " + err; c.Tree = nullptr; return nullptr; }
        c.Tree = t;
        c.Stamp = stamp;
        return c.Tree;
    }

    void ScriptEngine::SetBehaviorTreeOverride(const std::string& path, std::shared_ptr<const BehaviorTree> tree) {
        if (tree) m_Impl->BehaviorOverrides[path] = std::move(tree);
        else m_Impl->BehaviorOverrides.erase(path);
        m_Impl->BehaviorFiles.erase(path);
    }

    bool ScriptEngine::BehaviorState(entt::entity e, BehaviorLive& out) const {
        const auto it = m_Impl->Behaviors.find(e);
        if (it == m_Impl->Behaviors.end() || !it->second.Run.Tree()) return false;
        const auto& run = it->second;
        out.Path = run.Path;
        out.Tree = run.Run.Tree();
        out.States = run.Run.States();
        out.Ticks = run.Run.Ticks();
        out.Blackboard = nlohmann::json::object();
        if (run.Blackboard.valid())
            for (auto& [k, v] : run.Blackboard) {
                if (!k.is<std::string>()) continue;
                if (v.is<glm::vec3>()) { const glm::vec3 p = v.as<glm::vec3>(); out.Blackboard[k.as<std::string>()] = { p.x, p.y, p.z }; }
                else if (v.is<ScriptEntity>()) {
                    const ScriptEntity se = v.as<ScriptEntity>();
                    out.Blackboard[k.as<std::string>()] = se.Valid() ? "@" + se.Owner->Registry().get<TagComponent>(se.Handle).Tag : "(gone)";
                }
                else if (v.is<bool>()) out.Blackboard[k.as<std::string>()] = v.as<bool>();
                else if (v.get_type() == sol::type::number) out.Blackboard[k.as<std::string>()] = v.as<double>();
                else if (v.is<std::string>()) out.Blackboard[k.as<std::string>()] = v.as<std::string>();
                else out.Blackboard[k.as<std::string>()] = std::string("(") + sol::type_name(v.lua_state(), v.get_type()) + ")";
            }
        return true;
    }

    // Lua code of a tree sees self, bb, dt, and the entity script's globals (else the shared globals)
    sol::table ScriptEngine::Impl::BehaviorEnv(entt::entity h, BehaviorRun& run) {
        auto inst = Instances.find(h);
        const void* owner = inst == Instances.end() ? nullptr : &inst->second;
        if (!run.Env.valid() || run.EnvOwner != owner) {
            run.Env = Lua->create_table();
            sol::table meta = Lua->create_table();
            meta[sol::meta_function::index] = owner ? sol::object(inst->second.Env) : sol::object(Lua->globals());
            run.Env[sol::metatable_key] = meta;
            run.EnvOwner = owner;
        }
        run.Env["self"] = MakeEntity(h);
        run.Env["bb"] = run.Blackboard;
        return run.Env;
    }

    ScriptEngine::Impl::BehaviorRun* ScriptEngine::Impl::BehaviorOf(entt::entity h) {
        auto& reg = ActiveScene->Registry();
        if (!reg.valid(h) || !reg.all_of<BehaviorTreeComponent>(h)) return nullptr;
        const auto& bc = reg.get<BehaviorTreeComponent>(h);
        if (bc.Path.empty()) return nullptr;
        std::string err;
        auto tree = LoadBehaviorTree(bc.Path, &err);
        if (!tree) {
            if (BehaviorFailed.insert(bc.Path).second) ReportError("[script] behaviour tree " + err);
            return nullptr;
        }
        auto [it, made] = Behaviors.try_emplace(h);
        BehaviorRun& run = it->second;
        if (!made && run.Path == bc.Path && run.Run.Tree() == tree) return &run;
        // New, or a changed tree (edited, or another file): start over, the blackboard keeps its values
        if (!made) StopBehavior(h, run);
        run.Path = bc.Path;
        run.Run.SetTree(tree);
        run.Mem.clear();
        run.Moves.clear();
        if (!run.Blackboard.valid()) run.Blackboard = Lua->create_table();
        for (auto& [key, value] : tree->Blackboard.items()) {
            if (run.Blackboard[key].valid() && run.Blackboard[key].get_type() != sol::type::lua_nil) continue;
            if (value.is_array() && value.size() == 3 && value[0].is_number() && value[1].is_number() && value[2].is_number())
                run.Blackboard[key] = glm::vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
            else run.Blackboard[key] = FromJson(value);
        }
        if (made && (!RestoreBehaviors.empty() || !LaterRestore.empty())) RestoreBehavior(h, run);
        return &run;
    }

    // A restored level (save game, level change, a stream back from memory): the run's blackboard and node states as
    // they were saved (CaptureState: "bt:<uid>" = { path, bb, run }). The node states only if the tree is the same.
    void ScriptEngine::Impl::RestoreBehavior(entt::entity h, BehaviorRun& run) {
        const std::string key = "bt:" + std::to_string(ActiveScene->GetID(h));
        nlohmann::json saved;
        if (auto it = RestoreBehaviors.find(key); it != RestoreBehaviors.end()) { saved = std::move(*it); RestoreBehaviors.erase(it); }
        else if (auto l = LaterRestore.find(key); l != LaterRestore.end()) { saved = std::move(*l); LaterRestore.erase(l); }
        if (!saved.is_object() || saved.value("path", std::string()) != run.Path) return;
        try {
            if (auto bb = saved.find("bb"); bb != saved.end() && bb->is_object()) {
                sol::object v = FromJson(*bb);
                if (v.get_type() == sol::type::table)
                    for (auto& [k, value] : v.as<sol::table>()) run.Blackboard[k] = value;
            }
        }
        catch (const std::exception& ex) { ReportError("[script] behaviour tree " + run.Path + " (saved blackboard): " + ex.what()); }
        if (!run.Run.Load(saved.value("run", nlohmann::json())))
            ENGINE_WARN("Behaviour tree {}: the saved run doesn't fit the tree as it is now, so it starts over (the blackboard is kept)", run.Path);
    }

    void ScriptEngine::Impl::StopBehavior(entt::entity h, BehaviorRun& run) {
        auto& reg = ActiveScene->Registry();
        if (reg.valid(h)) {
            if (!run.Moves.empty() && Physics && reg.all_of<CharacterControllerComponent>(h)) Physics->SetCharacterMove(h, glm::vec3(0.0f));
            if (run.Run.Tree() && reg.all_of<AnimatorComponent>(h))
                for (const auto& n : run.Run.Tree()->Nodes)
                    if (n.Kind == BTKind::MoveTo && !n.AnimParam.empty()) {
                        auto& an = reg.get<AnimatorComponent>(h);
                        if (an.Params.count(n.AnimParam)) an.Params[n.AnimParam] = 0.0f;
                    }
        }
        run.Run.Reset(nullptr);
        run.Moves.clear();
        run.Mem.clear();
    }

    namespace {
        // Runs the leaves of one entity's tree
        struct LuaBehaviorHost final : BTHost {
            ScriptEngine::Impl& M;
            entt::entity H;
            ScriptEngine::Impl::BehaviorRun& Run;
            float Dt = 0.0f;
            LuaBehaviorHost(ScriptEngine::Impl& m, entt::entity h, ScriptEngine::Impl::BehaviorRun& run) : M(m), H(h), Run(run) {}

            Scene& S() { return *M.ActiveScene; }
            std::string Where(const BTNode& n) const { return "behaviour tree " + Run.Path + " (node " + std::to_string(n.Id) + (n.Name.empty() ? "" : " " + n.Name) + ")"; }
            void Fail(const BTNode& n, const std::string& msg) {
                if (M.BehaviorFailed.insert(Run.Path + "#" + std::to_string(n.Id)).second) M.ReportError("[script] " + Where(n) + ": " + msg);
            }

            // code: an expression (returns its value) or statements; nullopt if it failed (reported once)
            std::optional<sol::object> Run_(const BTNode& n, const std::string& code, bool expression) {
                const std::string key = (expression ? "e:" : "s:") + code;
                auto it = M.BehaviorCode.find(key);
                if (it == M.BehaviorCode.end()) {
                    sol::load_result chunk = M.Lua->load(expression ? "return " + code : code, "=" + Run.Path, sol::load_mode::text);
                    if (!chunk.valid()) { sol::error e = chunk; Fail(n, e.what()); M.BehaviorCode[key] = sol::protected_function(); return std::nullopt; }
                    it = M.BehaviorCode.emplace(key, chunk.get<sol::protected_function>()).first;
                }
                if (!it->second.valid()) return std::nullopt;
                sol::table env = M.BehaviorEnv(H, Run);
                env["dt"] = Dt;
                SetChunkEnv(it->second, env);
                sol::protected_function_result r = it->second();
                if (!r.valid()) { sol::error e = r; Fail(n, e.what()); return std::nullopt; }
                return r.get_type() == sol::type::none ? sol::object(sol::lua_nil) : r.get<sol::object>();
            }

            static bool Truthy(const sol::object& o) { return o.valid() && o.get_type() != sol::type::lua_nil && !(o.is<bool>() && !o.as<bool>()); }

            bool Check(const BTNode& n, int) override {
                auto v = Run_(n, n.Code, true);
                return v && Truthy(*v);
            }
            float Random01() override { return std::uniform_real_distribution<float>(0.0f, 1.0f)(M.Rng); }

            // A target as a world position: a blackboard key (vec3 or entity), "@name", or "x, y, z"
            bool Resolve(const std::string& t, glm::vec3& out, int depth = 0) {
                if (t.empty() || depth > 2) return false;
                auto& reg = S().Registry();
                if (t[0] == '@') {
                    for (auto [e, tag] : reg.view<TagComponent>().each())
                        if (tag.Tag == t.substr(1)) { out = glm::vec3(S().GetWorldMatrix(e)[3]); return true; }
                    return false;
                }
                if (t.find(',') != std::string::npos) {
                    float x, y, z;
                    if (std::sscanf(t.c_str(), "%f , %f , %f", &x, &y, &z) == 3) { out = { x, y, z }; return true; }
                    return false;
                }
                sol::object v = Run.Blackboard[t];
                if (v.is<glm::vec3>()) { out = v.as<glm::vec3>(); return true; }
                if (v.is<ScriptEntity>()) {
                    const ScriptEntity se = v.as<ScriptEntity>();
                    if (!se.Valid()) return false;
                    out = glm::vec3(S().GetWorldMatrix(se.Handle)[3]);
                    return true;
                }
                if (v.is<std::string>()) return Resolve(v.as<std::string>(), out, depth + 1);
                return false;
            }

            // Turn the entity about Y towards a world direction by at most maxDeg; returns the angle left (degrees)
            float TurnTowards(const glm::vec3& dir, float maxDeg) {
                if (glm::length(glm::vec2(dir.x, dir.z)) < 1e-4f) return 0.0f;
                auto& t = S().Registry().get<TransformComponent>(H);
                const float want = std::atan2(dir.x, dir.z);
                float diff = std::remainder(want - t.Rotation.y, glm::two_pi<float>());
                const float step = glm::radians(maxDeg);
                if (std::abs(diff) <= step) { t.Rotation.y = want; return 0.0f; }
                t.Rotation.y += diff > 0.0f ? step : -step;
                return glm::degrees(std::abs(diff) - step);
            }

            void SetAnimParam(const std::string& name, float v) {
                if (name.empty() || !S().Registry().all_of<AnimatorComponent>(H)) return;
                auto& an = S().Registry().get<AnimatorComponent>(H);
                if (!an.GraphData || an.GraphData->FindParam(name)) an.Params[name] = v;
            }

            void StopMove(const BTNode& n, int index) {
                if (Run.Moves.erase(index) && M.Physics && S().Registry().all_of<CharacterControllerComponent>(H))
                    M.Physics->SetCharacterMove(H, glm::vec3(0.0f));
                SetAnimParam(n.AnimParam, 0.0f);
            }

            BTStatus MoveTo(const BTNode& n, int index, bool first, float dt) {
                auto& reg = S().Registry();
                glm::vec3 goal;
                if (!Resolve(n.Target, goal)) { if (first) Fail(n, "can't find the target '" + n.Target + "'"); return BTStatus::Failure; }
                const glm::vec3 pos = glm::vec3(S().GetWorldMatrix(H)[3]);
                auto flat = [](glm::vec3 v) { v.y = 0.0f; return v; };
                if (glm::length(flat(goal - pos)) <= std::max(n.Radius, 0.05f)) { StopMove(n, index); return BTStatus::Success; }
                auto& mv = Run.Moves[index];
                const bool character = M.Physics && reg.all_of<CharacterControllerComponent>(H);
                // the nav links of whichever map the paths come from (the grid or the navigation mesh: the same list)
                auto linkDef = [&](int i) -> const NavLinkDef* {
                    if (n.UseNavMesh) return M.NavM && i >= 0 && i < (int)M.NavM->Links().size() ? &M.NavM->Links()[i] : nullptr;
                    return M.Nav && i >= 0 && i < (int)M.Nav->Links().size() ? &M.Nav->Links()[i].Def : nullptr;
                };
                if (mv.Hopping && !first) {                     // on a nav link: follow it to its end, no re-paths meanwhile
                    mv.HopT = std::min(mv.HopT + dt, mv.HopTime);
                    const float s = mv.HopTime > 0.0f ? mv.HopT / mv.HopTime : 1.0f;
                    const glm::vec3 p = glm::mix(mv.HopFrom, mv.HopTo, s) + glm::vec3(0.0f, 4.0f * s * (1.0f - s) * mv.HopHeight, 0.0f);
                    if (character) M.Physics->SetCharacterMove(H, glm::vec3(0.0f));
                    TurnTowards(flat(mv.HopTo - mv.HopFrom), 540.0f * dt);
                    S().SetWorldPosition(H, p);
                    if (mv.HopLink != entt::null) M.DoorUsed(mv.HopLink);
                    if (s >= 1.0f) { mv.Hopping = false; mv.HopLink = entt::null; mv.Next++; mv.LastPos = p; mv.Stuck = 0.0f; mv.Repath = 0.0f; }
                    return BTStatus::Running;
                }
                mv.Hopping = false;
                // cross the nav link whose start was just reached (Next = where it lands); a closed door: wait for it
                auto startHop = [&](int linkIndex) {
                    const NavLinkDef* def = linkDef(linkIndex);
                    if (!def) return;
                    const entt::entity owner = (entt::entity)def->Entity;
                    const auto* door = reg.valid(owner) ? reg.try_get<NavLinkComponent>(owner) : nullptr;
                    if (door && !door->Enabled) {
                        if (mv.WaitLink != owner) { mv.WaitLink = owner; mv.WaitIndex = linkIndex; mv.Waited = 0.0f; }
                        M.DoorWaiting(owner);
                        if (character) M.Physics->SetCharacterMove(H, glm::vec3(0.0f));
                        SetAnimParam(n.AnimParam, 0.0f);
                        return;
                    }
                    mv.WaitLink = entt::null;
                    mv.WaitIndex = -1;
                    const std::string kind = def->Kind;
                    mv.Hopping = true;
                    mv.HopLink = door ? owner : entt::null;
                    if (door) M.DoorUsed(owner);
                    mv.HopT = 0.0f;
                    mv.HopFrom = pos;
                    mv.HopTo = mv.Path.Points[mv.Next] + glm::vec3(0.0f, mv.Offset, 0.0f);
                    const float dist = glm::length(mv.HopTo - mv.HopFrom);
                    mv.HopTime = kind == "teleport" ? 0.0f : std::max(dist / std::max(n.Speed, 0.1f), 0.25f);
                    mv.HopHeight = (kind == "jump" || kind == "drop") ? 0.25f * dist + std::max(mv.HopTo.y - mv.HopFrom.y, 0.0f) : 0.0f;
                    SetAnimParam(n.AnimParam, n.Speed);
                };
                if (mv.WaitLink != entt::null && !first) {          // waiting at a closed door
                    if (!reg.valid(mv.WaitLink) || !reg.all_of<NavLinkComponent>(mv.WaitLink) || !linkDef(mv.WaitIndex)
                        || linkDef(mv.WaitIndex)->Entity != (uint32_t)entt::to_integral(mv.WaitLink)) {
                        mv.WaitLink = entt::null;                   // the link went away: walk on (a new path)
                        mv.Repath = 0.0f;
                    }
                    else {
                        mv.Waited += dt;
                        if (mv.Waited > n.Wait) { mv.WaitLink = entt::null; StopMove(n, index); return BTStatus::Failure; }
                        startHop(mv.WaitIndex);
                        mv.LastPos = pos;
                        mv.Stuck = 0.0f;
                        return BTStatus::Running;
                    }
                }
                mv.WaitLink = entt::null;
                mv.Repath -= dt;
                if (first || mv.Path.Points.size() < 2 || mv.Repath <= 0.0f || glm::length(flat(goal - mv.Goal)) > std::max(n.Radius, 0.5f)) {
                    // a path over the nav grid (a straight line without one), again every second (half a second when
                    // avoiding units) or when the goal moves; closed doors count (it waits at them) unless wait is 0
                    mv.Path = NavPath();
                    if (n.UseNavMesh) {                            // the navigation mesh (no unit avoidance there)
                        NavPathOptions o;
                        o.ClosedLinks = n.Wait > 0.0f;
                        if (M.EnsureNavMesh()) M.NavM->FindPath(pos, goal, o, mv.Path);
                    }
                    else if (M.EnsureNav() && M.Nav) {
                        NavPathOptions o;
                        o.ClosedLinks = n.Wait > 0.0f;
                        std::vector<int> avoid;
                        if (n.AvoidUnits > 0.0f) {
                            M.UnitCells(H, sol::make_object(*M.Lua, sol::lua_nil), 0.4f, avoid);
                            std::sort(avoid.begin(), avoid.end());
                            avoid.erase(std::unique(avoid.begin(), avoid.end()), avoid.end());
                            o.AvoidCells = &avoid;
                            o.AvoidCost = n.AvoidUnits;
                        }
                        M.Nav->FindPath(pos, goal, o, mv.Path);
                    }
                    if (mv.Path.Points.size() < 2) { mv.Path.Points = { pos, goal }; mv.Offset = 0.0f; }
                    else mv.Offset = pos.y - mv.Path.Points.front().y;   // the origin's height above the floor
                    mv.Next = 1;
                    mv.Goal = goal;
                    mv.Repath = n.AvoidUnits > 0.0f ? 0.5f : 1.0f;
                    if (first) { mv.LastPos = pos; mv.Stuck = 0.0f; }
                }
                while (mv.Next + 1 < mv.Path.Points.size() && glm::length(flat(mv.Path.Points[mv.Next] - pos)) < 0.15f) {
                    mv.Next++;
                    for (const NavPathLink& l : mv.Path.Links)          // reached a nav link's start: cross it
                        if ((size_t)l.Point + 1 == mv.Next && linkDef(l.Link)) {
                            startHop(l.Link);
                            return BTStatus::Running;
                        }
                }
                const glm::vec3 wp = mv.Path.Points[mv.Next] + glm::vec3(0.0f, mv.Offset, 0.0f);
                glm::vec3 d = flat(wp - pos);
                const float len = glm::length(d);
                const float speed = std::max(n.Speed, 0.0f);
                if (len > 1e-5f) d /= len;
                TurnTowards(d, 540.0f * dt);
                SetAnimParam(n.AnimParam, speed);
                if (character) {
                    const float v = dt > 0.0f ? std::min(speed, len / dt) : speed;
                    M.Physics->SetCharacterMove(H, d * v);
                }
                else if (dt > 0.0f) {
                    const float step = std::min(speed * dt, len);
                    glm::vec3 next = pos + d * step;
                    next.y = pos.y + (wp.y - pos.y) * (len > 1e-5f ? step / len : 1.0f);
                    S().SetWorldPosition(H, next);
                }
                // no progress for 3 s: give up (blocked by something the grid doesn't know)
                if (glm::length(flat(pos - mv.LastPos)) > 0.2f) { mv.LastPos = pos; mv.Stuck = 0.0f; }
                else if ((mv.Stuck += dt) > 3.0f) { StopMove(n, index); return BTStatus::Failure; }
                return BTStatus::Running;
            }

            BTStatus Leaf(const BTNode& n, int index, bool first, float dt) override {
                Dt = dt;
                auto& reg = S().Registry();
                switch (n.Kind) {
                case BTKind::Action: {
                    if (n.Call.empty()) return Run_(n, n.Code, false) ? BTStatus::Success : BTStatus::Failure;
                    sol::table env = M.BehaviorEnv(H, Run);
                    sol::object fn = env[n.Call];
                    if (fn.get_type() != sol::type::function) { Fail(n, "no function '" + n.Call + "' in the entity's script"); return BTStatus::Failure; }
                    if (first || !Run.Mem[index].valid()) Run.Mem[index] = M.Lua->create_table();
                    sol::protected_function f = fn.as<sol::protected_function>();
                    sol::protected_function_result r = f(M.MakeEntity(H), Run.Blackboard, Run.Mem[index], dt);
                    if (!r.valid()) { sol::error e = r; Fail(n, e.what()); return BTStatus::Failure; }
                    if (r.get_type() == sol::type::none) return BTStatus::Success;
                    sol::object o = r.get<sol::object>();
                    if (o.is<std::string>()) {
                        const std::string s = o.as<std::string>();
                        if (s == "running") return BTStatus::Running;
                        if (s == "failure") return BTStatus::Failure;
                        if (s == "success") return BTStatus::Success;
                        Fail(n, n.Call + " returned \"" + s + "\" (running, success or failure)");
                        return BTStatus::Failure;
                    }
                    if (o.is<bool>()) return o.as<bool>() ? BTStatus::Success : BTStatus::Failure;
                    return BTStatus::Success;
                }
                case BTKind::Set: {
                    auto v = Run_(n, n.Code.empty() ? "nil" : n.Code, true);
                    if (!v) return BTStatus::Failure;
                    Run.Blackboard[n.Key] = *v;
                    return BTStatus::Success;
                }
                case BTKind::SetParam: {
                    if (!reg.all_of<AnimatorComponent>(H)) { Fail(n, "the entity has no Animator"); return BTStatus::Failure; }
                    auto v = Run_(n, n.Code.empty() ? "0" : n.Code, true);
                    if (!v) return BTStatus::Failure;
                    float f = 0.0f;
                    if (v->is<bool>()) f = v->as<bool>() ? 1.0f : 0.0f;
                    else if (v->get_type() == sol::type::number) f = v->as<float>();
                    else { Fail(n, "the value is not a number or a boolean"); return BTStatus::Failure; }
                    auto& an = reg.get<AnimatorComponent>(H);
                    if (an.GraphData && !an.GraphData->FindParam(n.Key)) { Fail(n, "the animation graph has no parameter \"" + n.Key + "\""); return BTStatus::Failure; }
                    an.Params[n.Key] = f;
                    return BTStatus::Success;
                }
                case BTKind::PlayState: {
                    if (!reg.all_of<AnimatorComponent>(H)) { Fail(n, "the entity has no Animator"); return BTStatus::Failure; }
                    return AnimGraphPlayState(reg.get<AnimatorComponent>(H), (size_t)n.Layer, n.Key, n.Blend) ? BTStatus::Success : BTStatus::Failure;
                }
                case BTKind::Log: {
                    sol::protected_function log = (*M.Lua)["log"];
                    if (log.valid()) log(n.Code);
                    return BTStatus::Success;
                }
                case BTKind::LookAt: {
                    glm::vec3 at;
                    if (!Resolve(n.Target, at)) { if (first) Fail(n, "can't find the target '" + n.Target + "'"); return BTStatus::Failure; }
                    const float left = TurnTowards(at - glm::vec3(S().GetWorldMatrix(H)[3]), std::max(n.Speed, 0.0f) * dt);
                    return left <= 3.0f ? BTStatus::Success : BTStatus::Running;
                }
                case BTKind::MoveTo: return MoveTo(n, index, first, dt);
                default: return BTStatus::Failure;
                }
            }

            void Abort(const BTNode& n, int index) override {
                if (n.Kind == BTKind::MoveTo) StopMove(n, index);
                Run.Mem.erase(index);
            }
            void Finished(const BTNode& n, int index) override {
                if (n.Kind == BTKind::MoveTo) StopMove(n, index);
                Run.Mem.erase(index);
            }
        };
    }

    void ScriptEngine::Impl::UpdateBehaviors(Scene& scene, float dt) {
        auto& reg = scene.Registry();
        for (auto it = Behaviors.begin(); it != Behaviors.end();) {
            if (!reg.valid(it->first) || !reg.all_of<BehaviorTreeComponent>(it->first)) {
                if (reg.valid(it->first)) StopBehavior(it->first, it->second);
                it = Behaviors.erase(it);
            }
            else ++it;
        }
        std::vector<entt::entity> handles;
        for (auto [h, bc] : reg.view<BehaviorTreeComponent>().each()) handles.push_back(h);
        for (auto h : handles) {
            if (!reg.valid(h) || !reg.all_of<BehaviorTreeComponent>(h)) continue;   // an earlier tree's Lua removed it
            if (!reg.get<BehaviorTreeComponent>(h).Enabled) {
                if (auto it = Behaviors.find(h); it != Behaviors.end() && !it->second.Run.Active().empty()) StopBehavior(h, it->second);
                continue;
            }
            // an entity script added this frame starts next frame: its functions aren't there yet
            if (const auto* sc = reg.try_get<ScriptComponent>(h); sc && !sc->Path.empty() && !Instances.count(h) && !Failed.count(h)) continue;
            BehaviorRun* run = BehaviorOf(h);
            if (!run) continue;
            LuaBehaviorHost host(*this, h, *run);
            host.Dt = dt;
            run->Run.Tick(host, dt);
        }
    }

    void ScriptEngine::Impl::BindBehaviors() {
        sol::state& lua = *Lua;
        // A tree given to add_behavior / e.behavior.tree: a path, or a table in the file's format (kept for this Play)
        auto treePath = [this](const sol::object& v) -> std::string {
            if (v.is<std::string>()) return v.as<std::string>();
            if (v.get_type() != sol::type::table) throw std::runtime_error("tree must be a path or a table");
            auto t = std::make_shared<BehaviorTree>();
            std::string err;
            if (!BehaviorTreeFromJson(ToJson(v), *t, err)) throw std::runtime_error("behaviour tree: " + err);
            const std::string path = "inline:" + std::to_string(++InlineTrees);
            BehaviorOverrides[path] = t;
            return path;
        };
        auto run = [this](const BehaviorRef& b) -> BehaviorRun& {
            b.E.Get<BehaviorTreeComponent>();
            BehaviorRun* r = BehaviorOf(b.E.Handle);
            if (!r) throw std::runtime_error("the behaviour tree can't run (see the Console)");
            return *r;
        };
        lua.new_usertype<BehaviorRef>("BehaviorTree", sol::no_constructor,
            "tree", sol::property(
                [](const BehaviorRef& b) { return b.E.Get<BehaviorTreeComponent>().Path; },
                [treePath](const BehaviorRef& b, sol::object v) { b.E.Get<BehaviorTreeComponent>().Path = treePath(v); }),
            "enabled", sol::property(
                [](const BehaviorRef& b) { return b.E.Get<BehaviorTreeComponent>().Enabled; },
                [](const BehaviorRef& b, bool v) { b.E.Get<BehaviorTreeComponent>().Enabled = v; }),
            "bb", sol::readonly_property([run](const BehaviorRef& b) { return run(b).Blackboard; }),
            "get", [run](const BehaviorRef& b, const std::string& key) -> sol::object { return run(b).Blackboard[key]; },
            "set", [run](const BehaviorRef& b, const std::string& key, sol::object v) { run(b).Blackboard[key] = v; },
            "status", sol::readonly_property([this](const BehaviorRef& b) {
                auto it = Behaviors.find(b.E.Handle);
                return std::string(it == Behaviors.end() ? "idle" : BTStatusName(it->second.Run.LastResult()));
            }),
            "ticks", sol::readonly_property([this](const BehaviorRef& b) { auto it = Behaviors.find(b.E.Handle); return it == Behaviors.end() ? 0u : it->second.Run.Ticks(); }),
            "runs", sol::readonly_property([this](const BehaviorRef& b) { auto it = Behaviors.find(b.E.Handle); return it == Behaviors.end() ? 0u : it->second.Run.Runs(); }),
            // the open nodes, root first: their names (or kind names when unnamed)
            "active", [this](const BehaviorRef& b) {
                sol::table out = Lua->create_table();
                auto it = Behaviors.find(b.E.Handle);
                if (it == Behaviors.end() || !it->second.Run.Tree()) return out;
                int i = 1;
                for (int id : it->second.Run.Active()) {
                    const BTNode* n = it->second.Run.Tree()->Find(id);
                    out[i++] = n->Name.empty() ? std::string(BehaviorTree::KindName(n->Kind)) : n->Name;
                }
                return out;
            },
            "running", [this](const BehaviorRef& b, const std::string& name) {
                auto it = Behaviors.find(b.E.Handle);
                if (it == Behaviors.end() || !it->second.Run.Tree()) return false;
                for (int id : it->second.Run.Active()) if (it->second.Run.Tree()->Find(id)->Name == name) return true;
                return false;
            },
            // the last result of the first node of that name: "idle" / "running" / "success" / "failure"
            "node_status", [this](const BehaviorRef& b, const std::string& name) {
                auto it = Behaviors.find(b.E.Handle);
                if (it == Behaviors.end() || !it->second.Run.Tree()) return std::string("idle");
                const auto& nodes = it->second.Run.Tree()->Nodes;
                for (size_t i = 0; i < nodes.size(); i++)
                    if (nodes[i].Name == name) return std::string(BTStatusName(it->second.Run.States()[i].Status));
                throw std::runtime_error("the tree has no node named '" + name + "'");
            },
            "restart", [this](const BehaviorRef& b) {
                if (auto it = Behaviors.find(b.E.Handle); it != Behaviors.end()) StopBehavior(b.E.Handle, it->second);
            });

        sol::usertype<ScriptEntity> ent = lua["Entity"];
        ent["behavior"] = sol::readonly_property([](const ScriptEntity& e) -> sol::optional<BehaviorRef> {
            if (e.Has<BehaviorTreeComponent>()) return BehaviorRef{ e };
            return sol::nullopt;
        });
        // e:add_behavior{ tree = path | table, enabled, blackboard = { key = value } }
        ent["add_behavior"] = [this, treePath](const ScriptEntity& e, sol::table opts) {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            for (auto& [k, v] : opts) {
                const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                if (key != "tree" && key != "enabled" && key != "blackboard") throw std::runtime_error("add_behavior: unknown key '" + key + "'");
            }
            BehaviorTreeComponent bc;
            bc.Path = treePath(opts["tree"]);
            bc.Enabled = opts.get<sol::optional<bool>>("enabled").value_or(true);
            if (auto it = Behaviors.find(e.Handle); it != Behaviors.end()) { StopBehavior(e.Handle, it->second); Behaviors.erase(it); }
            e.Owner->Registry().emplace_or_replace<BehaviorTreeComponent>(e.Handle, bc);
            BehaviorRun* r = BehaviorOf(e.Handle);
            if (!r) throw std::runtime_error("add_behavior: the tree can't be read (see the Console)");
            if (auto bb = opts.get<sol::optional<sol::table>>("blackboard"))
                for (auto& [k, v] : *bb) r->Blackboard[k] = v;
            return BehaviorRef{ e };
        };

        sol::table behavior = lua.create_named_table("behavior");
        // behavior.issues(path | table): the problems the editor lists (empty = none)
        behavior.set_function("issues", [this](sol::object v) {
            sol::table out = Lua->create_table();
            std::shared_ptr<const BehaviorTree> t;
            if (v.is<std::string>()) {
                std::string err;
                t = LoadBehaviorTree(v.as<std::string>(), &err);
                if (!t) { out[1] = err; return out; }
            }
            else {
                auto bt = std::make_shared<BehaviorTree>();
                std::string err;
                if (!BehaviorTreeFromJson(ToJson(v), *bt, err)) { out[1] = err; return out; }
                t = bt;
            }
            int i = 1;
            for (const auto& s : t->Issues()) out[i++] = s;
            return out;
        });
        behavior.set_function("kinds", [this]() {
            sol::table out = Lua->create_table();
            for (int i = 0; i < (int)BTKind::Count; i++) out[i + 1] = std::string(BehaviorTree::KindName((BTKind)i));
            return out;
        });
    }

    void ScriptEngine::Reload(Scene& scene) {
        if (!m_Impl->Lua) return;
        const float time = m_Impl->Time;
        Stop(scene);
        Start(scene);
        m_Impl->Time = time;
        ENGINE_INFO("Scripts reloaded");
    }

} // namespace Engine

namespace Engine {
    const AccessibilitySettings& ScriptEngine::Accessibility() const { return m_Impl->Access; }
    uint32_t ScriptEngine::AccessibilityRevision() const { return m_Impl->AccessRevision; }
    Subtitles& ScriptEngine::GetSubtitles() { return m_Impl->Subs; }
    std::vector<SubtitleLine> ScriptEngine::SubtitleLines() const { return m_Impl->Subs.Visible(m_Impl->Access); }
    void ScriptEngine::SetAccessibility(const AccessibilitySettings& s, bool notify) {
        Impl& m = *m_Impl;
        if (s == m.Access) return;
        m.Access = s;
        m.AccessRevision++;
        m.UIC.SetReduceMotion(s.ReduceMotion);
        if (notify && m.Lua) EmitEvent("accessibility_changed", AccessibilityToJson(s, true));
    }
}

// ---- lip sync
namespace Engine {

    std::shared_ptr<const std::vector<LipSyncCue>> ScriptEngine::Impl::LipCuesFor(const std::string& clip, bool analyze, bool fileFirst) {
        if (clip.empty()) return nullptr;
        if (fileFirst) {
            const std::string key = "f:" + clip;
            auto it = LipCues.find(key);
            if (it == LipCues.end()) {
                std::shared_ptr<std::vector<LipSyncCue>> cues;
                std::ifstream in(std::filesystem::u8path(Mounts::File(AssetDir, LipSync::CuePath(clip))), std::ios::binary);
                if (in) {
                    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    cues = std::make_shared<std::vector<LipSyncCue>>();
                    std::string error;
                    if (!LipSync::ParseCues(text, *cues, &error)) {
                        ENGINE_WARN("Lip sync: {}: {}", LipSync::CuePath(clip), error);
                        cues.reset();
                    }
                }
                it = LipCues.emplace(key, cues).first;
            }
            if (it->second || !analyze) return it->second;
        }
        if (!analyze) return nullptr;
        const std::string key = "a:" + clip;
        auto it = LipCues.find(key);
        if (it == LipCues.end()) {
            std::shared_ptr<std::vector<LipSyncCue>> cues;
            std::vector<float> mono;
            constexpr uint32_t kRate = 16000;
            if (Audio && Audio->DecodeMono(clip, kRate, mono)) cues = std::make_shared<std::vector<LipSyncCue>>(LipSync::Analyze(mono, kRate));
            else ENGINE_WARN("Lip sync: can't read '{}' to analyse it", clip);
            it = LipCues.emplace(key, cues).first;
        }
        return it->second;
    }

    void ScriptEngine::Impl::UpdateLipSync(Scene& scene, float dt) {
        auto& reg = scene.Registry();
        static thread_local std::vector<float> target;
        for (auto [e, ls, mr] : reg.view<LipSyncComponent, MeshRendererComponent>().each()) {
            const Model* model = dynamic_cast<const Model*>(mr.Geometry.get());
            const uint32_t n = model ? model->MorphCount() : 0;
            if (n == 0) { ls.Weights.clear(); ls.Viseme = 'X'; continue; }
            char vis = 'X';
            if (ls.Own) {                                    // a line started by script: its own clock
                ls.Time += dt;
                const float end = ls.Cues && !ls.Cues->empty() ? ls.Cues->back().End : 0.0f;
                if (ls.Time < end) vis = LipSync::VisemeAt(*ls.Cues, ls.Time);
                else ls.Own = false;
            }
            else {                                           // the Audio Source of this entity or of the one named
                entt::entity src = e;
                if (!ls.Source.empty()) {
                    src = entt::null;
                    for (auto [o, tag] : reg.view<TagComponent>().each()) if (tag.Tag == ls.Source) { src = o; break; }
                }
                float t = 0.0f;
                if (src != entt::null && Audio && reg.all_of<AudioSourceComponent>(src) && Audio->SourceTime(src, t)) {
                    const std::string& clip = reg.get<AudioSourceComponent>(src).Clip;
                    if (ls.Sound != clip || !ls.Cues) { ls.Sound = clip; ls.Cues = LipCuesFor(clip, ls.Auto); }
                    ls.Time = t;
                    if (ls.Cues) vis = LipSync::VisemeAt(*ls.Cues, t);
                }
            }
            ls.Viseme = vis;
            target.assign(n, 0.0f);
            for (const auto& [names, w] : LipShapesOf(ls, vis))
                if (const int i = LipShapeTarget(*model, names); i >= 0) target[i] += w;
            if (ls.Weights.size() != n) ls.Weights.assign(n, 0.0f);
            const float k = ls.Smoothing > 0.0f ? 1.0f - std::exp(-dt / ls.Smoothing) : 1.0f;
            for (uint32_t i = 0; i < n; i++) ls.Weights[i] += (target[i] - ls.Weights[i]) * k;
        }
    }
}
