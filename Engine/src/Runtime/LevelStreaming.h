#pragma once
#include <nlohmann/json.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

    class Scene;
    class PrefabLibrary;
    class ScriptEngine;
    struct ResourceRegistry;

    enum class StreamState { Unloaded = 0, Loading = 1, Loaded = 2 };

    // Level streaming: entities with a LevelStreamComponent bring a scene file (a sub-level) into the running level when
    // the viewer comes near and take it out again when it goes away. Streamed entities are children of the stream entity
    // (the file's roots under it, so the sub-level sits where the stream entity is) and carry a StreamedComponent.
    //
    // Loading reads the file's models and images ahead on worker threads (AssetPrefetch::StartStream) and builds the
    // entities once that is done (on the main thread: about what a level load costs for that file). Unloading keeps the
    // entities as they were (EntityState, plus their scripts' on_save data) in memory, so coming back finds the crate
    // where it was pushed; save games and level changes keep that memory too (Capture / Restore).
    //
    // IDs: an entity streamed from the file gets an ID mixed from the stream entity's and its own, the same every time,
    // so saves, joints between streamed parts and scripts naming them by uid keep working.
    class LevelStreamer {
    public:
        LevelStreamer(Scene& scene, const std::string& assetDir, const ResourceRegistry& resources, PrefabLibrary* prefabs);

        void SetScripts(ScriptEngine* scripts) { m_Scripts = scripts; }
        // Forget every stream (Stop). The scene keeps what is in it.
        void Reset();

        // Per frame while running: the viewer's world position (the primary camera's, or the entity set with SetViewer),
        // auto loads / unloads by distance, and builds the loads whose files are read.
        void Update();
        bool Load(uint64_t streamId, bool now);    // now: build at once (reads what isn't read yet); false = no such stream
        bool Unload(uint64_t streamId);
        StreamState State(uint64_t streamId) const;
        float Progress(uint64_t streamId) const;   // 0..1 while loading; 1 loaded; 0 unloaded
        int EntityCount(uint64_t streamId) const;  // streamed in now
        float Distance(uint64_t streamId) const;   // from the viewer to the stream's box (-1: no viewer)
        void SetViewer(uint64_t entityId) { m_Viewer = entityId; }   // 0 = the primary camera
        uint64_t Viewer() const { return m_Viewer; }
        // Ids of every stream entity in the scene, in registry order
        std::vector<uint64_t> Streams() const;

        // For save games and level changes: { "<stream id>": { "loaded": bool, "states": [...], "scripts": {...} } }
        // (states: the streamed entities, as they are now if loaded, else as they were left; scripts: unloaded only,
        // since loaded ones are in the level's script capture).
        nlohmann::json Capture();
        // After the level file (and its saved differences) are in the scene and before scripts start: remembers what
        // was left and builds the loaded streams at once from their states.
        void Restore(const nlohmann::json& streams);

        // stream_loaded / stream_unloaded { stream, scene, entities } (wired to ScriptEngine::EmitEvent)
        std::function<void(const std::string&, const nlohmann::json&)> OnEvent;

    private:
        struct Slot {
            StreamState State = StreamState::Unloaded;
            std::string File;                         // absolute, while loading
            nlohmann::json States;                    // memory: null = never unloaded (build from the file)
            nlohmann::json Scripts;                   // memory: on_save data of its entities' scripts
            float WaitedFrames = 0;
        };
        bool Build(uint64_t streamId, Slot& slot);
        void Emit(const char* name, uint64_t streamId, int count);
        bool ViewerPosition(glm::vec3& out) const;
        float DistanceTo(uint64_t streamId, const glm::vec3& viewer) const;

        Scene& m_Scene;
        std::string m_AssetDir;
        const ResourceRegistry& m_Resources;
        PrefabLibrary* m_Prefabs = nullptr;
        ScriptEngine* m_Scripts = nullptr;
        uint64_t m_Viewer = 0;
        std::unordered_map<uint64_t, Slot> m_Slots;
    };

} // namespace Engine
