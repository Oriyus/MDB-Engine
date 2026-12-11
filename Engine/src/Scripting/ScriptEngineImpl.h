#pragma once
// ScriptEngine's private parts, shared by ScriptEngine.cpp and the ScriptEngine*.cpp / ScriptBind*.cpp files
// that hold its bindings and systems (split so no single compile needs several GB). Not for use elsewhere.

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
#include "Animation/MotionMatching.h"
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
#include "Network/Lobby.h"
#include "Network/WebRtc.h"
#include "Renderer/LightProbeVolumes.h"
#include "Scene/Water.h"
#include "Scene/Spline.h"
#include "Renderer/Mesh.h"
#include "Runtime/TextShaping.h"
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Scripting/VisualScript.h"

namespace Engine {

    // (helpers shared by the ScriptEngine*.cpp files; inline so each can include this header)
        // A bus name from a script; an unknown one is a script error naming the choices
        inline AudioBus LuaAudioBus(const std::string& name) {
            AudioBus b;
            if (!AudioBusFromName(name, b)) throw std::runtime_error("unknown audio bus '" + name + "' (sfx, music, voice, ui, ambience; master for volumes)");
            return b;
        }

        // A lip sync visemes table { A = { closed = 1 }, D = { open = 0.9 } } (unknown visemes / bad values = errors)
        inline std::vector<LipSyncViseme> LuaVisemes(const sol::table& t) {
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
        inline int LipShapeTarget(const Model& model, const std::string& names) {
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
        inline const std::vector<std::pair<std::string, float>>& LipShapesOf(const LipSyncComponent& ls, char viseme) {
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
        struct LobbyTestClient {            // lobby.test_client: another lobby connection driven by a script
            std::unique_ptr<LobbyClient> C;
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

        inline const char* AlphaModeToString(AlphaMode m) {
            return m == AlphaMode::Cutout ? "cutout" : m == AlphaMode::Blend ? "blend" : "opaque";
        }
        inline AlphaMode AlphaModeFromString(const std::string& s) {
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
        struct FractureRef { ScriptEntity E; };
        struct MotionRef { ScriptEntity E; };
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
        inline const char* kSixAxisNames[6] = { "move_x", "move_y", "move_z", "turn_x", "turn_y", "turn_z" };
        inline void SetSixAxis(JointComponent& jc, int i, const sol::object& v) {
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
        inline void SetSixAxes(JointComponent& jc, const sol::table& t) {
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
        inline VehicleWheel WheelFromLua(const sol::table& t) {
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

        inline BodyType ParseBodyType(const std::string& s) {
            if (s == "static") return BodyType::Static;
            if (s == "kinematic") return BodyType::Kinematic;
            if (s == "dynamic") return BodyType::Dynamic;
            throw std::runtime_error("unknown body type '" + s + "' (static, dynamic, kinematic)");
        }
        inline const char* BodyTypeName(BodyType t) {
            return t == BodyType::Static ? "static" : t == BodyType::Kinematic ? "kinematic" : "dynamic";
        }


    inline void SetChunkEnv(const sol::protected_function& f, const sol::table& env) {   // a loaded chunk's _ENV (first upvalue)
        lua_State* L = f.lua_state();
        f.push();
        env.push();
        if (!lua_setupvalue(L, -2, 1)) lua_pop(L, 1);
        lua_pop(L, 1);
    }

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
    inline std::string ExploredToText(const std::vector<uint8_t>& cells) {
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
    inline std::vector<uint8_t> ExploredFromText(const std::string& s) {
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
        // Visual scripts compiled this Play (path -> graph + Lua), so run-time errors can name the node
        struct VisualScriptRun { VSGraph Graph; VSCompiled Compiled; };
        std::unordered_map<std::string, VisualScriptRun> VisualScripts;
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
        // BindApi in parts (each its own file, so no one compile needs too much memory): Entity, scene, ui,
        // audio, component views (two files), input
        void BindEntityApi();
        void BindSceneApi();
        void BindUIApi();
        void BindAudioApi();
        void BindVisualScriptApi();
        void BindViewsApi();
        void BindPhysicsViewsApi();
        void BindViews2Api();
        void BindInputApi();
        void BindNavigation();
        void BindSaves();
        void BindNet();
        std::vector<std::shared_ptr<NetTestPeer>> TestPeers;   // net.test_peer
        std::vector<std::shared_ptr<LobbyTestClient>> TestLobbies;   // lobby.test_client
        void BindLobbyApi();
        // Destruction (ScriptFracture.cpp): breaking FractureComponents, their pieces fading away
        struct FracturePieceLife { entt::entity E = entt::null; float Age = 0.0f, Life = 0.0f, Fade = 1.0f; };
        std::vector<FracturePieceLife> FracturePieces;
        uint64_t FractureBroken = 0, FracturePiecesMade = 0;
        float FractureLastMs = 0.0f;
        std::vector<entt::entity> Shatter(Scene& scene, entt::entity e, const glm::vec3& point, const glm::vec3& impulse);
        void HandleImpacts(Scene& scene);
        void UpdateFracture(Scene& scene, float dt);
        void BindFractureApi();
        // Motion matching (ScriptMotion.cpp): databases by model + settings, the per-frame search
        std::map<std::string, std::shared_ptr<const MotionDatabase>> MotionDbs;
        std::shared_ptr<const MotionDatabase> MotionDbFor(entt::entity e, const MotionMatchingComponent& mm, const MeshRendererComponent& mr, std::string* error = nullptr);
        bool MotionSearch(Scene& scene, entt::entity e, MotionMatchingComponent& mm, AnimatorComponent& an, const MotionDatabase& db, bool force);
        void UpdateMotionMatching(Scene& scene, float dt);
        void BindMotionApi();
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

} // namespace Engine
