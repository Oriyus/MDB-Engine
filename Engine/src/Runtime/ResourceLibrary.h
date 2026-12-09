#pragma once
#include "Scene/SceneSerializer.h"

#include <nlohmann/json.hpp>
#include <filesystem>
#include <functional>
#include <vector>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace Engine {

    class Mesh;
    class Model;
    class Texture2D;
    class TerrainData;
    struct AnimGraph;
    struct GameDatabase;
    struct QuestBook;
    struct UIDocument;
    struct MaterialAsset;
    struct MaterialDesc;
    struct ShaderGraph;
    struct SGCompiled;

    // The shared meshes and textures that scene and prefab files refer to by name:
    //   geometry "cube" (unit cube), "plane" (12 x 12), "sphere" (diameter 1), "model" (Models/BoomBox.glb),
    //            "model:<path>" (any model file, e.g. "model:Models/Fox.glb")
    //   texture  "checker", "texture:<path>" (any image, e.g. "texture:Textures/fence.png")
    //   texture  "checker"
    // Sphere and model are created on first use. Needs a GL context.
    class ResourceLibrary {
    public:
        // assetDir: the project's Assets (textures, models by path); engineDir: the engine's files (the sample model)
        ResourceLibrary(std::string assetDir, std::string engineDir);
        ~ResourceLibrary();
        ResourceLibrary(const ResourceLibrary&) = delete;
        ResourceLibrary& operator=(const ResourceLibrary&) = delete;

        std::shared_ptr<Mesh> Cube() const;
        std::shared_ptr<Mesh> Plane() const;
        std::shared_ptr<Mesh> Sphere();
        std::shared_ptr<Mesh> Capsule();     // "capsule": 1 wide, 2 tall
        std::shared_ptr<Mesh> Cylinder();    // "cylinder": 1 wide, 1 tall
        std::shared_ptr<Mesh> Cone();        // "cone": 1 wide base, 1 tall
        std::shared_ptr<Mesh> Grid();        // "grid": the 12 x 12 plane as 128 x 128 quads (for vertex offsets: water)
        std::shared_ptr<Model> SampleModel();          // may be invalid if the file is missing
        // Any model file under the asset folder, loaded once ("Models/Fox.glb"). Null if it can't be loaded.
        // In scene files its geometry name is "model:Models/Fox.glb".
        std::shared_ptr<Model> LoadModel(const std::string& path);
        // A generated level of detail of a model file: "model:<path>#simplify<percent>" (Model::Simplified; logged when made)
        std::shared_ptr<Model> SimplifiedModel(const std::string& path, int percent);
        void AddClipLibrary(Model& model, const std::string& path);   // <model name>.clips.json, if there is one
        std::shared_ptr<Texture2D> Checker() const;
        // Any image under the asset folder, loaded once ("Textures/fence.png"). Null if it can't be loaded.
        // In scene files its texture name is "texture:Textures/fence.png".
        std::shared_ptr<Texture2D> LoadTexture(const std::string& path);
        // A terrain's heights and paint ("Terrains/x.terrain"), cached until the file changes. Null if missing or unreadable.
        // The data is shared: copy it before changing it (the editor does, per stroke).
        std::shared_ptr<TerrainData> LoadTerrain(const std::string& path);
        // A terrain layer's NormalMap / RoughnessMap / HeightMap packed into one linear RGBA texture (RG normal X / Y,
        // B roughness, A height) at the largest of their sizes, cached by the paths, NormalFlipY and the files' times,
        // so it is cheap to call every frame. Null if the layer names no map; missing files are left out (warned once).
        std::shared_ptr<const TerrainSurfaceMaps> LoadTerrainSurface(const TerrainLayer& layer);
        // Write it (the editor's scene save) and remember it as that file's contents
        bool SaveTerrain(const std::string& path, const std::shared_ptr<TerrainData>& data);
        // An animation graph ("AnimGraphs/x.json"), cached until the file changes. Null if missing or unreadable.
        std::shared_ptr<const AnimGraph> LoadAnimGraph(const std::string& path);
        // The editor's live copy of a graph (it edits it while the game runs): what LoadAnimGraph returns from now on
        void SetAnimGraph(const std::string& path, std::shared_ptr<const AnimGraph> graph);
        // The game database (GameDatabase::kPath), cached until the file changes; an empty one if there is none
        std::shared_ptr<const GameDatabase> LoadDatabase();   // Data/database.json, with DLC / mod copies merged in by id
        // The editor's live copy (edited while the game runs): what LoadDatabase returns until the file changes again
        void SetDatabase(std::shared_ptr<const GameDatabase> db);
        // The quests (QuestBook::kPath), the same way: cached until the file changes, the editor's live copy until then
        std::shared_ptr<const QuestBook> LoadQuests();
        void SetQuests(std::shared_ptr<const QuestBook> book);
        // A UI layout ("UI/x.json", made in the UI Editor), cached until the file changes. Null if missing or unreadable.
        std::shared_ptr<const UIDocument> LoadUIDocument(const std::string& path);
        // The editor's live copy (edited while the game runs): what LoadUIDocument returns until the file changes again
        void SetUIDocument(const std::string& path, std::shared_ptr<const UIDocument> doc);

        // ---- Material files ("Materials/x.mat", Renderer/MaterialAsset.h)
        // Loaded once and kept: every caller gets the same object, which changes in place when the file changes
        // (RefreshMaterials) or the editor edits it, so every part and terrain layer using it follows. A missing file
        // gives an asset marked Missing (drawn magenta) that loads once the file appears. Null only for an empty path.
        std::shared_ptr<MaterialAsset> LoadMaterial(const std::string& path);
        // The editor's unsaved contents of a material (its own keys): used from now on, resolved with the materials
        // that inherit from it, until the file is read again
        void SetMaterialFile(const std::string& path, const nlohmann::json& contents);
        // Write a material file (with "version": 1) and use its contents
        bool SaveMaterial(const std::string& path, const nlohmann::json& contents, std::string* error = nullptr);
        // Read the file again (dropping SetMaterialFile changes)
        void ReloadMaterial(const std::string& path);
        // Re-read material files that changed on disk (or appeared), except those keep() says to keep. True if any did.
        bool RefreshMaterials(const std::function<bool(const MaterialAsset&)>& keep = {});
        std::vector<std::shared_ptr<MaterialAsset>> LoadedMaterials() const;   // by path
        // A material with this look (older scene files kept it on the Mesh Renderer): a file under Materials/Generated
        // with the same values, else a new one named after nameHint (made unique). Written to disk only after
        // SetWriteGeneratedMaterials(true) (the editor); otherwise it lives in memory (the Game never writes Assets).
        std::string MaterialForLook(const std::string& nameHint, const MaterialDesc& look);
        void SetWriteGeneratedMaterials(bool write) { m_WriteGenerated = write; }
        // ---- Shader graphs ("Shaders/x.shadergraph", Renderer/ShaderGraph.h), used by materials ("shader": path)
        // The graph, cached until the file changes (or the editor's live copy, SetShaderGraph). Null if unreadable.
        std::shared_ptr<const ShaderGraph> LoadShaderGraph(const std::string& path);
        // Its compiled form (errors included); null if there is no graph. Cheap to call (cached with the graph).
        const SGCompiled* CompiledShaderGraph(const std::string& path);
        // The editor's live copy: used from now on (also while playing); every material using it is resolved again
        void SetShaderGraph(const std::string& path, const ShaderGraph& graph);
        // Read graph files that changed on disk again (not the one the editor holds: keep). True if any did.
        bool RefreshShaderGraphs(const std::function<bool(const std::string& path)>& keep = {});
        // A material that only uses the graph with its default params (the editor's preview): its (in-memory) path
        std::string GraphPreviewMaterial(const std::string& graphPath);
        // A linear image for material data (normal, metal / roughness maps), optionally with green flipped
        // (DirectX normal maps); cached. Null if it can't be read.
        std::shared_ptr<Texture2D> LoadDataTexture(const std::string& path, bool flipGreen = false, bool normalMap = false);   // normalMap: BC5
        // Grey roughness and metallic maps (either may be empty) packed into glTF's G / B layout; cached
        std::shared_ptr<Texture2D> PackMetalRough(const std::string& roughness, const std::string& metallic);
        // A normal map (or flat, without one) with the height map (grey, white = high) in its alpha: parallax occlusion mapping
        std::shared_ptr<Texture2D> PackNormalHeight(const std::string& normal, bool flipGreen, const std::string& height);

        // Files were renamed or moved (the editor's Assets panel). Every cache entry whose path `moved` maps to a new
        // path is keyed by the new one: the same objects, so their users keep them and are named by the new path from
        // now on (GeometryName, TextureName, MaterialAsset::Path). Entries that had failed to load are dropped (the
        // file may load now). moved: the new path, or nullopt for a path that stays. Call RefreshMaterials and
        // RefreshShaderGraphs afterwards for files whose contents were rewritten.
        void RenameAssets(const std::function<std::optional<std::string>(const std::string&)>& moved);

        // Name <-> resource mapping for SceneSerializer, PrefabLibrary and ScriptEngine.
        // The functions keep a pointer to this library, so it must outlive their users.
        ResourceRegistry Registry();

    private:
        std::string m_AssetDir, m_EngineDir;
        std::shared_ptr<Mesh> m_Cube, m_Plane, m_Sphere, m_Capsule, m_Cylinder, m_Cone, m_Grid;
        std::shared_ptr<Model> m_Model;
        std::unordered_map<std::string, std::shared_ptr<Model>> m_Models;   // by path, for "model:<path>"
        std::shared_ptr<Texture2D> m_Checker;
        std::unordered_map<std::string, std::shared_ptr<Texture2D>> m_Textures;   // by path, for "texture:<path>"
        struct CachedTerrain { std::shared_ptr<TerrainData> Data; std::filesystem::file_time_type Stamp; };
        std::unordered_map<std::string, CachedTerrain> m_Terrains;                // by path
        struct CachedSurface { std::shared_ptr<const TerrainSurfaceMaps> Data; std::filesystem::file_time_type Stamps[3]; };
        std::unordered_map<std::string, CachedSurface> m_Surfaces;                // by the three paths + flip
        // Raw = as read (or the editor's live copy), Data = with its shared machines filled in (ResolveAnimGraph); Deps = the
        // machine files it took in, as they were then (one of them reloaded or edited: resolved again)
        struct CachedGraph {
            std::shared_ptr<const AnimGraph> Raw, Data; std::filesystem::file_time_type Stamp; bool Live = false;
            std::vector<std::pair<std::string, std::shared_ptr<const AnimGraph>>> Deps;
        };
        std::unordered_map<std::string, CachedGraph> m_Graphs;                    // by path
        std::vector<std::string> m_GraphsResolving;                               // (a graph that uses itself)
        std::shared_ptr<const GameDatabase> m_Database;
        std::filesystem::file_time_type m_DatabaseStamp{};
        uint64_t m_DatabaseMounts = 0;                   // Mounts::Revision the database was merged at
        bool m_DatabaseLive = false;
        std::shared_ptr<const QuestBook> m_Quests;
        std::filesystem::file_time_type m_QuestsStamp{};
        struct CachedUI { std::shared_ptr<const UIDocument> Data; std::filesystem::file_time_type Stamp; bool Missing = false; };
        std::unordered_map<std::string, CachedUI> m_UIDocs;                       // by path
        std::unordered_map<std::string, std::shared_ptr<Texture2D>> m_DataTextures;   // linear maps, packed maps
        struct CachedMaterial { std::shared_ptr<MaterialAsset> Asset; std::filesystem::file_time_type Stamp{}; std::string ReadError; bool Virtual = false; };
        std::unordered_map<std::string, CachedMaterial> m_Materials;              // by path
        std::unordered_map<std::string, std::string> m_Looks;                      // generated materials: values (JSON) -> path
        bool m_LooksIndexed = false, m_WriteGenerated = false;
        struct CachedShaderGraph;
        std::unordered_map<std::string, std::shared_ptr<CachedShaderGraph>> m_ShaderGraphs;   // by path
        static ResourceLibrary* s_GraphLoaderOwner;               // the library whose LoadShaderGraph Subgraph nodes use
        CachedShaderGraph* ShaderGraphEntry(const std::string& path);
        void ReadMaterialFile(CachedMaterial& c);
        void ResolveMaterialTree(MaterialAsset& m, std::vector<MaterialAsset*>& resolving, std::vector<const MaterialAsset*>& done);
        void ResolveMaterials();
    };

} // namespace Engine
