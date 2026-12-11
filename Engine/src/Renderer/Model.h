#pragma once
#include "Renderer/Material.h"
#include "Renderer/Mesh.h"
#include "Renderer/Renderable.h"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct aiScene;   // assimp (global namespace)
namespace Assimp { class Importer; }

namespace Engine {

    class Model : public Renderable {
    public:
        // Time spent in model constructors so far (file parsing and GPU upload; nested ones counted once): load logs
        static double LoadSeconds() { return s_LoadSeconds; }
        static inline double s_LoadSeconds = 0.0;
        static inline int s_LoadDepth = 0;
        explicit Model(const std::string& path);
        // What the constructor does to a fresh import before reading it (flatten a file without bones or tagged
        // levels), callable on any thread: AssetPrefetch does it on its workers. Marks the importer as done.
        static void FlattenImport(Assimp::Importer& importer, const std::string& path);

        void Draw() const override;                       // everything, ignoring materials
        void DrawInstanced(uint32_t count) const override;
        void DrawSubmeshInstanced(uint32_t i, uint32_t count) const override;
        bool GetPartVertices(int32_t part, std::vector<Vertex>& vertices, std::vector<uint32_t>& indices) const override;
        bool IsValid() const { return !m_Submeshes.empty(); }

        uint32_t SubmeshCount() const override { return (uint32_t)m_Submeshes.size(); }
        void DrawSubmesh(uint32_t i) const override;
        const Material* GetSubmeshMaterial(uint32_t i) const override;

        bool HasTexturedMaterials() const;
        void GetLocalBounds(glm::vec3& mn, glm::vec3& mx) const override { mn = m_Min; mx = m_Max; }
        // The file's collision mesh if it has one (nodes named UCX_* / *_COL or with glTF extras "collision"), else
        // the drawn geometry. Used by Convex hull / Mesh colliders and grass footprints.
        void GetCollisionGeometry(std::vector<glm::vec3>& positions, std::vector<uint32_t>& indices) const override {
            if (!m_CollisionIndices.empty()) {
                const uint32_t base = (uint32_t)positions.size();
                positions.insert(positions.end(), m_CollisionPositions.begin(), m_CollisionPositions.end());
                for (uint32_t i : m_CollisionIndices) indices.push_back(base + i);
                return;
            }
            for (const auto& s : m_Submeshes) s.Geometry->GetCollisionGeometry(positions, indices);
        }
        bool HasCollisionMesh() const { return !m_CollisionIndices.empty(); }
        // Vegetation: the vertices carry wind weights from COLOR_0 (Vertex::Wind); its levels of detail do too
        bool HasVertexWind() const override { return m_VertexWind; }
        // A submesh, or the whole model when it has only one (each submesh is a Mesh)
        bool GetIndexedDraw(int32_t part, IndexedDraw& out) const override;
        // How the file's COLOR_0 was read: Tint (architecture), Wind (vegetation) or Ignored (none / other category)
        enum class VertexColorUse { Ignored, Tint, Wind };

        // Levels of detail inside the file (nodes named *_LOD<n>, or glTF extras "lod": n). This model is the finest
        // level (with the meshes no level claims); Lod(1) .. Lod(LodCount()) are the coarser ones, in the same space
        // and with the same materials. They are named "model:<path>#lod<k>" in scene files (ResourceLibrary).
        // LodDistance(k): the file's switch distance hint (extras "lod_distance", file units), 0 = none.
        uint32_t LodCount() const { return (uint32_t)m_Lods.size(); }
        const std::shared_ptr<Model>& Lod(uint32_t k) const { return m_Lods[k - 1]; }
        float LodDistance(uint32_t k) const { return k >= 1 && k <= m_LodDistances.size() ? m_LodDistances[k - 1] : 0.0f; }
        // Generated levels of detail: a coarser copy, every submesh simplified to `percent` % of its triangles
        // (Renderer/MeshSimplify), sharing the materials, the skeleton and the kind of vertex data. Made on first use
        // and kept; ResourceLibrary names it "model:<path>#simplify<percent>". Null outside 1..99 or with nothing to
        // simplify. A model of several submeshes keeps their open edges where they are (no cracks between parts).
        std::shared_ptr<Model> Simplified(int percent) const;
        const std::map<int, std::shared_ptr<Model>>& SimplifiedLevels() const { return m_Simplified; }
        float SimplifyError() const { return m_SimplifyError; }       // of a simplified copy: the deviation reached,
                                                                      // as a share of the model's size
        double SimplifySeconds() const { return m_SimplifySeconds; }  // how long making it took
        bool SimplifiedFromCache() const { return m_FromCache; }       // of a simplified copy: read from Library/MeshCache
        void ForgetSimplified() const { m_Simplified.clear(); }      // made again on the next Simplified (users keep theirs)
        // Disk cache of generated levels (Library/MeshCache, set by ResourceLibrary; "" = off): a level is read from
        // there when the model has a CacheKey, else made and written there
        static void SetCacheDir(const std::string& dir);
        void SetCacheKey(uint64_t key) { m_CacheKey = m_CacheSource = key; }   // the file's key (DiskCache::FileKey)
        uint64_t CacheKey() const override { return m_CacheKey; }
        uint64_t CacheSource() const override { return m_CacheSource; }
        uint32_t TriangleCount() const override {
            uint32_t n = 0;
            for (const auto& s : m_Submeshes) n += s.Geometry->TriangleCount();
            return n;
        }

        // Matrix that centers the model on the origin and scales its largest side to targetSize
        glm::mat4 GetNormalizeMatrix(float targetSize) const;
        // The same scale, but standing on the origin: centred on x/z, the lowest point at y = 0 (characters, props)
        glm::mat4 GetGroundedMatrix(float targetSize) const;
        // Kit pieces (a model in a folder holding kit.json, set by ResourceLibrary) are already in metres with their
        // own pivot, so they snap together: placing one keeps the file's size and origin
        bool NativeSize = false;
        // How the editor places the model: identity for kit pieces, else GetGroundedMatrix(targetSize)
        glm::mat4 GetPlacementMatrix(float targetSize) const { return NativeSize ? glm::mat4(1.0f) : GetGroundedMatrix(targetSize); }

        // ---- skeletal animation (models whose meshes have bones)
        // A node's local placement in a pose. A pose is one NodePose per skeleton node.
        struct NodePose {
            glm::vec3 T{ 0.0f };
            glm::quat R{ 1.0f, 0.0f, 0.0f, 0.0f };
            glm::vec3 S{ 1.0f };
        };
        bool IsSkinned() const { return !m_Bones.empty(); }
        uint32_t BoneCount() const { return (uint32_t)m_Bones.size(); }
        const std::vector<std::string>& AnimationNames() const { return m_ClipNames; }
        int FindAnimation(const std::string& name) const;   // -1 if there is none by that name
        float AnimationDuration(int clip) const;            // seconds (0 for -1)
        // The pose at `time` seconds into a clip (clip -1: the rest pose). Nodes the clip doesn't
        // animate keep their rest placement.
        void SamplePose(int clip, float time, std::vector<NodePose>& pose) const;
        // Bone matrices for the shader (u_Bones): model space, one per bone
        void PoseToPalette(const std::vector<NodePose>& pose, std::vector<glm::mat4>& palette) const;
        // The same in two steps: each node in model space, then the bone matrices (IK edits in between)
        void PoseToGlobals(const std::vector<NodePose>& pose, std::vector<glm::mat4>& globals) const;
        void GlobalsToPalette(const std::vector<glm::mat4>& globals, std::vector<glm::mat4>& palette) const;
        int NodeParent(int node) const { return node >= 0 && node < (int)m_Nodes.size() ? m_Nodes[node].Parent : -1; }
        const std::vector<glm::mat4>& RestPalette() const { return m_RestPalette; }   // for a model nobody animates
        // Skeleton nodes, for animation layer masks: names (parents first), lookup, and a node's subtree
        std::vector<std::string> NodeNames() const;
        int FindNode(const std::string& name) const;      // -1 if missing
        void SubtreeMask(int root, std::vector<uint8_t>& mask) const;   // 1 for root and its descendants
        // Root motion: the topmost node a clip translates (-1: none), that node's translation at a time,
        // and the rest transform of its parent chain (node space -> model space)
        int RootMotionNode(int clip) const;
        glm::vec3 SampleNodeTranslation(int clip, int node, float time) const;
        glm::mat4 ParentRestGlobal(int node) const;
        // For fitting ragdolls: the number of skeleton nodes, whether a node is a bone (moves vertices), and a sample of the
        // skinned vertices (at most about 16k, evenly spread) at rest in model space with the node that moves each most
        struct SkinSample { glm::vec3 Position{ 0.0f }; int Node = 0; };
        int NodeCount() const { return (int)m_Nodes.size(); }
        bool IsBoneNode(int node) const;
        const std::vector<SkinSample>& SkinSamples() const { return m_SkinSamples; }
        // ---- bone fit: a turn of the mesh a bone carries about the bone's head, in the bone's own axes (degrees, XYZ
        // Euler). The bone itself doesn't move (its animation, anything attached to it), only its vertices: a hand
        // turned to close round the weapon it holds. Kept in <model name>.bones.json beside the model,
        // { "fits": { "hand_R": [x, y, z], ... } }, which ResourceLibrary::LoadModel reads; the Inspector's preview
        // edits it. A change is live for everything drawing the model.
        std::vector<std::string> BoneNames() const;                       // the skeleton nodes that are bones
        glm::vec3 BoneFit(const std::string& bone) const;                 // degrees (0 when none)
        void SetBoneFit(const std::string& bone, const glm::vec3& degrees);
        const std::map<std::string, glm::vec3>& BoneFits() const { return m_BoneFits; }
        void SetBoneFits(const std::map<std::string, glm::vec3>& fits);   // all at once (the others cleared)
        bool LoadBoneFits(const std::string& file);                       // false: no file, or unreadable (logged)
        bool SaveBoneFits(const std::string& file, std::string* error = nullptr) const;   // no fits: the file is removed
        static std::string BoneFitFile(const std::string& modelFile);     // Models/Rig.glb -> Models/Rig.bones.json
        // Add the clips of another file made for the same skeleton (an animation-only .glb / .fbx): channels are
        // matched to this model's nodes by name (others are left out, with a warning); a clip named like one
        // already here is skipped. Returns how many were added (0 and *error on failure). ResourceLibrary does
        // this for the files a <model name>.clips.json beside the model lists.
        // retarget: when most of the file's channels name bones this model doesn't have, its clips are retargeted
        // (RetargetClipsFrom with automatic bone matching) instead of being dropped
        int AddClipsFrom(const std::string& path, std::string* error = nullptr, bool retarget = true);

        // ---- retargeting: clips made for another skeleton, baked into clips of this one. Bones are matched by name, then
        // by humanoid body part (HumanoidPart; chains such as the spine spread over each other), then Map overrides. Each
        // matched bone takes the world-space turn its source bone makes from its rest pose (so rigs whose bones point
        // different ways still match), turned by the difference between the two rigs' rest frames (up = hips to head,
        // side = right to left arm or leg); the topmost matched bone also moves, scaled by the ratio of the hip heights.
        // Unmatched bones keep their rest placement. Both rest poses should be alike (T-pose with T-pose).
        struct RetargetOptions {
            std::vector<std::pair<std::string, std::string>> Map;   // source bone -> this model's bone ("" target: not driven)
            bool AutoMap = true;                // match the others by name and body part
            std::string Prefix;                 // put before the new clips' names
            std::vector<std::string> Only;      // only these clips (empty: all)
            float Fps = 30.0f;                  // baked keys per second
            bool MapOnly = false;               // work out the bone map (report) without adding clips
        };
        struct RetargetReport {
            std::vector<std::pair<std::string, std::string>> Map;   // source -> target, for every matched bone
            std::vector<std::string> Unmapped;  // this model's bones nothing drives
            float HeightRatio = 1.0f;           // this rig's hip height / the source's
            int Clips = 0;
        };
        int RetargetClipsFrom(const std::string& path, const RetargetOptions& options, std::string* error = nullptr,
                              RetargetReport* report = nullptr);
        // A bone name's humanoid body part: "hips", "spine", "neck", "head", and sided "shoulder", "upperarm", "forearm",
        // "hand", "thigh", "shin", "foot", "toe" + ".l" / ".r"; "" for anything else (fingers, end bones, props)
        static std::string HumanoidPart(const std::string& bone);

        // ---- blend shapes (morph targets: glTF targets, FBX blend shapes). A model with any is loaded like an animated
        // one (its node tree kept, rigid parts following their node). Targets are named across the whole model (one
        // name = one target, whichever submeshes have it). Each part keeps the deltas of the targets it has, in one GL
        // storage buffer per model: part data at Base, slot s of vertex v = Base + (s x Vertices + v) x 2 (position,
        // normal; vec4s). lit.vert / shadow.vert add up to 8 of them before skinning (Scene.cpp SetMorph).
        uint32_t MorphCount() const { return (uint32_t)m_MorphNames.size(); }
        const std::vector<std::string>& MorphNames() const { return m_MorphNames; }
        int FindMorph(const std::string& name) const;      // -1 if missing
        float MorphDefault(int target) const { return target >= 0 && target < (int)m_MorphDefaults.size() ? m_MorphDefaults[target] : 0.0f; }
        struct MorphPart { uint32_t Base = 0, Vertices = 0; std::vector<int> Slot; };   // Slot[target]: -1 = not in this part
        const MorphPart* MorphPartOf(int32_t part) const;  // part -1: the only submesh; null when it has no targets
        uint32_t MorphBuffer() const { return m_MorphBuffer ? *m_MorphBuffer : 0; }
        // The weights a clip animates at `time` into `weights` (sized MorphCount; targets it doesn't animate are left as
        // they are). False when the clip animates none.
        bool SampleMorphs(int clip, float time, std::vector<float>& weights) const;
        bool ClipHasMorphs(int clip) const { return clip >= 0 && clip < (int)m_Clips.size() && !m_Clips[clip].Morphs.empty(); }

    private:
        Model() = default;                 // a level of detail, filled by the file's Model
        std::vector<std::shared_ptr<Model>> m_Lods;
        mutable std::map<int, std::shared_ptr<Model>> m_Simplified;
        float m_SimplifyError = 0.0f;
        double m_SimplifySeconds = 0.0;
        bool m_FromCache = false;
        uint64_t m_CacheKey = 0, m_CacheSource = 0;
        bool ReadLevel(const std::vector<uint8_t>& data, float& error);   // a cached level into this (empty) model
        std::vector<float> m_LodDistances;
        std::vector<glm::vec3> m_CollisionPositions;
        std::vector<uint32_t> m_CollisionIndices;

        struct Submesh {
            std::unique_ptr<Mesh> Geometry;
            uint32_t MaterialIndex = 0;
        };
        std::vector<Submesh> m_Submeshes;
        std::vector<Material> m_Materials;
        bool m_VertexWind = false;
        glm::vec3 m_Min{ 0.0f }, m_Max{ 0.0f };
        void LoadSkinned(const aiScene* scene, VertexColorUse colors);
        // Morphs: per target the part has, (model target, 2 x vertices vec4: position delta, normal delta)
        struct PendingSkinned { std::vector<SkinnedVertex> Vertices; std::vector<uint32_t> Indices; uint32_t Material = 0;
                                std::vector<std::pair<int, std::vector<glm::vec4>>> Morphs; };
        void FinishSkinned(std::vector<PendingSkinned>& pending);   // rest pose, GPU meshes, bounds
        int AppendClips(const aiScene* scene, const std::function<int(const char*)>& nodeOf, bool skipExisting,
                        int* dropped = nullptr);

        struct SkeletonNode { std::string Name; int Parent = -1; NodePose Rest; };   // parents come first
        struct Bone { int Node = 0; glm::mat4 Offset{ 1.0f }; };   // offset: model space -> bone space at rest
        struct Channel {
            int Node = 0;
            std::vector<std::pair<float, glm::vec3>> T, S;
            std::vector<std::pair<float, glm::quat>> R;
        };
        // A node's blend-shape weights over time: Weights[key x Targets.size() + j] for model target Targets[j]
        struct MorphChannel { std::vector<int> Targets; std::vector<float> Times, Weights; };
        struct Clip { float Duration = 0.0f; std::vector<Channel> Channels; std::vector<MorphChannel> Morphs; };
        std::vector<std::string> m_MorphNames;
        std::vector<float> m_MorphDefaults;
        std::vector<MorphPart> m_MorphParts;                   // one per submesh (empty Slot: none)
        std::shared_ptr<uint32_t> m_MorphBuffer;               // GL buffer (deleted with the last copy)
        std::unordered_map<std::string, std::vector<int>> m_MorphNodes;   // node name -> its mesh's targets (morph channels)
        int MorphTarget(const std::string& name, float def);  // find or add
        std::vector<SkeletonNode> m_Nodes;
        std::vector<Bone> m_Bones;
        std::vector<glm::mat4> m_BaseOffsets;                  // each bone's Offset as the file has it (before fits)
        std::map<std::string, glm::vec3> m_BoneFits;           // bone name -> degrees (none zero)
        void ApplyBoneFits();                                  // Offsets, rest palette and the levels, from the fits
        std::vector<Clip> m_Clips;
        std::vector<std::string> m_ClipNames;
        std::vector<glm::mat4> m_RestPalette;
        std::vector<SkinSample> m_SkinSamples;
    };

} // namespace Engine