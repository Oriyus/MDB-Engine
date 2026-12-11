#pragma once
#include "Scene/Scene.h"
#include "Renderer/PostProcess.h"
#include "Renderer/Shadowmap.h"
#include "Renderer/VolumetricFog.h"

#include <glm/glm.hpp>
#include <functional>
#include <nlohmann/json.hpp>
#include <memory>
#include <string>
#include <unordered_set>

namespace Engine {

    class Renderable;
    class Texture2D;
    class TerrainData;
    struct AnimGraph;
    struct GameDatabase;
    struct QuestBook;
    struct UIDocument;
    struct MaterialDesc;
    class PrefabLibrary;

    // Maps names stored in the file to live resources, and back
    struct ResourceRegistry {
        std::function<std::string(const std::shared_ptr<Renderable>&)> GeometryName;
        std::function<std::shared_ptr<Renderable>(const std::string&)> FindGeometry;
        std::function<std::string(const std::shared_ptr<Texture2D>&)>  TextureName;
        std::function<std::shared_ptr<Texture2D>(const std::string&)>  FindTexture;
        // A terrain's heights and paint from its file under Assets ("Terrains/x.terrain"); null if there is none
        std::function<std::shared_ptr<TerrainData>(const std::string&)> LoadTerrain;
        // A terrain layer's normal / roughness / height maps packed into one texture; null if it names none
        std::function<std::shared_ptr<const TerrainSurfaceMaps>(const TerrainLayer&)> LoadTerrainSurface;
        // An animation graph ("AnimGraphs/x.json"); null if missing or unreadable
        std::function<std::shared_ptr<const AnimGraph>(const std::string&)> LoadAnimGraph;
        // The game database (Assets/Data/database.json); an empty one if there is no file. Cheap to call (cached).
        std::function<std::shared_ptr<const GameDatabase>()> LoadDatabase;
        // The quests (Assets/Data/quests.json); an empty book if there is no file. Cheap to call (cached).
        std::function<std::shared_ptr<const QuestBook>()> LoadQuests;
        // A UI layout ("UI/x.json"); null if missing or unreadable. Cheap to call (cached until the file changes).
        std::function<std::shared_ptr<const UIDocument>(const std::string&)> LoadUIDocument;
        // A material file ("Materials/x.mat"); the shared, live object (ResourceLibrary::LoadMaterial). Null for an empty path.
        std::function<std::shared_ptr<MaterialAsset>(const std::string&)> LoadMaterial;
        // Replace a material's contents (not the file) for every user: script material.set, undone when Play stops
        std::function<void(const std::string&, const nlohmann::json&)> SetMaterialFile;
        // A material file with this look (older files kept it on the Mesh Renderer): an existing one under
        // Materials/Generated with the same values, else a new one named after nameHint. Its path; "" if it can't be made.
        std::function<std::string(const std::string& nameHint, const MaterialDesc&)> MaterialForLook;
        // For reading a level's files ahead (Runtime/AssetPrefetch): the Assets folder (ends in '/'), and the absolute
        // paths of the models and images loaded already. Either may be empty (no prefetch).
        std::string AssetDir, BuiltinModel;   // BuiltinModel: the file of geometry "model"
        std::function<std::unordered_set<std::string>()> LoadedAssets;
        // Forget generated levels of detail and impostor atlases (made again on use, from Library's caches when they match)
        std::function<void()> ClearGenerated;
    };

    // Everything about a level that isn't an entity. The scene's ambient intensity is saved
    // with it too (it lives on Scene). The app copies these in before Save and out after Load.
    struct SceneSettings {
        // Environment
        std::string EnvironmentMap;      // file name in Assets/Environments; empty = procedural sky
        bool  ShowSky = true;
        float SkyBlur = 0.0f;
        float SkyRotation = 0.0f;        // degrees

        PostSettings Post;
        ShadowSettings Shadows;

        // SSAO and bloom tuning (members of those passes, not of PostSettings)
        float AORadius = 0.5f, AOBias = 0.025f;
        int   AOSamples = 16;
        float BloomThreshold = 1.0f, BloomKnee = 0.5f, BloomRadius = 1.0f, BloomMaxBrightness = 8.0f;

        VolumetricFogSettings VolumetricFog;
        float Gravity = 9.81f;           // m/s^2, downward

        // Editor camera
        glm::vec3 CameraPosition{ 0.0f, 1.0f, 6.0f };
        float CameraYaw = -90.0f, CameraPitch = 0.0f;   // degrees
        float CameraFocusDistance = 6.0f;
    };

    // The scene's own settings sections (kept on Scene, not in SceneSettings): taken from a scene, put back into one
    struct SceneSections {
        float Ambient = 1.0f;
        Scene::WindSettings Wind;
        Scene::LodSettings Lod;
        Scene::ReflectionSettings Reflections;
        Scene::CameraEffectSettings CameraFx;
        std::vector<Scene::PostShader> PostShaders;
        SkySettings Sky;
        Scene::MapSettings Map;
        Scene::LightmapSettings Lightmap;
        NavMeshSettings NavMesh;
        Scene::MusicSettings Music;
        static SceneSections From(const Scene& scene);
        void ApplyTo(Scene& scene) const;            // the map picture reloads only if it changed (Map.Revision)
    };

    class SceneSerializer {
    public:
        // A scene file's "settings" block: the SceneSettings plus the scene's sections. FromJson reads into the
        // values given (sections the block lacks: SceneSettings keeps them, the scene's go to their defaults, wind
        // and ambient keep theirs); false (and both untouched) on a bad value. Used by Save / Load and the editor's undo.
        static nlohmann::json SettingsToJson(const SceneSettings& s, const SceneSections& sections);
        static bool SettingsFromJson(const nlohmann::json& j, SceneSettings& s, SceneSections& sections, std::string* error = nullptr);
        // The "postShaders" section: [{ "shader": path, "enabled": false (only when off), "params": { name: number |
        // [2..4 numbers] | "texture path" } }]. FromJson throws on a bad entry (no shader, a param of another kind).
        static nlohmann::json PostShadersToJson(const std::vector<Scene::PostShader>& list);
        static std::vector<Scene::PostShader> PostShadersFromJson(const nlohmann::json& j);

        // prefabs: resolves prefab links on Load and lets Save store unmodified instances as links.
        // Without it, instances are saved with full copies and links in files load as empty entities.
        SceneSerializer(Scene& scene, ResourceRegistry resources, PrefabLibrary* prefabs = nullptr)
            : m_Scene(scene), m_Resources(std::move(resources)), m_Prefabs(prefabs) {}

        // settings may be null: then only the entities are written / read.
        // On Load, sections missing from the file (older files) leave those settings untouched,
        // so pass in the current values. Nothing changes unless the whole file parses.
        bool Save(const std::string& path, const SceneSettings* settings = nullptr) const;
        bool Load(const std::string& path, SceneSettings* settings = nullptr);   // replaces the scene's contents

    private:
        Scene& m_Scene;
        ResourceRegistry m_Resources;
        PrefabLibrary* m_Prefabs = nullptr;
    };

} // namespace Engine
