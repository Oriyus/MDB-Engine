#pragma once
#include "Scripting/ScriptEngine.h"      // ScriptHost
#include "Network/NetSession.h"        // NetEvent (held back while a client follows the host to a level)
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class Scene;
    class Camera;
    class PhysicsWorld;
    class AudioEngine;
    class PrefabLibrary;
    class NavGrid;
    class NavMesh;
    class FogOfWar;
    class LevelStreamer;
    struct LoadingScreen;
    struct ResourceRegistry;
    struct SceneSettings;
    class NetSession;
    class LobbyClient;
    class LobbyServer;
    struct LobbyPublish;

    // Everything that makes a scene run as a game: physics, Lua scripts, audio and prefabs, stepped
    // in the right order. The editor runs one while in Play mode; the standalone game runs one all
    // the time. Snapshots (restoring the scene on Stop) are the caller's business.
    //
    // Per frame, Update does: Spin/Orbit -> scripts on_update -> physics step -> collision and
    // trigger callbacks -> entity sounds follow their transforms.
    //
    // It is also the campaign: the level being played, the levels visited before (each kept as its
    // differences from its scene file, see Runtime/LevelState.h), the scripts' `game` table, play time
    // and save slots. Loads, level changes and restarts are asked for during a frame (scripts, the
    // pause menu) and carried out by ApplyPending at the start of the next one.
    //
    // A save slot is one JSON file in the save directory:
    //   { "version": 1, "name", "time", "playTime", "level", "entry", "game": {...},
    //     "current": { "diff", "shared", "scripts" },            the level being played
    //     "visited": { "<scene file>": { "diff", "shared", "scripts" }... } }   levels left earlier
    class GameSession : public ScriptHost {
    public:
        // assetDir: the project's Assets; engineDir: the engine's files (Scripts/Lib). Both end in '/'.
        GameSession(Scene& scene, const std::string& assetDir, const std::string& engineDir, const ResourceRegistry& resources);
        ~GameSession() override;
        GameSession(const GameSession&) = delete;
        GameSession& operator=(const GameSession&) = delete;

        void Start();                          // bodies first, then scripts (so on_create can use self.body)
        void Stop();                           // scripts (on_destroy), sounds and bodies; the scene stays as it is
        bool IsRunning() const;

        // Advance one frame. singleStep runs exactly one fixed physics step and shows its result
        // (for the editor's Step button).
        void Update(float dt, bool singleStep = false);
        void SetPaused(bool paused);           // silence the audio while the game is paused

        // ---- campaign
        // A fresh game on the live scene, which plays the level `levelFile` (a file in Assets/Scenes, or
        // "" for an unsaved scene). Call before Start when play begins: forgets visited levels and `game`.
        void NewGame(const std::string& levelFile);
        void SetSaveDirectory(const std::string& dir);   // created on the first save
        // Save-game thumbnails: the app hands over the last frame (RGBA8, rows bottom-up, small: ReadTextureScaled in
        // Renderer/Thumbnail.h); written as <slot>.bmp beside the save. No source (or false) = no thumbnail.
        // maxWidth: the picture made at most that wide (saves 320; scene.screen_detail the full size)
        using ThumbnailSource = std::function<bool(std::vector<uint8_t>& rgba, int& width, int& height, int maxWidth)>;
        void SetThumbnailSource(ThumbnailSource source);
        const std::string& SaveDirectory() const;
        // Carry out a load, level change or restart asked for since the last call. Call at the start of
        // a frame, before Update. True if the scene was replaced: `settings` (pass the current ones in;
        // what the scene file leaves out keeps them) then holds the new level's, for the renderer.
        // Gravity is applied already.
        bool ApplyPending(SceneSettings& settings);
        void RequestRestart();                 // the current level again, as it was entered (scene.restart too)
        bool SceneReplaced() const;            // ApplyPending loaded a scene since NewGame (the editor's settings changed)

        // ScriptHost (saves.* and level.* in Lua)
        bool SaveGame(const std::string& slot, const std::string& name, const nlohmann::json& meta, std::string& error) override;
        bool RequestLoad(const std::string& slot) override;
        bool DeleteSave(const std::string& slot) override;
        nlohmann::json ListSaves() const override;
        nlohmann::json SyncCloudSaves() override;      // two-way sync of the save folder with the cloud (Runtime/Online); null without one
        nlohmann::json ReadSave(const std::string& slot) const override;   // brought up to this engine's save format
        void RequestLevel(const std::string& scene, const std::string& entry, const std::vector<uint64_t>& carry) override;
        std::string CurrentLevel() const override;
        std::string LevelEntry() const override;
        bool Arrived() const override;
        float PlayTime() const override;
        bool PreloadLevel(const std::string& scene) override;
        float LevelLoading() const override;
        float LoadingScreenAlpha() const override { return m_LoadAlpha; }
        // Replays (Runtime/Replay.h; replay.* in Lua, the editor's Replays window): "record" restarts the current level
        // and records from its first frame; "stop_record" { save, meta } ends it (kept for "save" { save, meta });
        // "play" { name, speed, tag, from } restarts at the replay's starting state and feeds its frames instead of the
        // player's input (several a frame when faster; it stops before a frame that needs a level change or restart
        // carried out first); at the end, or "stop", the game goes on live from there ("replay_ended" { name, frames,
        // desync, stopped }); "seek" { time } plays it again from the start up to that time (fast); "speed" { speed };
        // "state" = { mode: off / recording / playing / starting, frame, frames, time, length, speed, desync (-1),
        // name, tag, level, created, meta, recorded (a finished recording not saved yet: frames) }; "list" =
        // { replays: [{ name, level, length, frames, created, meta }] newest first }; "delete" { name }.
        // Replays are files <save dir>/Replays/<name>.mdbreplay. A desync (the hashed transforms differing from the
        // recording's) sends "replay_desync" { frame } once and the replay plays on.
        nlohmann::json ReplayCall(const std::string& op, const nlohmann::json& args) override;
        // Networking (Network/NetSession.h; net.* in Lua). The session outlives level changes and restarts; Stop
        // (leaving Play, closing the game) leaves it. Each frame, before the scripts: receive, carry out spawns /
        // despawns / owner changes from the others, move what others own to where they say (NetworkComponent);
        // after physics: send what this peer owns. A player joining gets every net.spawn entity and owner change from
        // the host; a player leaving takes the entities it spawned with it (its scene ones go back to the host).
        NetSession* Network() override { return m_Net.get(); }
        entt::entity NetSpawn(const std::string& prefab, const glm::vec3& pos, const glm::quat& rot, uint32_t owner) override;
        bool NetDespawn(entt::entity e) override;
        bool NetSetOwner(entt::entity e, uint32_t owner) override;
        float NetSendRate() const override { return m_NetRate; }
        void SetNetSendRate(float hz) override;
        void SetNetFollowCarry(const std::vector<uint64_t>& ids) override { m_NetFollowCarry = ids; }
        bool ChangingLevel() const override { return m_LevelChanging; }
        // Host authority with prediction and lag compensation (GameSessionNet.cpp; see ScriptHost)
        nlohmann::json NetPrediction(entt::entity e) const override;
        bool NetReplaying() const override { return m_NetReplaying; }
        bool NetPoseAt(entt::entity e, double time, glm::vec3& pos, glm::quat& rot) const override;
        bool NetRewindRaycast(const glm::vec3& origin, const glm::vec3& dir, float maxDistance, double time, entt::entity ignore, NetRayHit& hit) override;
        float NetHistory() const override { return m_NetHistorySeconds; }
        void SetNetHistory(float seconds) override;
        LobbyClient* Lobby() override;
        LobbyServer* LobbyServerHere() override;
        int LobbyJoin(const std::string& id, const std::string& name, float timeout, int relay = 1) override;
        int LobbyMatch(const nlohmann::json& query, const LobbyPublish& pub, uint16_t port, const std::string& name) override;
        bool ScreenPixels(std::vector<uint8_t>& rgba, int& width, int& height) override {
            return m_Thumbnail && m_Thumbnail(rgba, width, height, 320) && width > 0 && height > 0;
        }
        bool ScreenPixelsFull(std::vector<uint8_t>& rgba, int& width, int& height) override {
            return m_Thumbnail && m_Thumbnail(rgba, width, height, 1 << 20) && width > 0 && height > 0;
        }

        // Point `camera` at the scene's primary CameraComponent (or the first one), with the given
        // aspect ratio. False if the scene has no camera entity.
        bool UpdateGameCamera(Camera& camera, float aspect) const;
        void SetListener(const Camera& camera); // the ears follow the camera that is drawn

        PhysicsWorld& Physics();
        AudioEngine& Audio();
        ScriptEngine& Scripts();
        PrefabLibrary& Prefabs();
        NavGrid& Navigation();             // baked on first use by a script (nav.*), cleared on Start and Stop
        NavMesh& NavigationMesh();         // the navigation mesh (Navigation/NavMesh): navmesh.* in Lua, baked on first use, cleared on Start and Stop
        LevelStreamer& Streams();          // level streaming (Runtime/LevelStreaming): stream.* in Lua

        // ---- the loading screen (project.json "loadingScreen"; drawn by the app with Runtime/GameUI DrawLoadingScreen)
        void SetLoadingScreen(const LoadingScreen& screen);
        const LoadingScreen& GetLoadingScreen() const;
        // Call once a frame after ApplyPending: how much of the screen shows (0 = none) and the progress for its bar.
        // It comes up when a level change has waited Delay seconds for its files, and at once after a save loads (the
        // load itself stalls the frame it happens in), stays MinTime and fades over Fade.
        float UpdateLoadingScreen(float dt, float& progress);

        // ---- watching a replay (also through ReplayCall: "pause", "rewind", "free_camera", "camera", "fly"); for the
        // apps' controls (the Game's replay bar, the editor's Replays window)
        struct ReplayView {
            bool Active = false;           // a replay is being watched (playing, paused or rewinding)
            bool Paused = false, Rewinding = false, FreeCamera = false, Seeking = false;
            double Time = 0.0, Length = 0.0;
            double HistoryFrom = 0.0;      // how far back rewinding can show (s)
            float Speed = 1.0f;
            std::string Name;
        };
        ReplayView GetReplayView() const;
        struct ReplayRun;                  // (declared here for the helpers in GameSession.cpp)

    private:
        struct Campaign;
        ThumbnailSource m_Thumbnail;
        nlohmann::json CaptureLevel(const std::vector<uint64_t>& exclude, nlohmann::json* game);
        bool EnterLevel(const nlohmann::json& enter, SceneSettings& settings);
        void UpdateNavigation(float dt);   // re-bakes the grid and the navigation mesh where level geometry changed (AutoRebake)
        void StepFrame(float dt, bool singleStep);   // one frame of the game (Update without replays)
        void UpdateFreeCamera(float dt);
        std::unique_ptr<ReplayRun> m_Replay;
        void FinishRecording();
        void EndPlayback(bool stopped);
        void NetReceive(float dt);         // GameSessionNet.cpp
        void NetFromEnvironment();         // MDB_NET_HOST / MDB_NET_JOIN, once
        bool m_NetEnvDone = false;
        void NetSendStates(float dt);
        void NetSystem(const std::string& name, const nlohmann::json& data, uint32_t from);
        void NetPeerLeft(uint32_t id);
        void NetWelcome(uint32_t id);
        entt::entity NetMake(const std::string& prefab, uint64_t uid, const glm::vec3& pos, const glm::quat& rot, uint32_t owner);
        std::unique_ptr<NetSession> m_Net;
        // Matchmaking: the lobby connection / server (like m_Net, kept across levels; Stop closes them), and what a
        // lobby.join / quick_match waits for (the request; then the join's name and timeout, or the game to host)
        std::unique_ptr<LobbyClient> m_Lobby;
        std::unique_ptr<LobbyServer> m_LobbyServer;
        int m_LobbyJoinReq = 0, m_LobbyMatchReq = 0;
        std::string m_LobbyName;
        float m_LobbyTimeout = 5.0f;
        int m_LobbyRelay = 1;
        nlohmann::json m_LobbyQuery;
        std::unique_ptr<LobbyPublish> m_LobbyMatchPub;
        uint16_t m_LobbyMatchPort = 0;
        void LobbyUpdate();                // (from NetReceive) the lobby's answers, carried on
        // Host authority with prediction (NetworkComponent::HostMoves), per entity uid. The owner keeps its inputs
        // until the host has used them (Pending), the pose its own simulation reached (Sim) and the eased difference
        // shown on top of it (Err); the host keeps the owner's inputs waiting (Queue) and the last one used.
        struct NetInputFrame { uint32_t Seq = 0; float Dt = 0.0f; nlohmann::json Data; };
        struct NetPredicted {
            uint32_t Epoch = 0;                   // the owner's run of inputs (a new one starts the host's count again)
            uint32_t Seq = 0;                     // owner: the last input made; host: the last input used
            std::deque<NetInputFrame> Pending;    // owner: inputs the host hasn't answered yet
            std::deque<NetInputFrame> Queue;      // host: the owner's inputs not used yet
            uint32_t Queued = 0;                  // host: the newest input queued
            bool HasSim = false;
            glm::vec3 SimPos{ 0.0f }; glm::quat SimRot{ 1.0f, 0.0f, 0.0f, 0.0f };
            glm::vec3 ErrPos{ 0.0f }; glm::quat ErrRot{ 1.0f, 0.0f, 0.0f, 0.0f };
            bool HasServer = false;               // owner: an answer came, not used yet
            uint32_t ServerAck = 0, Reconciled = 0;
            glm::vec3 ServerPos{ 0.0f }; glm::quat ServerRot{ 1.0f, 0.0f, 0.0f, 0.0f };
            nlohmann::json ServerData;
            uint32_t Corrections = 0, Replayed = 0, Applied = 0;
            float LastError = 0.0f;
            uint64_t Seen = 0;
            bool Warned = false;
        };
        std::unordered_map<uint64_t, NetPredicted> m_NetPredict;
        uint64_t m_NetFrame = 0;
        bool m_NetReplaying = false;
        void NetPredict(float dt);         // after the scripts: inputs, simulation, the host's answers (GameSessionNet.cpp)
        void NetReconcile(entt::entity e, NetPredicted& p);
        bool NetSimulate(entt::entity e, NetPredicted& p, const nlohmann::json& input, float dt);
        // Lag compensation: each networked entity's world pose by host time (NetSession::HostTime), the last
        // m_NetHistorySeconds of them
        struct NetPose { double T = 0.0; glm::vec3 P{ 0.0f }; glm::quat Q{ 1.0f, 0.0f, 0.0f, 0.0f }; };
        std::unordered_map<uint64_t, std::deque<NetPose>> m_NetPoses;
        float m_NetHistorySeconds = 1.0f;
        void NetRecordHistory();
        float m_NetRate = 20.0f, m_NetAcc = 0.0f;
        bool m_LevelChanging = false;      // EnterLevel's Stop / Start keep the network session
        // Levels for everyone: a client follows the host's "$level" (m_NetFollowing while it asks for it; its own
        // level.change is ignored), holding back later network events until it has arrived (m_NetHold, m_NetDeferred)
        bool m_NetFollowing = false, m_NetHold = false, m_NetWarnedChange = false;
        std::vector<NetEvent> m_NetDeferred;
        std::vector<uint64_t> m_NetFollowCarry;
        bool LevelPending() const;

        Scene& m_Scene;
        std::unique_ptr<PhysicsWorld> m_Physics;
        std::unique_ptr<NavGrid> m_Nav;
        std::unique_ptr<NavMesh> m_NavMesh;
        std::unique_ptr<FogOfWar> m_Fog;
        std::unique_ptr<AudioEngine> m_Audio;          // before the script engine: it holds pointers to these
        std::unique_ptr<PrefabLibrary> m_Prefabs;
        std::unique_ptr<ScriptEngine> m_Scripts;
        std::unique_ptr<Campaign> m_Campaign;
        std::unique_ptr<LevelStreamer> m_Streams;
        std::unique_ptr<LoadingScreen> m_LoadScreen;
        float m_LoadWait = 0.0f, m_LoadUp = 0.0f, m_LoadAlpha = 0.0f;
        int m_LoadEntered = 0;                         // ApplyPending entered a level: 1 a change or restart, 2 a save
        std::vector<std::pair<glm::vec3, glm::vec3>> m_NavPending;   // changed boxes not re-baked yet
        float m_NavTimer = 1.0e9f;                                  // seconds since the last automatic re-bake
        std::vector<std::pair<glm::vec3, glm::vec3>> m_MeshPending; // the same for the navigation mesh
        float m_MeshTimer = 1.0e9f;
        bool m_Running = false;
    };

} // namespace Engine
