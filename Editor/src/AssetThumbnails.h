#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine { class ResourceLibrary; class PrefabLibrary; class SceneRenderer; class Texture2D; }

// Pictures of models, materials and prefabs for the Assets panel's tiles. Get(path) returns a texture once one is made
// (0 until then: the tile keeps its badge); Update (outside the ImGui frame) makes at most one a frame with its own
// SceneRenderer: the asset alone under the procedural sky and a studio sun, framed from the front-left above, 128 px.
// Pictures are kept in <project>/Library/Thumbnails/<hash of path + file time>.png, so the next start only reads them;
// a file that changes gets a new picture (checked when its tile is drawn, at most every 2 s per file). A prefab's
// picture follows its own file only (not files it nests).
class AssetThumbnails {
public:
    AssetThumbnails(std::string engineDir, std::string assetDir, std::string cacheDir);
    ~AssetThumbnails();

    static bool Supports(const std::string& path);          // .gltf .glb .fbx .obj .dae, .mat, prefab .json under Prefabs/
    uint32_t Get(const std::string& path);                  // GL texture, 0 = none yet
    void Update(Engine::ResourceLibrary& resources, Engine::PrefabLibrary& prefabs);
    void Clear();                                           // forget every picture (they are made again as asked)

    // Test hooks
    int Made() const { return m_Made; }                     // pictures drawn (not read from the cache)
    int Loaded() const { return m_Loaded; }                 // read from the cache
    int Pending() const { return (int)m_Queue.size(); }
    std::string CacheFile(const std::string& path) const;   // "" if the file doesn't exist
    bool Mean(const std::string& path, float rgb[3]);       // the picture's mean colour, read back (false: none)
    static constexpr int kSize = 128;

private:
    struct Entry {
        std::shared_ptr<Engine::Texture2D> Texture;
        std::filesystem::file_time_type Time{};
        double Checked = -1e9;                            // when the file's time was last read (seconds)
        bool Queued = false, Failed = false;
        float Mean[3] = { 0, 0, 0 };
    };
    bool Make(const std::string& path, Entry& e, Engine::ResourceLibrary& resources, Engine::PrefabLibrary& prefabs);

    std::string m_EngineDir, m_AssetDir, m_CacheDir;
    std::unique_ptr<Engine::SceneRenderer> m_Renderer;
    std::unordered_map<std::string, Entry> m_Entries;
    std::vector<std::string> m_Queue;
    int m_Made = 0, m_Loaded = 0;
};
