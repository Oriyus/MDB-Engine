#include "Runtime/ResourceLibrary.h"
#include "Core/Mounts.h"
#include "Renderer/ShaderGraph.h"
#include "Core/SplashScreen.h"
#include "Renderer/MaterialAsset.h"
#include "Renderer/Mesh.h"
#include "Renderer/Model.h"
#include "Renderer/Impostor.h"
#include "Renderer/DiskCache.h"
#include "Renderer/Texture.h"
#include "Renderer/TextureCompress.h"
#include "Renderer/IesProfile.h"
#include "Scene/Terrain.h"
#include "Animation/AnimGraph.h"
#include "Runtime/GameDatabase.h"
#include "Runtime/Quests.h"
#include "Runtime/UIDocument.h"
#include "Core/Log.h"

#include <stb_image.h>      // implementation is compiled in Texture.cpp
#include <glm/glm.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace Engine {

    namespace {
        std::shared_ptr<Texture2D> MakeChecker() {
            const uint32_t size = 256, cell = 32;
            std::vector<uint8_t> pixels(size * size * 4);
            for (uint32_t y = 0; y < size; y++) {
                for (uint32_t x = 0; x < size; x++) {
                    const bool light = ((x / cell) + (y / cell)) % 2 == 0;
                    const uint8_t c = light ? 230 : 60;
                    uint8_t* p = &pixels[(y * size + x) * 4];
                    p[0] = c; p[1] = c; p[2] = light ? 255 : c; p[3] = 255;
                }
            }
            return std::make_shared<Texture2D>(size, size, pixels.data());
        }
    }

    ResourceLibrary* ResourceLibrary::s_GraphLoaderOwner = nullptr;

    ResourceLibrary::ResourceLibrary(std::string assetDir, std::string engineDir)
        : m_AssetDir(std::move(assetDir)), m_EngineDir(std::move(engineDir)) {
        m_Cube = Mesh::CreateCube();
        m_Plane = Mesh::CreatePlane(12.0f, 6.0f);
        m_Checker = MakeChecker();
        // Compressed textures are cached next to the project's Assets (<project>/Library/TextureCache)
        TextureCompress::SetCacheDir(m_AssetDir.empty() ? std::string() : m_AssetDir + "../Library/TextureCache/");
        Model::SetCacheDir(m_AssetDir.empty() ? std::string() : m_AssetDir + "../Library/MeshCache/");   // generated levels of detail
        Impostors::SetCacheDir(m_AssetDir.empty() ? std::string() : m_AssetDir + "../Library/ImpostorCache/");
        // Subgraph nodes read their files through this library (the editor's unsaved copies win)
        s_GraphLoaderOwner = this;
        SetShaderGraphLoader([this](const std::string& path) { return LoadShaderGraph(path); });
    }

    ResourceLibrary::~ResourceLibrary() {
        if (s_GraphLoaderOwner == this) { SetShaderGraphLoader(nullptr); s_GraphLoaderOwner = nullptr; }
    }

    std::shared_ptr<Mesh> ResourceLibrary::Cube() const { return m_Cube; }
    std::shared_ptr<Mesh> ResourceLibrary::Plane() const { return m_Plane; }
    std::shared_ptr<Texture2D> ResourceLibrary::Checker() const { return m_Checker; }

    std::shared_ptr<Mesh> ResourceLibrary::Sphere() {
        if (!m_Sphere) m_Sphere = Mesh::CreateSphere(48);
        return m_Sphere;
    }

    std::shared_ptr<Mesh> ResourceLibrary::Capsule() { if (!m_Capsule) m_Capsule = Mesh::CreateCapsule(40); return m_Capsule; }
    std::shared_ptr<Mesh> ResourceLibrary::Cylinder() { if (!m_Cylinder) m_Cylinder = Mesh::CreateCylinder(40); return m_Cylinder; }
    std::shared_ptr<Mesh> ResourceLibrary::Cone() { if (!m_Cone) m_Cone = Mesh::CreateCone(40); return m_Cone; }
    std::shared_ptr<Mesh> ResourceLibrary::Grid() { if (!m_Grid) m_Grid = Mesh::CreateGrid(12.0f, 128, 6.0f); return m_Grid; }

    std::shared_ptr<Model> ResourceLibrary::SampleModel() {
        if (!m_Model) m_Model = std::make_shared<Model>(m_EngineDir + "Models/BoomBox.glb");   // built in: "model"
        return m_Model;
    }

    std::shared_ptr<Texture2D> ResourceLibrary::LoadTexture(const std::string& path) {
        if (auto it = m_Textures.find(path); it != m_Textures.end()) return it->second;
        // An IES light profile (.ies): baked into an image of brightness over angles (IesProfile::Bake), used like a cookie
        if (path.size() > 4 && (path.compare(path.size() - 4, 4, ".ies") == 0 || path.compare(path.size() - 4, 4, ".IES") == 0)) {
            IesProfile profile;
            std::string error;
            std::shared_ptr<Texture2D> tex;
            if (LoadIesProfile(Mounts::File(m_AssetDir, path), profile, &error)) {
                const std::vector<uint8_t> px = profile.Bake(256, 128);
                tex = std::make_shared<Texture2D>(256u, 128u, px.data(), true);
                if (tex->GetID() == 0) tex = nullptr;
            } else ENGINE_WARN("Light profile {}: {}", path, error);
            return m_Textures[path] = tex;
        }
        auto tex = std::make_shared<Texture2D>(Mounts::File(m_AssetDir, path));
        if (tex->GetID() == 0) tex = nullptr;            // remembered too: don't retry every frame
        return m_Textures[path] = tex;
    }

    std::shared_ptr<TerrainData> ResourceLibrary::LoadTerrain(const std::string& path) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path file = fs::u8path(Mounts::File(m_AssetDir, path));
        const auto stamp = fs::last_write_time(file, ec);
        if (ec) return nullptr;                           // no file (yet): the caller makes a flat terrain
        auto it = m_Terrains.find(path);
        if (it != m_Terrains.end() && it->second.Stamp == stamp) return it->second.Data;
        std::string error;
        auto data = TerrainData::Load(file.string(), &error);
        if (!data) { ENGINE_WARN("Terrain {}: {}", path, error); return nullptr; }
        m_Terrains[path] = { data, stamp };
        return data;
    }

    std::shared_ptr<const TerrainSurfaceMaps> ResourceLibrary::LoadTerrainSurface(const TerrainLayer& layer) {
        namespace fs = std::filesystem;
        const std::string paths[3] = { layer.NormalMap, layer.RoughnessMap, layer.HeightMap };
        if (paths[0].empty() && paths[1].empty() && paths[2].empty()) return nullptr;
        const std::string key = paths[0] + '|' + paths[1] + '|' + paths[2] + (layer.NormalFlipY ? "|flipY" : "");
        fs::file_time_type stamps[3]{};
        for (int i = 0; i < 3; i++) {
            std::error_code ec;
            if (!paths[i].empty()) stamps[i] = fs::last_write_time(fs::u8path(Mounts::File(m_AssetDir, paths[i])), ec);
        }
        if (auto it = m_Surfaces.find(key); it != m_Surfaces.end() &&
            it->second.Stamps[0] == stamps[0] && it->second.Stamps[1] == stamps[1] && it->second.Stamps[2] == stamps[2])
            return it->second.Data;

        // Read each map (bottom row first, like Texture2D) and pack them at the largest size; a smaller one is
        // stretched with bilinear filtering (wrapping, since the maps repeat)
        struct Image { int W = 0, H = 0; std::vector<uint8_t> Px; };
        Image img[3];
        int maps = 0, W = 0, H = 0;
        static const char* kWhat[3] = { "normal", "roughness", "height" };
        stbi_set_flip_vertically_on_load(true);
        for (int i = 0; i < 3; i++) {
            if (paths[i].empty()) continue;
            int w = 0, h = 0, channels = 0;
            uint8_t* data = stbi_load((Mounts::File(m_AssetDir, paths[i])).c_str(), &w, &h, &channels, 4);
            if (!data) { ENGINE_WARN("Terrain {} map {}: can't read it ({})", kWhat[i], paths[i], stbi_failure_reason()); continue; }
            img[i].W = w; img[i].H = h; img[i].Px.assign(data, data + size_t(w) * h * 4);
            stbi_image_free(data);
            maps |= 1 << i;
            W = std::max(W, w); H = std::max(H, h);
        }
        std::shared_ptr<TerrainSurfaceMaps> out;
        if (maps) {
            auto sample = [](const Image& m, int x, int y, int W, int H, int c) -> float {   // 0..1
                if (m.W == W && m.H == H) return m.Px[(size_t(y) * W + x) * 4 + c] / 255.0f;
                const float fx = (x + 0.5f) * m.W / W - 0.5f, fy = (y + 0.5f) * m.H / H - 0.5f;
                const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
                const float tx = fx - x0, ty = fy - y0;
                auto at = [&](int px, int py) {
                    px = ((px % m.W) + m.W) % m.W; py = ((py % m.H) + m.H) % m.H;
                    return m.Px[(size_t(py) * m.W + px) * 4 + c] / 255.0f;
                };
                return (at(x0, y0) * (1 - tx) + at(x0 + 1, y0) * tx) * (1 - ty) + (at(x0, y0 + 1) * (1 - tx) + at(x0 + 1, y0 + 1) * tx) * ty;
            };
            auto byte = [](float v) { return (uint8_t)std::clamp(std::lround(v * 255.0f), 0L, 255L); };
            std::vector<uint8_t> packed(size_t(W) * H * 4);
            for (int y = 0; y < H; y++) {
                for (int x = 0; x < W; x++) {
                    uint8_t* p = &packed[(size_t(y) * W + x) * 4];
                    p[0] = p[1] = 128; p[2] = 255; p[3] = 128;   // flat, roughness factor 1, middle height
                    if (maps & 1) {
                        glm::vec3 n(sample(img[0], x, y, W, H, 0), sample(img[0], x, y, W, H, 1), sample(img[0], x, y, W, H, 2));
                        n = n * 2.0f - 1.0f;
                        if (layer.NormalFlipY) n.y = -n.y;
                        const float len = glm::length(n);
                        n = len > 1e-4f ? n / len : glm::vec3(0, 0, 1);
                        p[0] = byte(n.x * 0.5f + 0.5f); p[1] = byte(n.y * 0.5f + 0.5f);
                    }
                    if (maps & 2) p[2] = byte(sample(img[1], x, y, W, H, 0));
                    if (maps & 4) p[3] = byte(sample(img[2], x, y, W, H, 0));
                }
            }
            out = std::make_shared<TerrainSurfaceMaps>();
            out->Texture = std::make_shared<Texture2D>((uint32_t)W, (uint32_t)H, packed.data(), false, true);   // compressed (BC7)
            out->Texture->DropPixels();                    // alpha is a height, never alpha-tested
            out->Maps = maps;
        }
        CachedSurface& c = m_Surfaces[key];
        c.Data = out;
        for (int i = 0; i < 3; i++) c.Stamps[i] = stamps[i];
        return out;
    }

    bool ResourceLibrary::SaveTerrain(const std::string& path, const std::shared_ptr<TerrainData>& data) {
        namespace fs = std::filesystem;
        if (!data || path.empty()) return false;
        const fs::path file = fs::u8path(Mounts::File(m_AssetDir, path));
        if (!data->Save(file.string())) return false;
        std::error_code ec;
        m_Terrains[path] = { data, fs::last_write_time(file, ec) };
        return true;
    }

    std::shared_ptr<const AnimGraph> ResourceLibrary::LoadAnimGraph(const std::string& path) {
        namespace fs = std::filesystem;
        if (std::find(m_GraphsResolving.begin(), m_GraphsResolving.end(), path) != m_GraphsResolving.end()) {
            ENGINE_WARN("AnimGraph {}: it uses itself as a machine (through its machine files)", path);
            return nullptr;
        }
        CachedGraph& c = m_Graphs[path];
        if (!c.Live) {                                   // the editor's copy wins until replaced
            std::error_code ec;
            const fs::path file = fs::u8path(Mounts::File(m_AssetDir, path));
            const auto stamp = fs::last_write_time(file, ec);
            if (ec) {
                if (!c.Raw && c.Stamp == fs::file_time_type{}) { ENGINE_WARN("AnimGraph {}: no such file", path); c.Stamp = fs::file_time_type::min(); }
                if (!c.Raw) return nullptr;
            }
            else if (!c.Raw || c.Stamp != stamp) {
                std::string error;
                auto graph = AnimGraph::Load(file.string(), &error);
                if (!graph) ENGINE_WARN("AnimGraph {}: {}", path, error);
                c.Raw = graph; c.Data = nullptr; c.Stamp = stamp; c.Deps.clear();
            }
        }
        if (!c.Raw) return nullptr;
        // Resolved already, and every machine file it took in still the same?
        if (c.Data) {
            bool same = true;
            for (const auto& d : c.Deps) {
                m_GraphsResolving.push_back(path);
                const auto now = LoadAnimGraph(d.first);
                m_GraphsResolving.pop_back();
                if (now != d.second) { same = false; break; }
            }
            if (same) return m_Graphs[path].Data;
        }
        // Fill in its shared machines (each loaded, and so resolved, through here)
        auto resolved = std::make_shared<AnimGraph>(*c.Raw);
        std::vector<std::pair<std::string, std::shared_ptr<const AnimGraph>>> deps;
        std::vector<std::string> problems;
        m_GraphsResolving.push_back(path);
        ResolveAnimGraph(*resolved, [&](const std::string& f) {
            auto g = LoadAnimGraph(f);
            deps.emplace_back(f, g);
            return g;
        }, &problems);
        m_GraphsResolving.pop_back();
        for (const std::string& p : problems) ENGINE_WARN("AnimGraph {}: {}", path, p);
        CachedGraph& again = m_Graphs[path];             // (the map may have grown meanwhile)
        again.Data = resolved;
        again.Deps = std::move(deps);
        return resolved;
    }

    void ResourceLibrary::SetAnimGraph(const std::string& path, std::shared_ptr<const AnimGraph> graph) {
        CachedGraph& c = m_Graphs[path];
        c.Raw = std::move(graph); c.Data = nullptr; c.Deps.clear(); c.Stamp = {}; c.Live = true;
    }

    std::shared_ptr<const GameDatabase> ResourceLibrary::LoadDatabase() {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path file = fs::u8path(m_AssetDir + GameDatabase::kPath);
        const auto stamp = fs::last_write_time(file, ec);
        const std::vector<std::string> mods = Mounts::Copies(GameDatabase::kPath);   // DLC / mods: merged in by id
        if (ec && mods.empty()) {                        // no file: the editor's copy, else an empty database
            if (!m_Database) m_Database = std::make_shared<GameDatabase>();
            return m_Database;
        }
        if (m_Database && stamp == m_DatabaseStamp && m_DatabaseMounts == Mounts::Revision()) return m_Database;   // also the live copy
        m_DatabaseMounts = Mounts::Revision();
        std::string error;
        std::shared_ptr<GameDatabase> db;
        if (mods.empty()) db = GameDatabase::Load(file.string(), &error);
        else {
            nlohmann::json merged = nlohmann::json::object();
            auto read = [&](const fs::path& p) -> bool {
                std::ifstream in(p, std::ios::binary);
                if (!in) return false;
                try {
                    const nlohmann::json j = nlohmann::json::parse(in);
                    if (!j.is_object()) return false;
                    for (auto it = j.begin(); it != j.end(); ++it) {
                        if (!it.value().is_array() || !merged.contains(it.key()) || !merged[it.key()].is_array()) { merged[it.key()] = it.value(); continue; }
                        auto& list = merged[it.key()];          // arrays of records: by "id" (a mod's replaces, new ones added)
                        for (const auto& rec : it.value()) {
                            bool replaced = false;
                            if (rec.is_object() && rec.contains("id"))
                                for (auto& old : list) if (old.is_object() && old.value("id", nlohmann::json()) == rec["id"]) { old = rec; replaced = true; break; }
                            if (!replaced) list.push_back(rec);
                        }
                    }
                    return true;
                }
                catch (const std::exception& e) { error = p.string() + ": " + e.what(); return false; }
            };
            if (!ec) read(file);
            for (const std::string& m : mods) read(fs::u8path(m));
            auto d = std::make_shared<GameDatabase>();
            if (GameDatabase::FromJson(merged, *d, &error)) db = d;
        }
        if (!db) {
            ENGINE_WARN("Database {}: {}", GameDatabase::kPath, error);
            if (!m_Database) m_Database = std::make_shared<GameDatabase>();
        }
        else m_Database = db;
        m_DatabaseStamp = stamp;
        m_DatabaseLive = false;
        return m_Database;
    }

    void ResourceLibrary::SetDatabase(std::shared_ptr<const GameDatabase> db) {
        if (!db) return;
        m_Database = std::move(db);
        std::error_code ec;
        m_DatabaseStamp = std::filesystem::last_write_time(std::filesystem::u8path(m_AssetDir + GameDatabase::kPath), ec);
        m_DatabaseLive = true;
    }

    std::shared_ptr<const QuestBook> ResourceLibrary::LoadQuests() {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path file = fs::u8path(Mounts::File(m_AssetDir, QuestBook::kPath));
        const auto stamp = fs::last_write_time(file, ec);
        if (ec) {
            if (!m_Quests) m_Quests = std::make_shared<QuestBook>();
            return m_Quests;
        }
        if (m_Quests && stamp == m_QuestsStamp) return m_Quests;
        std::string error;
        auto book = QuestBook::Load(file.string(), &error);
        if (!book) {
            ENGINE_WARN("Quests {}: {}", QuestBook::kPath, error);
            if (!m_Quests) m_Quests = std::make_shared<QuestBook>();
        }
        else m_Quests = book;
        m_QuestsStamp = stamp;
        return m_Quests;
    }

    void ResourceLibrary::SetQuests(std::shared_ptr<const QuestBook> book) {
        if (!book) return;
        m_Quests = std::move(book);
        std::error_code ec;
        m_QuestsStamp = std::filesystem::last_write_time(std::filesystem::u8path(Mounts::File(m_AssetDir, QuestBook::kPath)), ec);
    }

    std::shared_ptr<const UIDocument> ResourceLibrary::LoadUIDocument(const std::string& path) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path file = fs::u8path(Mounts::File(m_AssetDir, path));
        const auto stamp = fs::last_write_time(file, ec);
        auto it = m_UIDocs.find(path);
        if (ec) {                                        // no file: the editor's copy (a new layout), else nothing
            if (it == m_UIDocs.end()) { ENGINE_WARN("UI {}: no such file", path); m_UIDocs[path] = { nullptr, {}, true }; return nullptr; }
            return it->second.Data;
        }
        if (it != m_UIDocs.end() && !it->second.Missing && it->second.Stamp == stamp) return it->second.Data;   // also the live copy
        std::string error;
        auto doc = UIDocument::Load(file.string(), &error);
        if (!doc) ENGINE_WARN("UI {}: {}", path, error);
        m_UIDocs[path] = { doc, stamp, false };
        return doc;
    }

    void ResourceLibrary::SetUIDocument(const std::string& path, std::shared_ptr<const UIDocument> doc) {
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(std::filesystem::u8path(Mounts::File(m_AssetDir, path)), ec);
        m_UIDocs[path] = { std::move(doc), stamp, false };   // until the file is written again
    }

    // A clip library: <model name>.clips.json beside the model, { "clips": [ "Animations/Walks.glb", ... ] } (paths
    // in Assets), adds those files' clips to it (Model::AddClipsFrom), in that order; the model's own come first.
    void ResourceLibrary::AddClipLibrary(Model& model, const std::string& path) {
        std::string libPath = Mounts::File(m_AssetDir, path);            // Models/Rig.glb -> Models/Rig.clips.json
        const size_t dot = libPath.find_last_of('.');
        if (dot != std::string::npos && libPath.find_first_of("/\\", dot) == std::string::npos) libPath.resize(dot);
        libPath += ".clips.json";
        const auto lib = std::filesystem::u8path(libPath);
        const std::string libName = libPath.substr(libPath.find_last_of("/\\") + 1);   // npos + 1 = 0
        std::error_code ec;
        if (!std::filesystem::exists(lib, ec)) return;
        nlohmann::json j;
        try {
            std::ifstream f(lib);
            f >> j;
        }
        catch (const std::exception& e) {
            ENGINE_ERROR("{}: can't read it ({})", libPath, e.what());
            return;
        }
        int files = 0, clips = 0;
        for (const auto& c : j.value("clips", nlohmann::json::array())) {
            // a file (retargeted by itself when made for another skeleton), or
            // { "file", "retarget": true, "map": { source bone: bone }, "prefix", "only": [clips], "fps" }
            if (c.is_object() && c.contains("file") && c["file"].is_string() && c.value("retarget", true)) {
                const std::string source = c["file"].get<std::string>();
                Model::RetargetOptions opt;
                if (auto m = c.find("map"); m != c.end() && m->is_object())
                    for (auto& [s, t] : m->items()) if (t.is_string()) opt.Map.emplace_back(s, t.get<std::string>());
                opt.Prefix = c.value("prefix", std::string());
                if (auto o = c.find("only"); o != c.end() && o->is_array())
                    for (const auto& name : *o) if (name.is_string()) opt.Only.push_back(name.get<std::string>());
                opt.Fps = c.value("fps", opt.Fps);
                std::string error;
                Model::RetargetReport report;
                const int n = model.RetargetClipsFrom(Mounts::File(m_AssetDir, source), opt, &error, &report);
                if (!error.empty()) ENGINE_ERROR("{}: {}: {}", libName, source, error);
                else {
                    files++; clips += n;
                    ENGINE_INFO("{}: retargeted {} clip(s) from {} ({} bone(s) matched, {} not driven, hip height x {:.2f})", libName, n,
                        source, report.Map.size(), report.Unmapped.size(), report.HeightRatio);
                }
                continue;
            }
            if (c.is_object() && c.contains("file") && c["file"].is_string()) {        // "retarget": false: by name only
                std::string error;
                const int n = model.AddClipsFrom(Mounts::File(m_AssetDir, c["file"].get<std::string>()), &error, false);
                if (!error.empty()) ENGINE_ERROR("{}: {}: {}", libName, c["file"].get<std::string>(), error);
                else { files++; clips += n; }
                continue;
            }
            if (!c.is_string()) continue;
            const std::string source = c.get<std::string>();
            std::string error;
            const int n = model.AddClipsFrom(Mounts::File(m_AssetDir, source), &error);
            if (!error.empty()) ENGINE_ERROR("{}: {}: {}", libName, source, error);
            else { files++; clips += n; }
        }
        ENGINE_INFO("{}: {} clip(s) from {} file(s) of {}", path, clips, files, libName);
    }

    std::shared_ptr<Model> ResourceLibrary::LoadModel(const std::string& path) {
        if (auto it = m_Models.find(path); it != m_Models.end()) return it->second;
        Splash::Status("Loading " + path);               // while the app starts (nothing otherwise)
        auto model = std::make_shared<Model>(Mounts::File(m_AssetDir, path));
        if (!model->IsValid()) model = nullptr;          // remembered too: don't retry every frame
        else {
            // A kit piece: its folder holds kit.json (see Model::NativeSize)
            std::error_code ec;
            const auto folder = std::filesystem::u8path(Mounts::File(m_AssetDir, path)).parent_path();
            model->NativeSize = std::filesystem::exists(folder / "kit.json", ec);
            model->SetCacheKey(DiskCache::FileKey(Mounts::File(m_AssetDir, path), path));   // for its generated levels and impostor (Library)
            if (model->IsSkinned()) {
                AddClipLibrary(*model, path);
                model->LoadBoneFits(Model::BoneFitFile(Mounts::File(m_AssetDir, path)));   // <model name>.bones.json
            }
        }
        return m_Models[path] = model;
    }

    std::shared_ptr<Model> ResourceLibrary::SimplifiedModel(const std::string& path, int percent) {
        auto model = LoadModel(path);
        if (!model || percent < 1 || percent > 99) return nullptr;
        const bool made = model->SimplifiedLevels().count(percent) != 0;
        auto level = model->Simplified(percent);
        if (!made) {
            if (level && level->SimplifiedFromCache())
                ENGINE_INFO("Read '{}' at {}% from Library/MeshCache: {} triangles in {:.1f} ms", path, percent, level->TriangleCount(), level->SimplifySeconds() * 1000.0);
            else if (level) ENGINE_INFO("Simplified '{}' to {}%: {} -> {} triangles in {:.1f} ms (deviation {:.2f}% of its size)", path, percent,
                model->TriangleCount(), level->TriangleCount(), level->SimplifySeconds() * 1000.0, level->SimplifyError() * 100.0);
            else ENGINE_WARN("Couldn't simplify '{}' (nothing to simplify)", path);
        }
        return level;
    }

    ResourceRegistry ResourceLibrary::Registry() {
        ResourceRegistry r;
        r.GeometryName = [this](const std::shared_ptr<Renderable>& g) -> std::string {
            if (!g) return "";
            if (g == m_Cube) return "cube";
            if (g == m_Plane) return "plane";
            if (g == m_Sphere) return "sphere";
            if (g == m_Capsule) return "capsule";
            if (g == m_Cylinder) return "cylinder";
            if (g == m_Cone) return "cone";
            if (g == m_Grid) return "grid";
            if (g == m_Model) return "model";
            for (const auto& [path, m] : m_Models) {
                if (!m) continue;
                if (g == m) return "model:" + path;
                for (uint32_t k = 1; k <= m->LodCount(); k++)      // a level of detail inside the file
                    if (g == m->Lod(k)) return "model:" + path + "#lod" + std::to_string(k);
                for (const auto& [percent, s] : m->SimplifiedLevels())   // a generated one
                    if (s && g == s) return "model:" + path + "#simplify" + std::to_string(percent);
            }
            return "";
        };
        r.FindGeometry = [this](const std::string& n) -> std::shared_ptr<Renderable> {
            if (n == "cube") return m_Cube;
            if (n == "plane") return m_Plane;
            if (n == "sphere") return Sphere();
            if (n == "capsule") return Capsule();
            if (n == "cylinder") return Cylinder();
            if (n == "cone") return Cone();
            if (n == "grid") return Grid();
            if (n == "model") return SampleModel();
            if (n.rfind("model:", 0) == 0) {
                // "model:<path>#lod<k>": level k of the levels of detail inside that file (Model::Lod)
                const size_t hash = n.rfind("#lod");
                if (hash != std::string::npos && hash + 4 < n.size() &&
                    std::all_of(n.begin() + (std::ptrdiff_t)hash + 4, n.end(), [](unsigned char c) { return std::isdigit(c); })) {
                    auto model = LoadModel(n.substr(6, hash - 6));
                    const uint32_t k = (uint32_t)std::stoul(n.substr(hash + 4));
                    if (!model || k < 1 || k > model->LodCount()) return nullptr;
                    return model->Lod(k);
                }
                // "model:<path>#simplify<percent>": a generated level of detail (Model::Simplified), made on first use
                const size_t simp = n.rfind("#simplify");
                if (simp != std::string::npos) return SimplifiedModel(n.substr(6, simp - 6), std::atoi(n.c_str() + simp + 9));
                return LoadModel(n.substr(6));
            }
            return nullptr;
        };
        r.TextureName = [this](const std::shared_ptr<Texture2D>& t) -> std::string {
            if (t && t == m_Checker) return "checker";
            for (const auto& [path, tex] : m_Textures) if (tex && t == tex) return "texture:" + path;
            for (const auto& [key, tex] : m_DataTextures) {      // linear maps from a file (not flipped or packed ones)
                if (!tex || t != tex) continue;
                if (key.find('|') == std::string::npos) return "normal:" + key;
                if (key.size() > 7 && key.compare(key.size() - 7, 7, "|normal") == 0 && key.find('|') == key.size() - 7)
                    return "normal:" + key.substr(0, key.size() - 7);   // loaded as a normal map (BC5)
            }
            return "";
        };
        r.FindTexture = [this](const std::string& n) -> std::shared_ptr<Texture2D> {
            if (n == "checker") return m_Checker;
            if (n.rfind("texture:", 0) == 0) return LoadTexture(n.substr(8));
            if (n.rfind("normal:", 0) == 0) return LoadDataTexture(n.substr(7), false, true);   // linear (normal maps for decals: BC5)
            return nullptr;
        };
        r.LoadTerrain = [this](const std::string& path) { return LoadTerrain(path); };
        r.LoadTerrainSurface = [this](const TerrainLayer& layer) { return LoadTerrainSurface(layer); };
        r.LoadAnimGraph = [this](const std::string& path) { return LoadAnimGraph(path); };
        r.LoadDatabase = [this]() { return LoadDatabase(); };
        r.ClearGenerated = [this]() { for (auto& [p, m] : m_Models) if (m) m->ForgetSimplified(); Impostors::Clear(); };
        r.LoadQuests = [this]() { return LoadQuests(); };
        r.LoadUIDocument = [this](const std::string& path) { return LoadUIDocument(path); };
        r.LoadMaterial = [this](const std::string& path) { return LoadMaterial(path); };
        r.SetMaterialFile = [this](const std::string& path, const nlohmann::json& j) { SetMaterialFile(path, j); };
        r.MaterialForLook = [this](const std::string& hint, const MaterialDesc& d) { return MaterialForLook(hint, d); };
        r.AssetDir = m_AssetDir;
        r.BuiltinModel = m_EngineDir + "Models/BoomBox.glb";
        r.LoadedAssets = [this]() {
            std::unordered_set<std::string> out;
            if (m_Model) out.insert(m_EngineDir + "Models/BoomBox.glb");
            for (const auto& [path, m] : m_Models) out.insert(Mounts::File(m_AssetDir, path));    // failed ones too: not retried
            for (const auto& [path, t] : m_Textures) if (t) out.insert(Mounts::File(m_AssetDir, path));
            for (const auto& [key, t] : m_DataTextures) if (t) out.insert(Mounts::File(m_AssetDir, key.substr(0, key.find('|'))));   // the file (not "|normal" etc.)
            return out;
        };
        return r;
    }

} // namespace Engine
