#pragma once
#include <memory>
#include <string>
#include <unordered_set>

namespace Assimp { class Importer; }
#include <nlohmann/json_fwd.hpp>

namespace Engine {
    struct ResourceRegistry;

    // Reads a level's files ahead of loading it, on worker threads, so the load itself (on the main thread, which
    // creates the GL objects) only has to take them. A job for a scene file walks the scene JSON (and the prefabs and
    // material files it names) for models, images and terrain files, then, several at a time:
    //   - imports each model with assimp (the expensive part of a model load), then lists the images it uses,
    //   - reads each image file, and the texture cache entries (Library/TextureCache) its bytes key to,
    //   - reads each .terrain file and the scene file itself.
    // Consumers take each item once: Model's constructor (TakeModel), Texture2D's path constructor, TextureCompress::Load,
    // TerrainData::Load and SceneSerializer::Load (TakeFile). What nobody took is dropped by Release.
    //
    // SceneSerializer::Load takes what a job read for its file (waiting for the rest); GameSession starts one when level.change / saves.load / level.preload asks, and
    // enters the level once it is done, so the level being left keeps running meanwhile. One background job at a
    // time: starting one for another file drops the old one. On the web (no threads) a job runs at once, in turn.
    // MDB_PREFETCH=0 turns it all off (loads read their own files, as before).
    namespace AssetPrefetch {
        bool Enabled();

        // Where a job finds things: the Assets folder (ends in '/'), the built-in "model" file, and the absolute paths of
        // the models and images loaded already (left out)
        struct Sources { std::string AssetDir, BuiltinModel; std::unordered_set<std::string> Loaded; };
        Sources SourcesFrom(const ResourceRegistry& resources);

        // Start a job for `sceneFile` (absolute) in the background. Keeps a job for the same file; drops any other background job.
        void Start(const std::string& sceneFile, const Sources& sources);
        // Like Start, for a streamed sub-level (LevelStreamComponent): kept when Start drops the background job, and
        // several may run at once (each its own thread). Dropped by Release (SceneSerializer::Load does it) and Cancel.
        void StartStream(const std::string& sceneFile, const Sources& sources);
        // The job for `sceneFile`: -1 none, else 0..1 (1 = done)
        float Progress(const std::string& sceneFile);
        bool Ready(const std::string& sceneFile);
        // SceneSerializer::Load: wait for the job reading this file, if there is one
        void LoadNow(const std::string& sceneFile);
        void Release(const std::string& sceneFile);   // drop the job for this file and what it read that wasn't taken
        void Cancel();                                // stop and drop every job

        // Main thread: hand over a prefetched item (once). Paths are absolute, as the consumer would open them.
        std::unique_ptr<Assimp::Importer> TakeModel(const std::string& path);
        bool TakeFile(const std::string& path, std::string& bytes);
        bool TakeScene(const std::string& path, nlohmann::json& root);   // the scene file, parsed already

        unsigned int ModelImportFlags();          // what Model imports with (a prefetched import must match)

        struct Stats { int Models = 0, Files = 0, ModelsTaken = 0, FilesTaken = 0; double Seconds = 0.0; };
        Stats LastStats(const std::string& sceneFile);   // of the job for that file (zeros if none)
    }

} // namespace Engine
