#include "Renderer/Model.h"
#include "RHI/Gfx.h"
#include "Core/Log.h"
#include "Runtime/AssetPrefetch.h"
#include "Renderer/MeshSimplify.h"
#include "Renderer/DiskCache.h"

#include <assimp/Importer.hpp>
#include <chrono>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <assimp/material.h>
#include <assimp/GltfMaterial.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <functional>
#include <map>
#include <unordered_map>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <glad/glad.h>

namespace fs = std::filesystem;

namespace Engine {

    namespace {
        // Model textures shared between models, by source (see loadTexture). Weak: a texture goes when its last model does.
        std::unordered_map<std::string, std::weak_ptr<Texture2D>>& SharedTextures() {
            static std::unordered_map<std::string, std::weak_ptr<Texture2D>> textures;
            return textures;
        }

        // Each glTF material's name and KHR_materials_specular specularFactor (1 when the extension is absent), in file
        // order. Reads the JSON of a .gltf, or the JSON chunk of a .glb. Empty if the file can't be read.
        // The JSON of a .gltf, or the JSON chunk of a .glb (discarded if the file can't be read)
        nlohmann::json ReadGltfJson(const std::string& path, bool binary) {
            std::ifstream f(path, std::ios::binary);
            if (!f) return nlohmann::json(nlohmann::json::value_t::discarded);
            std::string text;
            if (binary) {
                uint32_t header[5] = {};                   // magic, version, length, then chunk 0: length, type ("JSON")
                if (!f.read(reinterpret_cast<char*>(header), sizeof(header)) || header[0] != 0x46546C67u || header[4] != 0x4E4F534Au)
                    return nlohmann::json(nlohmann::json::value_t::discarded);
                text.resize(header[3]);
                if (!f.read(text.data(), (std::streamsize)text.size())) return nlohmann::json(nlohmann::json::value_t::discarded);
            }
            else text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            return nlohmann::json::parse(text, nullptr, false);
        }

        struct GltfSpecular { std::string Name; float Factor = 1.0f; };
        std::vector<GltfSpecular> ReadGltfSpecular(const nlohmann::json& j) {
            std::vector<GltfSpecular> out;
            if (j.is_discarded() || !j.contains("materials") || !j["materials"].is_array()) return out;
            for (const auto& m : j["materials"]) {
                GltfSpecular s;
                if (m.contains("name") && m["name"].is_string()) s.Name = m["name"].get<std::string>();
                if (m.contains("extensions") && m["extensions"].contains("KHR_materials_specular")) {
                    const auto& e = m["extensions"]["KHR_materials_specular"];
                    if (e.contains("specularFactor") && e["specularFactor"].is_number())
                        s.Factor = std::clamp(e["specularFactor"].get<float>(), 0.0f, 1.0f);
                }
                out.push_back(std::move(s));
            }
            return out;
        }
        // What the file's glTF COLOR_0 means, from its extras (Blender custom properties on the scene, object, mesh or
        // material are exported as "extras"; the Game Art Library puts them on the root node):
        //   "category" whose first path part is "architecture" (e.g. "Architecture/Castle_Stone"): a weathering tint
        //     that multiplies the base colour;
        //   a "wind" extra, or a category starting with "nature" or "vegetation" ("Nature/Trees"): wind weights
        //     (R main bend, G branch bend, B phase, A leaf flutter);
        //   anything else: ignored.
        // The first category found wins (asset, scenes, nodes, meshes, materials); two different ones get a warning.
        Model::VertexColorUse ClassifyVertexColors(const nlohmann::json& j, const std::string& path, std::string& category) {
            using Use = Model::VertexColorUse;
            category.clear();
            if (j.is_discarded() || !j.is_object()) return Use::Ignored;
            std::vector<std::string> found;
            bool wind = false;
            auto take = [&](const nlohmann::json& owner) {
                if (!owner.is_object() || !owner.contains("extras") || !owner["extras"].is_object()) return;
                const auto& e = owner["extras"];
                if (e.contains("wind")) wind = true;
                if (e.contains("category") && e["category"].is_string()) {
                    std::string c = e["category"].get<std::string>();
                    std::transform(c.begin(), c.end(), c.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
                    if (!c.empty()) found.push_back(c);
                }
            };
            if (j.contains("asset")) take(j["asset"]);
            for (const char* list : { "scenes", "nodes", "meshes", "materials" })
                if (j.contains(list) && j[list].is_array()) for (const auto& x : j[list]) take(x);
            if (!found.empty()) {
                category = found.front();
                for (const auto& c : found)
                    if (c != category) {
                        ENGINE_WARN("Model '{}' names more than one category ('{}', '{}'): using '{}'", path, category, c, category);
                        break;
                    }
            }
            const std::string top = category.substr(0, category.find_first_of("/\\"));
            if (top == "architecture") return Use::Tint;
            if (wind || top == "nature" || top == "vegetation") return Use::Wind;
            return Use::Ignored;
        }

        // A vertex's COLOR_0 into Vertex::Color (architecture tint) or Vertex::Wind (vegetation), or neither
        template <class V>
        void ReadVertexColor(V& vert, const aiMesh* m, unsigned v, Model::VertexColorUse use) {
            if (use == Model::VertexColorUse::Ignored || !m->HasVertexColors(0)) return;
            const aiColor4D& c = m->mColors[0][v];
            if (use == Model::VertexColorUse::Tint) vert.Color = PackVertexColor(c.r, c.g, c.b, c.a);
            else vert.Wind = PackVertexWind(c.r, c.g, c.b, c.a);
        }


        // ---- levels of detail and collision meshes inside one file
        // A node is a level of detail when its name ends in _LOD<n> (any case: Blender, Unreal, Unity exports) or its
        // glTF extras have "lod": n; a collision mesh when its extras have "collision", or its name starts with
        // UCX_ / UBX_ / UCP_ / USP_ (Unreal) or ends in _COL / _collision / _collider. Children inherit their parent's tag.
        struct NodeTag {
            int Lod = -1;                  // -1: not a level (drawn at every level)
            bool Collision = false;
            float Distance = 0.0f;         // extras "lod_distance" (metres, file units), 0 = none
        };

        std::string Lower(std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            return s;
        }

        NodeTag TagFromName(const std::string& name) {
            NodeTag t;
            const std::string n = Lower(name);
            for (const char* p : { "ucx_", "ubx_", "ucp_", "usp_" }) if (n.rfind(p, 0) == 0) t.Collision = true;
            for (const char* s : { "_col", "_collision", "_collider" }) {
                const size_t len = std::char_traits<char>::length(s);
                if (n.size() >= len && n.compare(n.size() - len, len, s) == 0) t.Collision = true;
            }
            // _lod<digits> at the end (assimp may add "-<n>" for extra primitives on mesh names, not on nodes)
            const size_t at = n.rfind("_lod");
            if (at != std::string::npos && at + 4 < n.size() &&
                std::all_of(n.begin() + (std::ptrdiff_t)at + 4, n.end(), [](unsigned char c) { return std::isdigit(c); }))
                t.Lod = std::stoi(n.substr(at + 4));
            return t;
        }

        // glTF node extras by node name (assimp keeps glTF node names)
        std::unordered_map<std::string, nlohmann::json> ReadGltfNodeExtras(const nlohmann::json& j) {
            std::unordered_map<std::string, nlohmann::json> out;
            if (j.is_discarded() || !j.contains("nodes") || !j["nodes"].is_array()) return out;
            for (const auto& n : j["nodes"])
                if (n.contains("name") && n["name"].is_string() && n.contains("extras") && n["extras"].is_object())
                    out[n["name"].get<std::string>()] = n["extras"];
            return out;
        }

        glm::mat4 AiToGlm(const aiMatrix4x4& m) {      // assimp is row-major
            return glm::transpose(glm::mat4(m.a1, m.a2, m.a3, m.a4, m.b1, m.b2, m.b3, m.b4,
                m.c1, m.c2, m.c3, m.c4, m.d1, m.d2, m.d3, m.d4));
        }

        // Every mesh reference in the node tree, with its node's model-space transform and tag. True if any node is
        // tagged (then the model is flattened by hand, keeping the levels apart; else PreTransformVertices as always).
        struct TaggedMesh { unsigned Mesh = 0; glm::mat4 World{ 1.0f }; int Lod = -1; bool Collision = false; float Distance = 0.0f; };
        bool DescribeNodes(const aiScene* scene, const std::unordered_map<std::string, nlohmann::json>& extras, std::vector<TaggedMesh>& out) {
        bool tagged = false;
        std::function<void(const aiNode*, const glm::mat4&, NodeTag)> walk = [&](const aiNode* node, const glm::mat4& parent, NodeTag tag) {
            const glm::mat4 world = parent * AiToGlm(node->mTransformation);
            const NodeTag own = TagFromName(node->mName.C_Str());
            if (own.Lod >= 0) tag.Lod = own.Lod;
            tag.Collision = tag.Collision || own.Collision;
            if (auto it = extras.find(node->mName.C_Str()); it != extras.end()) {
                const auto& e = it->second;
                if (e.contains("lod") && e["lod"].is_number_integer()) tag.Lod = e["lod"].get<int>();
                if (e.contains("collision")) tag.Collision = true;
                if (e.contains("lod_distance") && e["lod_distance"].is_number()) tag.Distance = e["lod_distance"].get<float>();
            }
            tagged = tagged || tag.Lod >= 0 || tag.Collision;
            for (unsigned i = 0; i < node->mNumMeshes; i++)
                out.push_back({ node->mMeshes[i], world, tag.Lod, tag.Collision, tag.Distance });
            for (unsigned c = 0; c < node->mNumChildren; c++) walk(node->mChildren[c], world, tag);
        };
        if (scene->mRootNode) walk(scene->mRootNode, glm::mat4(1.0f), NodeTag{});
        return tagged;
        }
    }

    void Model::FlattenImport(Assimp::Importer& importer, const std::string& path) {
        const aiScene* scene = importer.GetScene();
        if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || scene->mNumMeshes == 0) return;
        for (unsigned i = 0; i < scene->mNumMeshes; i++)          // bones or blend shapes: the node tree is kept
            if (scene->mMeshes[i]->HasBones() || scene->mMeshes[i]->mNumAnimMeshes > 0) return;
        std::string ext = fs::path(path).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        const bool gltfFile = ext == ".gltf" || ext == ".glb";
        const nlohmann::json gltf = gltfFile ? ReadGltfJson(path, ext == ".glb") : nlohmann::json(nlohmann::json::value_t::discarded);
        std::vector<TaggedMesh> tagged;
        if (DescribeNodes(scene, ReadGltfNodeExtras(gltf), tagged)) return;
        if (importer.ApplyPostProcessing(aiProcess_PreTransformVertices)) importer.SetPropertyInteger("MDB_FLATTENED", 1);
    }

    Model::Model(const std::string& path) {
        struct Timer {               // Model::LoadSeconds (nested constructors counted once)
            std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
            Timer() { s_LoadDepth++; }
            ~Timer() { if (--s_LoadDepth == 0) s_LoadSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
        } timer;
        // Read without flattening first: a model with bones keeps its node tree for animation.
        // Anything else is flattened afterwards (PreTransformVertices), as before.
        // A level load may have imported it already on a worker thread (Runtime/AssetPrefetch), with the same flags
        std::unique_ptr<Assimp::Importer> prefetched = AssetPrefetch::TakeModel(path);
        Assimp::Importer own;
        Assimp::Importer& importer = prefetched ? *prefetched : own;
        const aiScene* scene = prefetched ? importer.GetScene() : importer.ReadFile(path, AssetPrefetch::ModelImportFlags());

        if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || scene->mNumMeshes == 0) {
            ENGINE_ERROR("Failed to load model '{}': {}", path, importer.GetErrorString());
            return;
        }
        const fs::path baseDir = fs::path(path).parent_path();
        std::string ext = fs::path(path).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        // glTF stores colors in linear space. Our Material.Color is sRGB-style, so convert.
        const bool linearColors = (ext == ".gltf" || ext == ".glb");
        const nlohmann::json gltf = linearColors ? ReadGltfJson(path, ext == ".glb") : nlohmann::json(nlohmann::json::value_t::discarded);
        std::string category;
        VertexColorUse colors = ClassifyVertexColors(gltf, path, category);
        {
            bool any = false;
            for (unsigned i = 0; i < scene->mNumMeshes; i++) any = any || scene->mMeshes[i]->HasVertexColors(0);
            if (!any) colors = VertexColorUse::Ignored;
            else if (colors == VertexColorUse::Tint) ENGINE_INFO("Model '{}' ({}): COLOR_0 tints the base colour", path, category);
            else if (colors == VertexColorUse::Wind) ENGINE_INFO("Model '{}' ({}): COLOR_0 is wind data", path, category.empty() ? "wind" : category);
            m_VertexWind = colors == VertexColorUse::Wind;
        }

        bool skinned = false;
        for (unsigned i = 0; i < scene->mNumMeshes; i++)          // (blend shapes need the unflattened path too)
            skinned = skinned || scene->mMeshes[i]->HasBones() || scene->mMeshes[i]->mNumAnimMeshes > 0;
        // Levels of detail / collision meshes in the file: flattened by hand below, so the levels stay apart
        // (PreTransformVertices joins every mesh of one material into one, levels included)
        std::vector<TaggedMesh> tagged;
        const bool hasTags = !skinned && DescribeNodes(scene, ReadGltfNodeExtras(gltf), tagged);
        if (!skinned && !hasTags && importer.GetPropertyInteger("MDB_FLATTENED", 0) == 0)   // (done already by FlattenImport)
            scene = importer.ApplyPostProcessing(aiProcess_PreTransformVertices);
        if (!scene) {
            ENGINE_ERROR("Failed to load model '{}': {}", path, importer.GetErrorString());
            return;
        }

        std::unordered_map<std::string, std::shared_ptr<Texture2D>> cache;
        auto loadTexture = [&](const aiString& texPath, bool srgb, bool normalMap = false) -> std::shared_ptr<Texture2D> {
            const std::string file = texPath.C_Str();
            const std::string use = normalMap ? "|normal" : srgb ? "|srgb" : "|linear";   // same file, different decode / compression
            const std::string key = file + use;
            auto it = cache.find(key);
            if (it != cache.end()) return it->second;

            // Shared across models: the same file, or the same embedded image bytes, is one GPU texture
            // (every piece of a kit carries the same textures)
            auto shared = [&use](const std::string& id, auto create) -> std::shared_ptr<Texture2D> {
                auto& slot = SharedTextures()[id + use];
                if (auto t = slot.lock()) return t;
                auto t = create();
                slot = t;
                return t;
                };
            std::shared_ptr<Texture2D> tex;
            if (const aiTexture* emb = scene->GetEmbeddedTexture(file.c_str())) {
                if (emb->mHeight == 0) {
                    const std::string_view bytes(reinterpret_cast<const char*>(emb->pcData), emb->mWidth);
                    tex = shared("mem:" + std::to_string(std::hash<std::string_view>{}(bytes)) + ":" + std::to_string(bytes.size()), [&] {
                        return Texture2D::FromMemory(reinterpret_cast<const uint8_t*>(emb->pcData), emb->mWidth, srgb, true, normalMap);
                        });
                }
                else
                    ENGINE_WARN("Raw embedded texture '{}' is not supported", file);
            }
            else {
                std::string rel = file;
                std::replace(rel.begin(), rel.end(), '\\', '/');
                fs::path p = baseDir / rel;
                if (!fs::exists(p)) p = baseDir / fs::path(rel).filename();
                if (fs::exists(p)) {
                    std::error_code ec;
                    const long long stamp = (long long)fs::last_write_time(p, ec).time_since_epoch().count();     // an edited file loads again
                    tex = shared("file:" + fs::weakly_canonical(p, ec).string() + ":" + std::to_string(stamp), [&] {
                        return std::make_shared<Texture2D>(p.string(), srgb, true, normalMap);
                        });
                }
                else ENGINE_WARN("Texture not found for model '{}': {}", path, file);
            }
            cache[key] = tex;
            return tex;
            };

        // glTF KHR_materials_specular, read from the file: assimp drops specularFactor 0 (its importer treats a zero
        // factor with the default colour as "not set"), and 0 is exactly what Blender's Specular IOR Level 0 exports
        const auto gltfSpecular = ReadGltfSpecular(gltf);

        // ---- materials
        for (unsigned i = 0; i < scene->mNumMaterials; i++) {
            const aiMaterial* am = scene->mMaterials[i];
            Material m;

            aiString name;
            if (am->Get(AI_MATKEY_NAME, name) == AI_SUCCESS) m.Name = name.C_Str();
            // assimp keeps glTF's material order (plus a default material at the end): match by index, check the name
            if (i < gltfSpecular.size() && (gltfSpecular[i].Name.empty() || gltfSpecular[i].Name == m.Name))
                m.Specular = gltfSpecular[i].Factor;
            else
                for (const auto& g : gltfSpecular) if (!g.Name.empty() && g.Name == m.Name) { m.Specular = g.Factor; break; }

            aiColor4D c;
            if (am->Get(AI_MATKEY_BASE_COLOR, c) == AI_SUCCESS ||
                am->Get(AI_MATKEY_COLOR_DIFFUSE, c) == AI_SUCCESS) {
                m.Color = glm::vec3(c.r, c.g, c.b);
                if (linearColors) m.Color = glm::pow(m.Color, glm::vec3(1.0f / 2.2f));
                m.Alpha = std::clamp(c.a, 0.0f, 1.0f);
            }

            // Transparency: glTF says how alpha is meant (alphaMode); other formats only have an opacity
            aiString alphaMode;
            if (am->Get(AI_MATKEY_GLTF_ALPHAMODE, alphaMode) == AI_SUCCESS) {
                const std::string mode = alphaMode.C_Str();
                m.Mode = mode == "BLEND" ? AlphaMode::Blend : mode == "MASK" ? AlphaMode::Cutout : AlphaMode::Opaque;
                float cutoff;
                if (am->Get(AI_MATKEY_GLTF_ALPHACUTOFF, cutoff) == AI_SUCCESS) m.AlphaCutoff = cutoff;
            }
            else {
                float opacity;
                if (am->Get(AI_MATKEY_OPACITY, opacity) == AI_SUCCESS && opacity < 0.999f && opacity > 0.0f) m.Alpha = opacity;
                if (m.Alpha < 0.999f) m.Mode = AlphaMode::Blend;
            }

            int twoSided = 0;                       // glTF doubleSided (FBX / OBJ exporters set it too, sometimes)
            if (am->Get(AI_MATKEY_TWOSIDED, twoSided) == AI_SUCCESS) m.DoubleSided = twoSided != 0;

            aiString tp;
            if (am->GetTexture(aiTextureType_BASE_COLOR, 0, &tp) == AI_SUCCESS ||
                am->GetTexture(aiTextureType_DIFFUSE, 0, &tp) == AI_SUCCESS)
                m.Albedo = loadTexture(tp, true);

            if (am->GetTexture(aiTextureType_NORMALS, 0, &tp) == AI_SUCCESS)
                m.Normal = loadTexture(tp, false, true);   // BC5

            // Only the glTF layout (G = roughness, B = metallic) is understood
            if (linearColors &&
                (am->GetTexture(aiTextureType_UNKNOWN, 0, &tp) == AI_SUCCESS ||
                    am->GetTexture(aiTextureType_METALNESS, 0, &tp) == AI_SUCCESS))
                m.MetalRough = loadTexture(tp, false);

            if (am->GetTexture(aiTextureType_EMISSIVE, 0, &tp) == AI_SUCCESS)
                m.Emissive = loadTexture(tp, true);

            // Factors. OBJ files have no PBR values, so convert the old shininess to a roughness.
            m.Metallic = 0.0f;
            m.Roughness = 0.6f;
            float f;
            if (am->Get(AI_MATKEY_METALLIC_FACTOR, f) == AI_SUCCESS) m.Metallic = f;
            if (am->Get(AI_MATKEY_ROUGHNESS_FACTOR, f) == AI_SUCCESS)
                m.Roughness = f;
            else if (am->Get(AI_MATKEY_SHININESS, f) == AI_SUCCESS)
                m.Roughness = std::clamp(std::sqrt(2.0f / (f + 2.0f)), 0.05f, 1.0f);

            aiColor3D em;
            if (am->Get(AI_MATKEY_COLOR_EMISSIVE, em) == AI_SUCCESS)
                m.EmissiveColor = glm::vec3(em.r, em.g, em.b);

            m_Materials.push_back(std::move(m));
        }
        if (m_Materials.empty()) m_Materials.emplace_back();   // always at least one

        if (skinned) {
            LoadSkinned(scene, colors);
            ENGINE_INFO("Loaded animated model '{}': {} submesh(es), {} bone(s), {} animation(s)", path,
                m_Submeshes.size(), m_Bones.size(), m_Clips.size());
            return;
        }

        if (hasTags) {
            // Levels: the distinct LOD numbers in order, level 0 = the lowest. Untagged meshes are drawn at every level;
            // collision meshes at none (they are the collision geometry). Each level joins its meshes per material.
            std::vector<int> levels;
            for (const auto& t : tagged)
                if (t.Lod >= 0 && !t.Collision && std::find(levels.begin(), levels.end(), t.Lod) == levels.end()) levels.push_back(t.Lod);
            std::sort(levels.begin(), levels.end());
            if (levels.empty()) levels.push_back(-1);
            struct Group { std::vector<Vertex> V; std::vector<uint32_t> I; };
            std::vector<std::map<uint32_t, Group>> groups(levels.size());
            std::vector<float> hints(levels.size(), 0.0f);

            auto append = [colors](std::vector<Vertex>& V, std::vector<uint32_t>& I, const aiMesh* m, const glm::mat4& world) {
                const glm::mat3 normalMatrix = glm::transpose(glm::inverse(glm::mat3(world)));
                const bool mirrored = glm::determinant(glm::mat3(world)) < 0.0f;   // keep faces outward
                const uint32_t base = (uint32_t)V.size();
                for (unsigned v = 0; v < m->mNumVertices; v++) {
                    Vertex vert;
                    vert.Position = glm::vec3(world * glm::vec4(m->mVertices[v].x, m->mVertices[v].y, m->mVertices[v].z, 1.0f));
                    if (m->HasNormals()) {
                        const glm::vec3 n = normalMatrix * glm::vec3(m->mNormals[v].x, m->mNormals[v].y, m->mNormals[v].z);
                        const float len = glm::length(n);
                        vert.Normal = len > 0.0f ? n / len : glm::vec3(0.0f, 1.0f, 0.0f);
                    }
                    if (m->HasTextureCoords(0)) vert.TexCoord = glm::vec2(m->mTextureCoords[0][v].x, m->mTextureCoords[0][v].y);
                    ReadVertexColor(vert, m, v, colors);
                    V.push_back(vert);
                }
                for (unsigned f = 0; f < m->mNumFaces; f++) {
                    const aiFace& face = m->mFaces[f];
                    if (face.mNumIndices != 3) continue;   // skip stray lines/points
                    I.push_back(base + face.mIndices[0]);
                    I.push_back(base + face.mIndices[mirrored ? 2 : 1]);
                    I.push_back(base + face.mIndices[mirrored ? 1 : 2]);
                }
            };

            for (const auto& t : tagged) {
                const aiMesh* m = scene->mMeshes[t.Mesh];
                if (t.Collision) {
                    std::vector<Vertex> V;
                    std::vector<uint32_t> I;
                    append(V, I, m, t.World);
                    const uint32_t base = (uint32_t)m_CollisionPositions.size();
                    for (const Vertex& v : V) m_CollisionPositions.push_back(v.Position);
                    for (uint32_t i : I) m_CollisionIndices.push_back(base + i);
                    continue;
                }
                const uint32_t material = std::min<uint32_t>(m->mMaterialIndex, (uint32_t)m_Materials.size() - 1);
                for (size_t k = 0; k < levels.size(); k++) {
                    if (t.Lod >= 0 && t.Lod != levels[k]) continue;
                    Group& g = groups[k][material];
                    append(g.V, g.I, m, t.World);
                    if (t.Lod >= 0 && t.Distance > 0.0f) hints[k] = t.Distance;
                }
            }

            auto fill = [](Model& target, std::map<uint32_t, Group>& gs) {
                glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
                for (auto& [material, g] : gs) {
                    if (g.V.empty() || g.I.empty()) continue;
                    for (const Vertex& v : g.V) { mn = glm::min(mn, v.Position); mx = glm::max(mx, v.Position); }
                    Submesh sub;
                    sub.Geometry = std::make_unique<Mesh>(g.V, g.I);
                    sub.MaterialIndex = material;
                    target.m_Submeshes.push_back(std::move(sub));
                }
                if (!target.m_Submeshes.empty()) { target.m_Min = mn; target.m_Max = mx; }
            };
            fill(*this, groups[0]);
            for (size_t k = 1; k < levels.size(); k++) {
                std::shared_ptr<Model> level(new Model());
                level->m_Materials = m_Materials;           // textures are shared pointers: no copies on the GPU
                level->m_VertexWind = m_VertexWind;         // the same vertex data at every level
                fill(*level, groups[k]);
                if (level->m_Submeshes.empty()) continue;
                level->m_CollisionPositions = m_CollisionPositions;
                level->m_CollisionIndices = m_CollisionIndices;
                m_Lods.push_back(std::move(level));
                m_LodDistances.push_back(hints[k]);
            }
            if (m_Submeshes.empty() && !m_Lods.empty()) {   // only coarser levels had meshes: the first becomes the main one
                m_Submeshes = std::move(m_Lods.front()->m_Submeshes);
                m_Min = m_Lods.front()->m_Min; m_Max = m_Lods.front()->m_Max;
                m_Lods.erase(m_Lods.begin());
                m_LodDistances.erase(m_LodDistances.begin());
            }
            ENGINE_INFO("Loaded model '{}': {} submesh(es), {} material(s), {} level(s) of detail{}", path, m_Submeshes.size(),
                m_Materials.size(), m_Lods.size() + 1, m_CollisionIndices.empty() ? "" : ", a collision mesh");
            return;
        }

        // ---- meshes
        glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);

        for (unsigned i = 0; i < scene->mNumMeshes; i++) {
            const aiMesh* m = scene->mMeshes[i];

            std::vector<Vertex> vertices;
            vertices.reserve(m->mNumVertices);
            for (unsigned v = 0; v < m->mNumVertices; v++) {
                Vertex vert;
                vert.Position = glm::vec3(m->mVertices[v].x, m->mVertices[v].y, m->mVertices[v].z);
                if (m->HasNormals())
                    vert.Normal = glm::vec3(m->mNormals[v].x, m->mNormals[v].y, m->mNormals[v].z);
                if (m->HasTextureCoords(0))
                    vert.TexCoord = glm::vec2(m->mTextureCoords[0][v].x, m->mTextureCoords[0][v].y);
                ReadVertexColor(vert, m, v, colors);
                mn = glm::min(mn, vert.Position);
                mx = glm::max(mx, vert.Position);
                vertices.push_back(vert);
            }

            std::vector<uint32_t> indices;
            indices.reserve(m->mNumFaces * 3);
            for (unsigned f = 0; f < m->mNumFaces; f++) {
                const aiFace& face = m->mFaces[f];
                if (face.mNumIndices != 3) continue;   // skip stray lines/points
                indices.push_back(face.mIndices[0]);
                indices.push_back(face.mIndices[1]);
                indices.push_back(face.mIndices[2]);
            }

            if (vertices.empty() || indices.empty()) continue;

            Submesh sub;
            sub.Geometry = std::make_unique<Mesh>(vertices, indices);
            sub.MaterialIndex = std::min<uint32_t>(m->mMaterialIndex, (uint32_t)m_Materials.size() - 1);
            m_Submeshes.push_back(std::move(sub));
        }

        m_Min = mn;
        m_Max = mx;
        ENGINE_INFO("Loaded model '{}': {} submesh(es), {} material(s)", path, m_Submeshes.size(), m_Materials.size());
    }

    void Model::Draw() const {
        for (const auto& s : m_Submeshes) s.Geometry->Draw();
    }

    void Model::DrawInstanced(uint32_t count) const {
        for (const auto& s : m_Submeshes) s.Geometry->DrawInstanced(count);
    }

    bool Model::GetPartVertices(int32_t part, std::vector<Vertex>& vertices, std::vector<uint32_t>& indices) const {
        if (IsSkinned()) return false;
        if (part >= 0) return part < (int32_t)m_Submeshes.size() && m_Submeshes[part].Geometry->GetPartVertices(-1, vertices, indices);
        bool ok = !m_Submeshes.empty();
        for (const auto& s : m_Submeshes) ok = s.Geometry->GetPartVertices(-1, vertices, indices) && ok;
        return ok;
    }

    bool Model::GetIndexedDraw(int32_t part, IndexedDraw& out) const {
        if (part < 0) { if (m_Submeshes.size() != 1) return false; part = 0; }
        return part < (int32_t)m_Submeshes.size() && m_Submeshes[(size_t)part].Geometry->GetIndexedDraw(-1, out);
    }

    void Model::DrawSubmeshInstanced(uint32_t i, uint32_t count) const {
        if (i < m_Submeshes.size()) m_Submeshes[i].Geometry->DrawInstanced(count);
    }

    void Model::DrawSubmesh(uint32_t i) const {
        if (i < m_Submeshes.size()) m_Submeshes[i].Geometry->Draw();
    }

    const Material* Model::GetSubmeshMaterial(uint32_t i) const {
        return i < m_Submeshes.size() ? &m_Materials[m_Submeshes[i].MaterialIndex] : nullptr;
    }

    bool Model::HasTexturedMaterials() const {
        for (const auto& m : m_Materials)
            if (m.Albedo) return true;
        return false;
    }

    // ---------------------------------------------------------------- skeletal animation
    namespace {
        glm::mat4 ToGlm(const aiMatrix4x4& m) {       // assimp is row-major
            return glm::transpose(glm::mat4(m.a1, m.a2, m.a3, m.a4, m.b1, m.b2, m.b3, m.b4,
                m.c1, m.c2, m.c3, m.c4, m.d1, m.d2, m.d3, m.d4));
        }

        Model::NodePose ToPose(const glm::mat4& m) {
            Model::NodePose p;
            p.T = glm::vec3(m[3]);
            p.S = glm::vec3(glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])));
            const glm::vec3 s = glm::max(p.S, glm::vec3(1e-8f));
            p.R = glm::normalize(glm::quat_cast(glm::mat3(glm::vec3(m[0]) / s.x, glm::vec3(m[1]) / s.y, glm::vec3(m[2]) / s.z)));
            return p;
        }

        glm::mat4 ToMatrix(const Model::NodePose& p) {
            return glm::translate(glm::mat4(1.0f), p.T) * glm::mat4_cast(p.R) * glm::scale(glm::mat4(1.0f), p.S);
        }

        // Linear search is fine: clips have tens of keys per channel
        template<typename T, typename Lerp>
        T SampleKeys(const std::vector<std::pair<float, T>>& keys, float t, const T& fallback, Lerp lerp) {
            if (keys.empty()) return fallback;
            if (t <= keys.front().first) return keys.front().second;
            if (t >= keys.back().first) return keys.back().second;
            for (size_t i = 0; i + 1 < keys.size(); i++) {
                if (t < keys[i + 1].first) {
                    const float span = keys[i + 1].first - keys[i].first;
                    const float a = span > 0.0f ? (t - keys[i].first) / span : 0.0f;
                    return lerp(keys[i].second, keys[i + 1].second, a);
                }
            }
            return keys.back().second;
        }
    }

    void Model::LoadSkinned(const aiScene* scene, VertexColorUse colors) {
        // ---- the node tree, parents before children
        std::unordered_map<std::string, int> nodeIndex;
        std::vector<std::pair<const aiNode*, int>> stack{ { scene->mRootNode, -1 } };
        std::vector<std::pair<const aiNode*, int>> meshNodes;    // (node, its index) for rigid meshes
        while (!stack.empty()) {
            auto [node, parent] = stack.back();
            stack.pop_back();
            const int idx = (int)m_Nodes.size();
            m_Nodes.push_back({ node->mName.C_Str(), parent, ToPose(ToGlm(node->mTransformation)) });
            nodeIndex.emplace(node->mName.C_Str(), idx);
            if (node->mNumMeshes > 0) meshNodes.emplace_back(node, idx);
            for (int c = (int)node->mNumChildren - 1; c >= 0; c--) stack.emplace_back(node->mChildren[c], idx);
        }

        // Bones are skeleton nodes with an offset matrix; the same node is one bone for every mesh
        std::unordered_map<int, int> boneOfNode;
        auto boneFor = [&](int node, const glm::mat4& offset) {
            if (auto it = boneOfNode.find(node); it != boneOfNode.end()) return it->second;
            const int b = (int)m_Bones.size();
            m_Bones.push_back({ node, offset });
            boneOfNode[node] = b;
            return b;
        };

        // ---- vertices (kept until the rest pose is known, for bounds and colliders)
        using Pending = PendingSkinned;
        std::vector<Pending> pending;
        for (unsigned i = 0; i < scene->mNumMeshes; i++) {
            const aiMesh* m = scene->mMeshes[i];
            Pending p;
            p.Material = std::min<uint32_t>(m->mMaterialIndex, (uint32_t)m_Materials.size() - 1);
            p.Vertices.resize(m->mNumVertices);
            for (unsigned v = 0; v < m->mNumVertices; v++) {
                SkinnedVertex& sv = p.Vertices[v];
                sv.Position = glm::vec3(m->mVertices[v].x, m->mVertices[v].y, m->mVertices[v].z);
                if (m->HasNormals()) sv.Normal = glm::vec3(m->mNormals[v].x, m->mNormals[v].y, m->mNormals[v].z);
                if (m->HasTextureCoords(0)) sv.TexCoord = glm::vec2(m->mTextureCoords[0][v].x, m->mTextureCoords[0][v].y);
                ReadVertexColor(sv, m, v, colors);
            }
            if (m->HasBones()) {
                for (unsigned bi = 0; bi < m->mNumBones; bi++) {
                    const aiBone* bone = m->mBones[bi];
                    auto it = nodeIndex.find(bone->mName.C_Str());
                    if (it == nodeIndex.end()) continue;
                    const int b = boneFor(it->second, ToGlm(bone->mOffsetMatrix));
                    for (unsigned w = 0; w < bone->mNumWeights; w++) {
                        SkinnedVertex& sv = p.Vertices[bone->mWeights[w].mVertexId];
                        for (int k = 0; k < 4; k++)                     // the first free slot
                            if (sv.Weights[k] == 0.0f) { sv.Bones[k] = b; sv.Weights[k] = bone->mWeights[w].mWeight; break; }
                    }
                }
            }
            else {
                // A rigid part of an animated model: it follows the node that holds it
                int node = 0;
                for (auto& [n, idx] : meshNodes)
                    for (unsigned k = 0; k < n->mNumMeshes; k++) if (n->mMeshes[k] == i) node = idx;
                const int b = boneFor(node, glm::mat4(1.0f));
                for (auto& sv : p.Vertices) { sv.Bones = glm::ivec4(b, 0, 0, 0); sv.Weights = glm::vec4(1, 0, 0, 0); }
            }
            for (auto& sv : p.Vertices) {                              // weights sum to 1
                const float sum = sv.Weights.x + sv.Weights.y + sv.Weights.z + sv.Weights.w;
                if (sum > 0.0f) sv.Weights /= sum;
                else { sv.Bones = glm::ivec4(0); sv.Weights = glm::vec4(1, 0, 0, 0); }
            }
            for (unsigned f = 0; f < m->mNumFaces; f++) {
                const aiFace& face = m->mFaces[f];
                if (face.mNumIndices != 3) continue;
                p.Indices.insert(p.Indices.end(), { face.mIndices[0], face.mIndices[1], face.mIndices[2] });
            }
            // Blend shapes: assimp gives each target's whole vertices (glTF: base + delta); keep the deltas
            for (unsigned k = 0; k < m->mNumAnimMeshes; k++) {
                const aiAnimMesh* am = m->mAnimMeshes[k];
                if (!am || am->mNumVertices != m->mNumVertices) continue;
                std::string name = am->mName.C_Str();
                if (name.empty()) name = "Shape " + std::to_string(k);
                std::vector<glm::vec4> d(2 * (size_t)m->mNumVertices, glm::vec4(0.0f));
                bool any = false;
                for (unsigned v = 0; v < m->mNumVertices; v++) {
                    if (am->mVertices) {
                        const aiVector3D q = am->mVertices[v] - m->mVertices[v];
                        d[2 * v] = glm::vec4(q.x, q.y, q.z, 0.0f);
                        any = any || q.SquareLength() > 0.0f;
                    }
                    if (am->mNormals && m->HasNormals()) {
                        const aiVector3D q = am->mNormals[v] - m->mNormals[v];
                        d[2 * v + 1] = glm::vec4(q.x, q.y, q.z, 0.0f);
                    }
                }
                (void)any;                                     // (a target that moves nothing is kept: its name is used)
                p.Morphs.emplace_back(MorphTarget(name, am->mWeight), std::move(d));
            }
            if (!p.Vertices.empty() && !p.Indices.empty()) pending.push_back(std::move(p));
        }
        // Morph channels name nodes: each node's targets, in its first morphed mesh's order
        for (auto& [n, idx] : meshNodes)
            for (unsigned k = 0; k < n->mNumMeshes; k++) {
                const aiMesh* m = scene->mMeshes[n->mMeshes[k]];
                if (m->mNumAnimMeshes == 0) continue;
                std::vector<int> targets;
                for (unsigned t = 0; t < m->mNumAnimMeshes; t++) {
                    std::string name = m->mAnimMeshes[t] ? m->mAnimMeshes[t]->mName.C_Str() : "";
                    if (name.empty()) name = "Shape " + std::to_string(t);
                    targets.push_back(FindMorph(name));
                }
                m_MorphNodes.emplace(n->mName.C_Str(), std::move(targets));
                break;
            }

        // ---- animation clips
        AppendClips(scene, [&](const char* name) { auto it = nodeIndex.find(name); return it == nodeIndex.end() ? -1 : it->second; }, false);

        FinishSkinned(pending);
    }

    // The clips of `scene` (times in seconds), their channels matched to this model's nodes by `nodeOf` (-1: no such
    // node: dropped). skipExisting: a clip named like one already here is left out. Returns the number added.
    int Model::AppendClips(const aiScene* scene, const std::function<int(const char*)>& nodeOf, bool skipExisting,
                           int* dropped) {
        int added = 0;
        for (unsigned a = 0; a < scene->mNumAnimations; a++) {
            const aiAnimation* anim = scene->mAnimations[a];
            std::string name = anim->mName.C_Str();
            if (name.empty()) name = "Animation " + std::to_string(m_Clips.size());
            if (skipExisting && FindAnimation(name) >= 0) continue;
            const double tps = anim->mTicksPerSecond > 0.0 ? anim->mTicksPerSecond : 25.0;
            Clip clip;
            clip.Duration = (float)(anim->mDuration / tps);
            for (unsigned c = 0; c < anim->mNumChannels; c++) {
                const aiNodeAnim* ch = anim->mChannels[c];
                const int node = nodeOf(ch->mNodeName.C_Str());
                if (node < 0) { if (dropped) (*dropped)++; continue; }
                Channel out;
                out.Node = node;
                for (unsigned k = 0; k < ch->mNumPositionKeys; k++) {
                    const auto& key = ch->mPositionKeys[k];
                    out.T.emplace_back((float)(key.mTime / tps), glm::vec3(key.mValue.x, key.mValue.y, key.mValue.z));
                }
                for (unsigned k = 0; k < ch->mNumRotationKeys; k++) {
                    const auto& key = ch->mRotationKeys[k];
                    out.R.emplace_back((float)(key.mTime / tps), glm::quat(key.mValue.w, key.mValue.x, key.mValue.y, key.mValue.z));
                }
                for (unsigned k = 0; k < ch->mNumScalingKeys; k++) {
                    const auto& key = ch->mScalingKeys[k];
                    out.S.emplace_back((float)(key.mTime / tps), glm::vec3(key.mValue.x, key.mValue.y, key.mValue.z));
                }
                clip.Channels.push_back(std::move(out));
            }
            for (unsigned c = 0; c < anim->mNumMorphMeshChannels; c++) {   // blend-shape weights (by node name)
                const aiMeshMorphAnim* ch = anim->mMorphMeshChannels[c];
                if (!ch || ch->mNumKeys == 0) continue;
                std::string node = ch->mName.C_Str();
                auto it = m_MorphNodes.find(node);
                if (it == m_MorphNodes.end())                   // (some importers add "*<mesh>" to the node's name)
                    if (const size_t star = node.find('*'); star != std::string::npos) it = m_MorphNodes.find(node.substr(0, star));
                if (it == m_MorphNodes.end()) { if (dropped) (*dropped)++; continue; }
                MorphChannel mc;
                mc.Targets = it->second;
                const size_t n = mc.Targets.size();
                mc.Weights.assign(n * ch->mNumKeys, 0.0f);
                for (unsigned k = 0; k < ch->mNumKeys; k++) {
                    const aiMeshMorphKey& key = ch->mKeys[k];
                    mc.Times.push_back((float)(key.mTime / tps));
                    for (unsigned j = 0; j < key.mNumValuesAndWeights; j++)
                        if (key.mValues[j] < n) mc.Weights[k * n + key.mValues[j]] = (float)key.mWeights[j];
                }
                clip.Morphs.push_back(std::move(mc));
            }
            m_ClipNames.push_back(name);
            m_Clips.push_back(std::move(clip));
            added++;
        }
        return added;
    }

    namespace {
        std::string g_MeshCacheDir;               // Library/MeshCache ("" = off)
        constexpr uint32_t kMeshCacheVersion = 1;  // bump when the simplifier's output changes
    }
    void Model::SetCacheDir(const std::string& dir) { g_MeshCacheDir = dir; }

    std::shared_ptr<Model> Model::Simplified(int percent) const {
        if (percent < 1 || percent > 99 || m_Submeshes.empty()) return nullptr;
        if (auto it = m_Simplified.find(percent); it != m_Simplified.end()) return it->second;
        const auto start = std::chrono::steady_clock::now();
        std::shared_ptr<Model> level(new Model());
        level->m_Materials = m_Materials;           // textures are shared pointers: no copies on the GPU
        level->m_VertexWind = m_VertexWind;
        level->m_CollisionPositions = m_CollisionPositions;
        level->m_CollisionIndices = m_CollisionIndices;
        level->m_Nodes = m_Nodes;                   // the same skeleton (the animator poses the main model)
        level->m_Bones = m_Bones;
        level->m_RestPalette = m_RestPalette;
        level->NativeSize = NativeSize;
        // Library/MeshCache: made before from the same file at the same share
        const uint64_t cacheKey = m_CacheKey ? DiskCache::Mix(DiskCache::Mix(m_CacheKey, (uint64_t)percent), (uint64_t)kMeshCacheVersion) : 0;
        const std::string cacheFile = cacheKey && !g_MeshCacheDir.empty() ? DiskCache::EntryPath(g_MeshCacheDir, cacheKey, "mdbmesh", m_CacheSource) : std::string();
        level->m_CacheKey = cacheKey;
        level->m_CacheSource = m_CacheSource;
        if (!cacheFile.empty()) {
            std::vector<uint8_t> data;
            float cachedError = 0.0f;
            if (DiskCache::Read(cacheFile, data) && level->ReadLevel(data, cachedError)) {
                level->m_SimplifyError = cachedError;
                level->m_FromCache = true;
                level->m_SimplifySeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                return m_Simplified[percent] = level;
            }
            level->m_Submeshes.clear();
        }
        SimplifyOptions options;
        options.Ratio = percent / 100.0f;
        options.LockBorder = m_Submeshes.size() > 1;
        // The deviation allowed grows as fewer triangles are kept: a level at a tenth is seen from far away
        options.MaxError = std::clamp(0.02f / std::max(options.Ratio, 0.05f), 0.02f, 0.25f);
        glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
        float error = 0.0f;
        for (const auto& s : m_Submeshes) {
            const Mesh& mesh = *s.Geometry;
            Submesh sub;
            sub.MaterialIndex = s.MaterialIndex;
            if (mesh.IsSkinned()) {
                const auto& sv = mesh.SkinnedVertices();
                const auto& rest = mesh.Positions();
                if (rest.size() != sv.size()) continue;
                SimplifyResult r = SimplifyMesh(sv.data(), sv.size(), sizeof(SkinnedVertex), mesh.Indices(), options, &rest[0].x);
                if (r.Indices.empty()) continue;
                const std::vector<uint32_t> old = CompactIndices(r.Indices, sv.size());
                std::vector<SkinnedVertex> v; std::vector<glm::vec3> p;
                v.reserve(old.size()); p.reserve(old.size());
                for (uint32_t i : old) { v.push_back(sv[i]); p.push_back(rest[i]); mn = glm::min(mn, rest[i]); mx = glm::max(mx, rest[i]); }
                sub.Geometry = std::make_unique<Mesh>(v, r.Indices, p);
                error = std::max(error, r.Error);
            } else {
                const auto& sv = mesh.Vertices();
                if (sv.empty()) continue;
                SimplifyResult r = SimplifyMesh(sv.data(), sv.size(), sizeof(Vertex), mesh.Indices(), options);
                if (r.Indices.empty()) continue;
                const std::vector<uint32_t> old = CompactIndices(r.Indices, sv.size());
                std::vector<Vertex> v;
                v.reserve(old.size());
                for (uint32_t i : old) { v.push_back(sv[i]); mn = glm::min(mn, sv[i].Position); mx = glm::max(mx, sv[i].Position); }
                sub.Geometry = std::make_unique<Mesh>(v, r.Indices);
                error = std::max(error, r.Error);
            }
            level->m_Submeshes.push_back(std::move(sub));
        }
        if (level->m_Submeshes.empty()) return m_Simplified[percent] = nullptr;
        level->m_Min = mn; level->m_Max = mx;
        level->m_SimplifyError = error;
        if (!cacheFile.empty()) {                    // for next time
            std::vector<uint8_t> out;
            DiskCache::PutBytes(out, "MDBMESH1", 8);
            DiskCache::Put(out, (uint32_t)sizeof(Vertex));
            DiskCache::Put(out, (uint32_t)sizeof(SkinnedVertex));
            DiskCache::Put(out, error);
            DiskCache::Put(out, (uint32_t)level->m_Submeshes.size());
            for (const auto& s : level->m_Submeshes) {
                const Mesh& m = *s.Geometry;
                const bool skinned = m.IsSkinned();
                const uint32_t nv = (uint32_t)(skinned ? m.SkinnedVertices().size() : m.Vertices().size());
                DiskCache::Put(out, s.MaterialIndex);
                DiskCache::Put(out, (uint32_t)(skinned ? 1 : 0));
                DiskCache::Put(out, nv);
                DiskCache::Put(out, (uint32_t)m.Indices().size());
                if (skinned) {
                    DiskCache::PutBytes(out, m.SkinnedVertices().data(), nv * sizeof(SkinnedVertex));
                    DiskCache::PutBytes(out, m.Positions().data(), nv * sizeof(glm::vec3));
                }
                else DiskCache::PutBytes(out, m.Vertices().data(), nv * sizeof(Vertex));
                DiskCache::PutBytes(out, m.Indices().data(), m.Indices().size() * sizeof(uint32_t));
            }
            DiskCache::Write(cacheFile, out, 512);
        }
        level->m_SimplifySeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return m_Simplified[percent] = level;
    }

    bool Model::ReadLevel(const std::vector<uint8_t>& data, float& error) {
        DiskCache::Reader r{ data };
        char magic[8] = {};
        if (!r.GetBytes(magic, 8) || std::memcmp(magic, "MDBMESH1", 8) != 0) return false;
        if (r.Get<uint32_t>() != sizeof(Vertex) || r.Get<uint32_t>() != sizeof(SkinnedVertex)) return false;
        error = r.Get<float>();
        const uint32_t subs = r.Get<uint32_t>();
        if (!r.Ok || subs == 0 || subs > 4096) return false;
        glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
        for (uint32_t i = 0; i < subs; i++) {
            Submesh sub;
            sub.MaterialIndex = r.Get<uint32_t>();
            const bool skinned = r.Get<uint32_t>() != 0;
            const uint32_t nv = r.Get<uint32_t>(), ni = r.Get<uint32_t>();
            if (!r.Ok || nv == 0 || ni == 0 || sub.MaterialIndex >= std::max<size_t>(m_Materials.size(), 1)) return false;
            std::vector<uint32_t> idx(ni);
            if (skinned) {
                std::vector<SkinnedVertex> v(nv);
                std::vector<glm::vec3> p(nv);
                if (!r.GetBytes(v.data(), nv * sizeof(SkinnedVertex)) || !r.GetBytes(p.data(), nv * sizeof(glm::vec3)) ||
                    !r.GetBytes(idx.data(), ni * sizeof(uint32_t))) return false;
                for (const auto& q : p) { mn = glm::min(mn, q); mx = glm::max(mx, q); }
                for (uint32_t k : idx) if (k >= nv) return false;
                sub.Geometry = std::make_unique<Mesh>(v, idx, p);
            } else {
                std::vector<Vertex> v(nv);
                if (!r.GetBytes(v.data(), nv * sizeof(Vertex)) || !r.GetBytes(idx.data(), ni * sizeof(uint32_t))) return false;
                for (const auto& q : v) { mn = glm::min(mn, q.Position); mx = glm::max(mx, q.Position); }
                for (uint32_t k : idx) if (k >= nv) return false;
                sub.Geometry = std::make_unique<Mesh>(v, idx);
            }
            m_Submeshes.push_back(std::move(sub));
        }
        m_Min = mn; m_Max = mx;
        return r.Ok;
    }

    int Model::AddClipsFrom(const std::string& path, std::string* error, bool retarget) {
        if (m_Nodes.empty()) { if (error) *error = "the model has no skeleton"; return 0; }
        Assimp::Importer importer;
        // Only the animations and node names are wanted: no post-processing of the meshes
        const aiScene* scene = importer.ReadFile(path, 0);
        if (!scene || !scene->mRootNode) { if (error) *error = importer.GetErrorString(); return 0; }
        if (scene->mNumAnimations == 0) { if (error) *error = "no animations in it"; return 0; }
        // Made for another skeleton (most channels name bones this model doesn't have): retarget instead
        int channels = 0, found = 0;
        for (unsigned a = 0; a < scene->mNumAnimations; a++)
            for (unsigned c = 0; c < scene->mAnimations[a]->mNumChannels; c++) {
                channels++;
                if (FindNode(scene->mAnimations[a]->mChannels[c]->mNodeName.C_Str()) >= 0) found++;
            }
        if (retarget && channels > 0 && found * 2 < channels) {
            RetargetReport report;
            const int n = RetargetClipsFrom(path, RetargetOptions{}, error, &report);
            ENGINE_INFO("Model: {} is for another skeleton ({} of {} channels match): retargeted {} clip(s), {} bone(s) matched, "
                        "hip height x {:.2f}", path, found, channels, n, report.Map.size(), report.HeightRatio);
            return n;
        }
        int dropped = 0;
        const int added = AppendClips(scene, [&](const char* name) { return FindNode(name); }, true, &dropped);
        if (dropped > 0)
            ENGINE_WARN("Model: {} channel(s) in {} name bones this model doesn't have (left out)", dropped, path);
        return added;
    }

    std::string Model::HumanoidPart(const std::string& bone) {
        std::string name = bone;
        if (const size_t colon = name.find_last_of(':'); colon != std::string::npos) name = name.substr(colon + 1);   // mixamorig:LeftArm
        // words (separators, case changes don't matter: lower case), a side word or letter taken out
        char side = 0;
        std::string joined, word;
        auto flush = [&]() {
            if (word == "l" || word == "left") side = 'l';
            else if (word == "r" || word == "right") side = 'r';
            else joined += word;
            word.clear();
        };
        for (char ch : name) {
            if (std::isalpha((unsigned char)ch)) word += (char)std::tolower((unsigned char)ch);
            else if (!std::isdigit((unsigned char)ch)) flush();          // digits are dropped (spine_02, Bip01)
        }
        flush();
        if (!side) {                                                     // "leftforearm", "rightupleg"
            for (const auto& [w, sd] : { std::pair<const char*, char>{ "left", 'l' }, { "right", 'r' } })
                if (const size_t p = joined.find(w); p != std::string::npos) { joined.erase(p, std::strlen(w)); side = sd; break; }
        }
        auto has = [&](const char* w) { return joined.find(w) != std::string::npos; };
        if (has("end") || has("top") || has("nub") || has("twist") || has("roll")) return "";
        if (has("thumb") || has("index") || has("middle") || has("ring") || has("pinky") || has("finger") || has("little")) return "";
        std::string part;
        if (has("forearm") || has("lowerarm") || has("elbow")) part = "forearm";
        else if (has("upperarm") || has("arm")) part = "upperarm";
        else if (has("hand") || has("wrist")) part = "hand";
        else if (has("shoulder") || has("clavicle") || has("collar")) part = "shoulder";
        else if (has("thigh") || has("upleg") || has("upperleg")) part = "thigh";
        else if (has("calf") || has("shin") || has("lowerleg") || has("knee") || has("leg")) part = "shin";
        else if (has("foot") || has("ankle")) part = "foot";
        else if (has("toe") || has("ball")) part = "toe";
        else if (has("hips") || has("pelvis") || has("hip")) return side ? "" : "hips";
        else if (has("spine") || has("chest") || has("torso") || has("abdomen") || has("belly")) return side ? "" : "spine";
        else if (has("neck")) return side ? "" : "neck";
        else if (has("head")) return side ? "" : "head";
        else return "";
        return side ? part + "." + side : "";
    }

    namespace {
        glm::quat RotationOf(const glm::mat4& m) {        // the rotation of a matrix with (uniform) scale
            const glm::mat3 r(glm::normalize(glm::vec3(m[0])), glm::normalize(glm::vec3(m[1])), glm::normalize(glm::vec3(m[2])));
            return glm::normalize(glm::quat_cast(r));
        }
        std::string BoneKey(const std::string& name) {     // names compared without namespace or case
            std::string s = name;
            if (const size_t colon = s.find_last_of(':'); colon != std::string::npos) s = s.substr(colon + 1);
            for (char& c : s) c = (char)std::tolower((unsigned char)c);
            return s;
        }
        // A rig's rest frame in its model space: columns side (towards its left), up (hips to head), forward
        bool RestFrame(const std::vector<std::string>& parts, const std::vector<glm::mat4>& rest, glm::mat3& frame, glm::vec3& up, float& hipHeight) {
            auto at = [&](const char* part, glm::vec3& out) {
                for (size_t i = 0; i < parts.size(); i++) if (parts[i] == part) { out = glm::vec3(rest[i][3]); return true; }
                return false;
            };
            glm::vec3 hips, top, l, r;
            if (!at("hips", hips)) return false;
            if (!at("head", top) && !at("neck", top)) {
                bool any = false;                          // the last spine bone
                for (size_t i = 0; i < parts.size(); i++) if (parts[i] == "spine") { top = glm::vec3(rest[i][3]); any = true; }
                if (!any) return false;
            }
            if (!(at("upperarm.l", l) && at("upperarm.r", r)) && !(at("thigh.l", l) && at("thigh.r", r)) &&
                !(at("shoulder.l", l) && at("shoulder.r", r))) return false;
            up = top - hips;
            if (glm::length(up) < 1e-6f) return false;
            up = glm::normalize(up);
            glm::vec3 side = (l - r) - up * glm::dot(l - r, up);
            if (glm::length(side) < 1e-6f) return false;
            side = glm::normalize(side);
            frame = glm::mat3(side, up, glm::cross(side, up));
            glm::vec3 fl, fr;                              // hip height: above the feet, else above the origin
            hipHeight = at("foot.l", fl) && at("foot.r", fr) ? glm::dot(hips - (fl + fr) * 0.5f, up) : glm::dot(hips, up);
            return true;
        }
    }

    int Model::RetargetClipsFrom(const std::string& path, const RetargetOptions& opt, std::string* error, RetargetReport* report) {
        if (m_Nodes.empty()) { if (error) *error = "the model has no skeleton"; return 0; }
        Assimp::Importer importer;
        const aiScene* scene = importer.ReadFile(path, 0);
        if (!scene || !scene->mRootNode) { if (error) *error = importer.GetErrorString(); return 0; }
        if (!opt.MapOnly && scene->mNumAnimations == 0) { if (error) *error = "no animations in it"; return 0; }

        // The source skeleton (and its clips) in a scratch model
        Model src;
        std::unordered_map<std::string, int> srcIndex;
        {
            std::vector<std::pair<const aiNode*, int>> stack{ { scene->mRootNode, -1 } };
            while (!stack.empty()) {
                auto [node, parent] = stack.back();
                stack.pop_back();
                srcIndex.emplace(node->mName.C_Str(), (int)src.m_Nodes.size());
                src.m_Nodes.push_back({ node->mName.C_Str(), parent, ToPose(ToGlm(node->mTransformation)) });
                const int idx = (int)src.m_Nodes.size() - 1;
                for (int c = (int)node->mNumChildren - 1; c >= 0; c--) stack.emplace_back(node->mChildren[c], idx);
            }
        }
        if (!opt.MapOnly)
            src.AppendClips(scene, [&](const char* name) { auto it = srcIndex.find(name); return it == srcIndex.end() ? -1 : it->second; }, false);

        std::vector<NodePose> srcRest, tgtRest;
        std::vector<glm::mat4> srcRestG, tgtRestG;
        src.SamplePose(-1, 0.0f, srcRest);
        src.PoseToGlobals(srcRest, srcRestG);
        SamplePose(-1, 0.0f, tgtRest);
        PoseToGlobals(tgtRest, tgtRestG);
        const size_t n = m_Nodes.size(), ns = src.m_Nodes.size();
        std::vector<std::string> tgtParts(n), srcParts(ns);
        for (size_t i = 0; i < n; i++) tgtParts[i] = HumanoidPart(m_Nodes[i].Name);
        for (size_t i = 0; i < ns; i++) srcParts[i] = HumanoidPart(src.m_Nodes[i].Name);

        // ---- the bone map: from[target node] = source node
        std::vector<int> from(n, -1);
        if (opt.AutoMap) {
            std::unordered_map<std::string, int> byKey;
            for (size_t i = 0; i < ns; i++) byKey.emplace(BoneKey(src.m_Nodes[i].Name), (int)i);
            for (size_t i = 0; i < n; i++) {
                if (!IsBoneNode((int)i) && tgtParts[i].empty()) continue;      // (roots both files name alike)
                if (auto it = byKey.find(BoneKey(m_Nodes[i].Name)); it != byKey.end()) from[i] = it->second;
            }
            // body parts: each part's bones in order (parents first), spread over the other rig's
            std::map<std::string, std::vector<int>> tgtGroups, srcGroups;
            for (size_t i = 0; i < n; i++) if (!tgtParts[i].empty()) tgtGroups[tgtParts[i]].push_back((int)i);
            for (size_t i = 0; i < ns; i++) if (!srcParts[i].empty()) srcGroups[srcParts[i]].push_back((int)i);
            for (auto& [part, tl] : tgtGroups) {
                auto sit = srcGroups.find(part);
                if (sit == srcGroups.end()) continue;
                bool allNamed = true;                      // every bone matched by name: keep those
                for (int t : tl) allNamed = allNamed && from[t] >= 0;
                if (allNamed) continue;                    // else the chain is spread (Spine vs Spine / Spine1 / Spine2)
                const auto& sl = sit->second;
                for (size_t k = 0; k < tl.size(); k++) {
                    const size_t j = tl.size() == 1 ? sl.size() - 1 :
                        (size_t)std::lround((double)k * (double)(sl.size() - 1) / (double)(tl.size() - 1));
                    from[tl[k]] = sl[std::min(j, sl.size() - 1)];
                }
            }
        }
        for (const auto& [s, t] : opt.Map) {
            auto si = srcIndex.find(s);
            if (si == srcIndex.end()) { if (error) *error = "the source has no bone '" + s + "'"; return 0; }
            if (t.empty()) { for (int& f : from) if (f == si->second) f = -1; continue; }
            const int ti = FindNode(t);
            if (ti < 0) { if (error) *error = "the model has no bone '" + t + "'"; return 0; }
            from[ti] = si->second;
        }

        // ---- the rigs' frames: their difference turns the source's turns into this rig's space
        glm::mat3 fs(1.0f), ft(1.0f), A(1.0f);
        glm::vec3 upS(0, 1, 0), upT(0, 1, 0);
        float hipS = 0.0f, hipT = 0.0f, ratio = 1.0f;
        if (RestFrame(srcParts, srcRestG, fs, upS, hipS) && RestFrame(tgtParts, tgtRestG, ft, upT, hipT)) {
            A = ft * glm::transpose(fs);
            if (hipS > 1e-6f && hipT > 1e-6f) ratio = hipT / hipS;
        }
        const glm::quat qA = glm::normalize(glm::quat_cast(A));
        int moving = -1;                                   // the bone that moves too: the hips, else the topmost matched
        for (size_t i = 0; i < n; i++) if (from[i] >= 0 && tgtParts[i] == "hips") { moving = (int)i; break; }
        if (moving < 0) for (size_t i = 0; i < n; i++) if (from[i] >= 0) { moving = (int)i; break; }

        if (report) {
            report->Map.clear();
            report->Unmapped.clear();
            for (size_t i = 0; i < n; i++) {
                if (from[i] >= 0) report->Map.emplace_back(src.m_Nodes[from[i]].Name, m_Nodes[i].Name);
                else if (IsBoneNode((int)i)) report->Unmapped.push_back(m_Nodes[i].Name);
            }
            report->HeightRatio = ratio;
            report->Clips = 0;
        }
        if (opt.MapOnly) return 0;
        if (moving < 0) { if (error) *error = "no bones match"; return 0; }

        // ---- bake each clip
        int added = 0;
        std::vector<NodePose> sp;
        std::vector<glm::mat4> sg, tg(n);
        const float fps = std::clamp(opt.Fps, 1.0f, 240.0f);
        for (size_t c = 0; c < src.m_Clips.size(); c++) {
            const std::string& srcName = src.m_ClipNames[c];
            if (!opt.Only.empty() && std::find(opt.Only.begin(), opt.Only.end(), srcName) == opt.Only.end()) continue;
            const std::string name = opt.Prefix + srcName;
            if (FindAnimation(name) >= 0) continue;
            const float duration = src.m_Clips[c].Duration;
            const int frames = std::max(2, (int)std::ceil(duration * fps) + 1);
            Clip out;
            out.Duration = duration;
            std::vector<int> channelOf(n, -1);
            for (size_t i = 0; i < n; i++)
                if (from[i] >= 0) { channelOf[i] = (int)out.Channels.size(); out.Channels.push_back(Channel{ (int)i, {}, {}, {} }); }
            for (int f = 0; f < frames; f++) {
                const float t = std::min((float)f / fps, duration);
                src.SamplePose((int)c, t, sp);
                src.PoseToGlobals(sp, sg);
                for (size_t i = 0; i < n; i++) {           // parents first
                    const int parent = m_Nodes[i].Parent;
                    const glm::mat4 parentG = parent >= 0 ? tg[parent] : glm::mat4(1.0f);
                    const int s = from[i];
                    if (s < 0) { tg[i] = parentG * ToMatrix(tgtRest[i]); continue; }
                    const glm::quat turn = qA * (RotationOf(sg[s]) * glm::inverse(RotationOf(srcRestG[s]))) * glm::inverse(qA);
                    NodePose p = tgtRest[i];
                    p.R = glm::normalize(glm::inverse(RotationOf(parentG)) * turn * RotationOf(tgtRestG[i]));
                    Channel& ch = out.Channels[channelOf[i]];
                    if ((int)i == moving) {
                        const glm::vec3 moved = A * (glm::vec3(sg[s][3]) - glm::vec3(srcRestG[s][3])) * ratio;
                        p.T = glm::vec3(glm::inverse(parentG) * glm::vec4(glm::vec3(tgtRestG[i][3]) + moved, 1.0f));
                        ch.T.emplace_back(t, p.T);
                    }
                    ch.R.emplace_back(t, p.R);
                    tg[i] = parentG * ToMatrix(p);
                }
            }
            m_ClipNames.push_back(name);
            m_Clips.push_back(std::move(out));
            added++;
        }
        if (report) report->Clips = added;
        return added;
    }

    void Model::FinishSkinned(std::vector<PendingSkinned>& pending) {
        // ---- the rest pose: where vertices are without animation (bounds, colliders)
        std::vector<NodePose> rest;
        SamplePose(-1, 0.0f, rest);
        std::vector<glm::mat4> palette;
        PoseToPalette(rest, palette);
        m_RestPalette = palette;
        size_t total = 0;
        for (const auto& p : pending) total += p.Vertices.size();
        const size_t every = std::max<size_t>(1, total / 16000);
        size_t counter = 0;
        m_SkinSamples.clear();
        m_SkinSamples.reserve(total / every + 1);
        glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
        for (auto& p : pending) {
            std::vector<glm::vec3> restPositions;
            restPositions.reserve(p.Vertices.size());
            for (const auto& sv : p.Vertices) {
                glm::mat4 skin(0.0f);
                for (int k = 0; k < 4; k++) skin += palette[sv.Bones[k]] * sv.Weights[k];
                const glm::vec3 rp = glm::vec3(skin * glm::vec4(sv.Position, 1.0f));
                restPositions.push_back(rp);
                mn = glm::min(mn, rp);
                mx = glm::max(mx, rp);
                if (counter++ % every == 0) {                  // a sample for fitting ragdolls: the bone moving it most
                    int k = 0;
                    for (int j = 1; j < 4; j++) if (sv.Weights[j] > sv.Weights[k]) k = j;
                    const int b = sv.Bones[k];
                    if (b >= 0 && b < (int)m_Bones.size()) m_SkinSamples.push_back({ rp, m_Bones[b].Node });
                }
            }
            Submesh sub;
            sub.Geometry = std::make_unique<Mesh>(p.Vertices, p.Indices, restPositions);
            sub.MaterialIndex = p.Material;
            m_Submeshes.push_back(std::move(sub));
        }
        m_Min = mn;
        m_Max = mx;

        // Blend shapes: every part's deltas in one storage buffer
        if (m_MorphNames.empty()) return;
        std::vector<glm::vec4> all;
        m_MorphParts.assign(pending.size(), MorphPart{});
        for (size_t i = 0; i < pending.size(); i++) {
            MorphPart& mp = m_MorphParts[i];
            if (pending[i].Morphs.empty()) continue;
            mp.Base = (uint32_t)all.size();
            mp.Vertices = (uint32_t)pending[i].Vertices.size();
            mp.Slot.assign(m_MorphNames.size(), -1);
            for (auto& [target, d] : pending[i].Morphs) {
                if (target < 0 || mp.Slot[target] >= 0) continue;
                mp.Slot[target] = (int)((all.size() - mp.Base) / (2 * (size_t)mp.Vertices));
                all.insert(all.end(), d.begin(), d.end());
            }
        }
#ifndef __EMSCRIPTEN__
        if (!all.empty()) {
            const uint32_t buffer = Gfx::CreateBuffer(all.size() * sizeof(glm::vec4), all.data(), Gfx::BufferStorage);
            m_MorphBuffer = std::shared_ptr<uint32_t>(new uint32_t(buffer), [](uint32_t* b) { Gfx::DeleteBuffer(*b); delete b; });
        }
#endif
        ENGINE_INFO("Model has {} blend shape(s) ({} KB of deltas)", m_MorphNames.size(), all.size() * sizeof(glm::vec4) / 1024);
    }

    int Model::FindMorph(const std::string& name) const {
        for (size_t i = 0; i < m_MorphNames.size(); i++) if (m_MorphNames[i] == name) return (int)i;
        return -1;
    }

    int Model::MorphTarget(const std::string& name, float def) {
        if (const int i = FindMorph(name); i >= 0) return i;
        m_MorphNames.push_back(name);
        m_MorphDefaults.push_back(def);
        return (int)m_MorphNames.size() - 1;
    }

    const Model::MorphPart* Model::MorphPartOf(int32_t part) const {
        if (part < 0) part = m_Submeshes.size() == 1 ? 0 : -1;
        if (part < 0 || part >= (int32_t)m_MorphParts.size() || m_MorphParts[part].Slot.empty()) return nullptr;
        return &m_MorphParts[part];
    }

    bool Model::SampleMorphs(int clip, float time, std::vector<float>& weights) const {
        if (!ClipHasMorphs(clip)) return false;
        weights.resize(m_MorphNames.size(), 0.0f);
        for (const MorphChannel& mc : m_Clips[clip].Morphs) {
            const size_t n = mc.Targets.size(), keys = mc.Times.size();
            if (n == 0 || keys == 0) continue;
            size_t a = 0, b = 0;
            float t = 0.0f;
            if (time <= mc.Times.front()) a = b = 0;
            else if (time >= mc.Times.back()) a = b = keys - 1;
            else {
                b = (size_t)(std::upper_bound(mc.Times.begin(), mc.Times.end(), time) - mc.Times.begin());
                a = b - 1;
                const float span = mc.Times[b] - mc.Times[a];
                t = span > 0.0f ? (time - mc.Times[a]) / span : 0.0f;
            }
            for (size_t j = 0; j < n; j++) {
                const int target = mc.Targets[j];
                if (target < 0 || target >= (int)weights.size()) continue;
                weights[target] = glm::mix(mc.Weights[a * n + j], mc.Weights[b * n + j], t);
            }
        }
        return true;
    }

    std::vector<std::string> Model::NodeNames() const {
        std::vector<std::string> out;
        out.reserve(m_Nodes.size());
        for (const auto& n : m_Nodes) out.push_back(n.Name);
        return out;
    }

    bool Model::IsBoneNode(int node) const {
        for (const auto& b : m_Bones) if (b.Node == node) return true;
        return false;
    }

    int Model::FindNode(const std::string& name) const {
        for (size_t i = 0; i < m_Nodes.size(); i++) if (m_Nodes[i].Name == name) return (int)i;
        return -1;
    }

    int Model::RootMotionNode(int clip) const {
        if (clip < 0 || clip >= (int)m_Clips.size()) return -1;
        int best = -1;
        for (const auto& ch : m_Clips[clip].Channels)        // nodes are parents first: lowest index = topmost
            if (ch.T.size() > 1 && (best < 0 || ch.Node < best)) best = ch.Node;
        return best;
    }

    glm::vec3 Model::SampleNodeTranslation(int clip, int node, float time) const {
        if (node < 0 || node >= (int)m_Nodes.size()) return glm::vec3(0.0f);
        const glm::vec3 rest = m_Nodes[node].Rest.T;
        if (clip < 0 || clip >= (int)m_Clips.size()) return rest;
        for (const auto& ch : m_Clips[clip].Channels)
            if (ch.Node == node) return SampleKeys(ch.T, time, rest, [](const glm::vec3& a, const glm::vec3& b, float t) { return glm::mix(a, b, t); });
        return rest;
    }

    glm::mat4 Model::ParentRestGlobal(int node) const {
        glm::mat4 m(1.0f);
        if (node < 0 || node >= (int)m_Nodes.size()) return m;
        for (int p = m_Nodes[node].Parent; p >= 0; p = m_Nodes[p].Parent) m = ToMatrix(m_Nodes[p].Rest) * m;
        return m;
    }

    void Model::SubtreeMask(int root, std::vector<uint8_t>& mask) const {
        mask.assign(m_Nodes.size(), root < 0 ? 1 : 0);     // no root: everything
        if (root < 0 || root >= (int)m_Nodes.size()) return;
        for (size_t i = 0; i < m_Nodes.size(); i++)          // parents come first
            mask[i] = ((int)i == root || (m_Nodes[i].Parent >= 0 && mask[m_Nodes[i].Parent])) ? 1 : 0;
    }

    int Model::FindAnimation(const std::string& name) const {
        for (size_t i = 0; i < m_ClipNames.size(); i++) if (m_ClipNames[i] == name) return (int)i;
        return -1;
    }

    float Model::AnimationDuration(int clip) const {
        return clip >= 0 && clip < (int)m_Clips.size() ? m_Clips[clip].Duration : 0.0f;
    }

    void Model::SamplePose(int clip, float time, std::vector<NodePose>& pose) const {
        pose.resize(m_Nodes.size());
        for (size_t i = 0; i < m_Nodes.size(); i++) pose[i] = m_Nodes[i].Rest;
        if (clip < 0 || clip >= (int)m_Clips.size()) return;
        auto mixV = [](const glm::vec3& a, const glm::vec3& b, float t) { return glm::mix(a, b, t); };
        auto mixQ = [](const glm::quat& a, const glm::quat& b, float t) { return glm::slerp(a, b, t); };
        for (const auto& ch : m_Clips[clip].Channels) {
            NodePose& p = pose[ch.Node];
            p.T = SampleKeys(ch.T, time, p.T, mixV);
            p.R = glm::normalize(SampleKeys(ch.R, time, p.R, mixQ));
            p.S = SampleKeys(ch.S, time, p.S, mixV);
        }
    }

    void Model::PoseToGlobals(const std::vector<NodePose>& pose, std::vector<glm::mat4>& globals) const {
        globals.resize(m_Nodes.size());
        for (size_t i = 0; i < m_Nodes.size(); i++) {           // parents come first
            const glm::mat4 local = ToMatrix(i < pose.size() ? pose[i] : m_Nodes[i].Rest);
            globals[i] = m_Nodes[i].Parent >= 0 ? globals[m_Nodes[i].Parent] * local : local;
        }
    }

    void Model::GlobalsToPalette(const std::vector<glm::mat4>& globals, std::vector<glm::mat4>& palette) const {
        palette.resize(m_Bones.size());
        for (size_t b = 0; b < m_Bones.size(); b++) palette[b] = globals[m_Bones[b].Node] * m_Bones[b].Offset;
    }

    // ---- bone fit
    std::vector<std::string> Model::BoneNames() const {
        std::vector<std::string> names;
        for (const auto& b : m_Bones) names.push_back(m_Nodes[b.Node].Name);
        return names;
    }

    glm::vec3 Model::BoneFit(const std::string& bone) const {
        const auto it = m_BoneFits.find(bone);
        return it == m_BoneFits.end() ? glm::vec3(0.0f) : it->second;
    }

    void Model::SetBoneFit(const std::string& bone, const glm::vec3& degrees) {
        if (degrees == glm::vec3(0.0f)) m_BoneFits.erase(bone);
        else m_BoneFits[bone] = degrees;
        ApplyBoneFits();
    }

    void Model::SetBoneFits(const std::map<std::string, glm::vec3>& fits) {
        m_BoneFits.clear();
        for (const auto& [bone, deg] : fits) if (deg != glm::vec3(0.0f)) m_BoneFits[bone] = deg;
        ApplyBoneFits();
    }

    void Model::ApplyBoneFits() {
        if (m_Bones.empty()) return;
        if (m_BaseOffsets.size() != m_Bones.size()) {          // first time: remember the file's offsets
            m_BaseOffsets.clear();
            for (const auto& b : m_Bones) m_BaseOffsets.push_back(b.Offset);
        }
        // Offset takes model space to bone space (the bone's head at the origin): a turn after it turns the vertices
        // about the head, in the bone's axes, and the bone's own placement (globals) is left alone
        for (size_t b = 0; b < m_Bones.size(); b++) {
            const auto it = m_BoneFits.find(m_Nodes[m_Bones[b].Node].Name);
            m_Bones[b].Offset = it == m_BoneFits.end() ? m_BaseOffsets[b]
                : glm::mat4_cast(glm::quat(glm::radians(it->second))) * m_BaseOffsets[b];
        }
        std::vector<NodePose> rest;
        SamplePose(-1, 0.0f, rest);
        PoseToPalette(rest, m_RestPalette);
        auto share = [&](Model* level) {
            if (level && level->m_Bones.size() == m_Bones.size()) { level->m_Bones = m_Bones; level->m_RestPalette = m_RestPalette; }
        };
        for (auto& [percent, level] : m_Simplified) share(level.get());
        for (auto& level : m_Lods) share(level.get());
    }

    std::string Model::BoneFitFile(const std::string& modelFile) {
        std::string f = modelFile;                             // Models/Rig.glb -> Models/Rig.bones.json
        const size_t dot = f.find_last_of('.');
        if (dot != std::string::npos && f.find_first_of("/\\", dot) == std::string::npos) f.resize(dot);
        return f + ".bones.json";
    }

    bool Model::LoadBoneFits(const std::string& file) {
        std::error_code ec;
        if (!IsSkinned() || !fs::exists(fs::u8path(file), ec)) return false;
        std::map<std::string, glm::vec3> fits;
        try {
            std::ifstream in(fs::u8path(file));
            const nlohmann::json j = nlohmann::json::parse(in);
            const nlohmann::json all = j.value("fits", nlohmann::json::object());   // kept: items() doesn't own it
            for (const auto& [bone, v] : all.items())
                if (v.is_array() && v.size() == 3) fits[bone] = glm::vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
        }
        catch (const std::exception& e) {
            ENGINE_ERROR("Bone fit '{}': {}", file, e.what());
            return false;
        }
        SetBoneFits(fits);
        ENGINE_INFO("Bone fit '{}': {} bone(s)", file, m_BoneFits.size());
        return true;
    }

    bool Model::SaveBoneFits(const std::string& file, std::string* error) const {
        std::error_code ec;
        if (m_BoneFits.empty()) {                              // nothing turned: no file
            fs::remove(fs::u8path(file), ec);
            if (ec && error) *error = ec.message();
            return !ec;
        }
        nlohmann::json fits = nlohmann::json::object();
        auto round = [](float v) { return std::round(v * 100.0f) / 100.0f; };
        for (const auto& [bone, d] : m_BoneFits) fits[bone] = { round(d.x), round(d.y), round(d.z) };
        std::ofstream out(fs::u8path(file));
        if (!out) { if (error) *error = "can't write " + file; return false; }
        out << nlohmann::json{ { "fits", fits } }.dump(2) << "\n";
        return true;
    }

    void Model::PoseToPalette(const std::vector<NodePose>& pose, std::vector<glm::mat4>& palette) const {
        std::vector<glm::mat4> globals;
        PoseToGlobals(pose, globals);
        GlobalsToPalette(globals, palette);
    }


    glm::mat4 Model::GetGroundedMatrix(float targetSize) const {
        glm::vec3 size = m_Max - m_Min;
        float extent = std::max({ size.x, size.y, size.z });
        float s = extent > 0.0f ? targetSize / extent : 1.0f;
        glm::vec3 pivot((m_Min.x + m_Max.x) * 0.5f, m_Min.y, (m_Min.z + m_Max.z) * 0.5f);
        return glm::scale(glm::mat4(1.0f), glm::vec3(s)) * glm::translate(glm::mat4(1.0f), -pivot);
    }

    glm::mat4 Model::GetNormalizeMatrix(float targetSize) const {
        glm::vec3 size = m_Max - m_Min;
        float extent = std::max({ size.x, size.y, size.z });
        float s = extent > 0.0f ? targetSize / extent : 1.0f;
        glm::vec3 center = (m_Min + m_Max) * 0.5f;
        return glm::scale(glm::mat4(1.0f), glm::vec3(s)) * glm::translate(glm::mat4(1.0f), -center);
    }

} // namespace Engine