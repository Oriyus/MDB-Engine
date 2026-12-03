#pragma once
#include "Renderer/Material.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class Mesh;
    class Renderable;
    class Scene;

    // What a terrain brush does (Editor/src/TerrainEditor; TerrainData::ApplyBrush)
    // Add: Amount metres at the centre (times the falloff), at once, not per second (scripts: craters, mounds).
    // Hole / Fill: cut a hole through the terrain where the brush weight is over one half / close it again.
    enum class TerrainBrushMode { Raise, Lower, Smooth, Flatten, Noise, Paint, Add, Hole, Fill };

    // One stroke step. Radius and the centre are in the terrain entity's own metres (X/Z, centred on it).
    struct TerrainBrush {
        TerrainBrushMode Mode = TerrainBrushMode::Raise;
        float Radius = 4.0f;          // metres
        float Strength = 0.5f;        // 0..1
        float Falloff = 0.6f;         // 0 = a hard edge, 1 = soft all the way from the centre
        float Target = 0.0f;          // Flatten: the height to level to (metres, the entity's space)
        int   Layer = 0;              // Paint: which layer (0..3)
        float NoiseScale = 3.0f;      // Noise: feature size in metres
        uint32_t Seed = 1;            // Noise
        float Amount = 0.0f;          // Add: metres at the centre (negative digs)
    };

    // Fractal noise for TerrainData::Generate
    struct TerrainNoise {
        float Height = 8.0f;          // metres from the lowest to the highest point
        float FeatureSize = 24.0f;    // metres: the size of the largest hills
        int   Octaves = 5;
        float Roughness = 0.5f;       // how much each smaller octave adds (persistence)
        float Ridges = 0.0f;          // 0 = round hills, 1 = sharp ridges (folded noise)
        uint32_t Seed = 1;
        bool  Add = false;            // add to the current heights instead of replacing them
    };

    // A heightmap terrain's data: heights (a square grid of Resolution^2 samples over the component's Size) and
    // paint weights (RGBA8 per texel = layers 0..3, SplatResolution^2 over the same area). It is shared by
    // snapshots (undo, Play): the editor copies it before every stroke, so a copy never changes under them.
    // Copies share the chunk meshes until they change (copy on write per chunk).
    // Stored in <Assets>/<DataPath> (".terrain": a small header, float heights, then the weights; Save / Load).
    // The surface between samples is two triangles per grid square split along (x, z) -> (x+1, z+1), the same as
    // Jolt's height field, so what is drawn, what HeightAt says and what bodies stand on agree.
    class TerrainData {
    public:
        static constexpr uint32_t ChunkQuads = 32;       // grid squares per chunk side (one mesh and draw each)
        static constexpr uint32_t MinResolution = 33, MaxResolution = 1025;

        explicit TerrainData(uint32_t resolution = 129, float height = 0.0f);
        TerrainData(const TerrainData& other);           // CPU data copied, chunk meshes shared until they change
        TerrainData& operator=(const TerrainData&) = delete;
        ~TerrainData();

        uint32_t Resolution() const { return m_Res; }
        uint32_t SplatResolution() const { return m_SplatRes; }
        static uint32_t SplatResolutionFor(uint32_t resolution);

        // ---- heights (metres, in the entity's space; row-major, z * Resolution + x)
        const std::vector<float>& Heights() const { return *m_Heights; }
        float At(int x, int z) const;                    // clamped to the grid
        void Set(int x, int z, float h);                 // marks it changed
        // The surface height at a point in the entity's X/Z (metres, centred on it). False outside the terrain.
        bool HeightAt(const glm::vec2& size, float x, float z, float& h) const;
        glm::vec3 NormalAt(const glm::vec2& size, float x, float z) const;   // the entity's space, unit length
        float MinHeight() const;
        float MaxHeight() const;

        // ---- paint (weights 0..255 per layer, summing to 255)
        const std::vector<uint8_t>& Splat() const { return *m_Splat; }
        // The weights at a point (u, v = 0..1 over the area), bilinear, summing to 1
        glm::vec4 WeightsAt(float u, float v) const;

        // ---- holes: per height sample; every triangle with a hole sample at a corner is gone (drawn, bodies, rays,
        // HeightAt, grass), the same rule as Jolt's height field. None by default (no memory used).
        bool HasHoles() const { return m_Holes != nullptr; }
        bool HoleAt(int x, int z) const;                 // a sample; false off the grid
        void SetHole(int x, int z, bool hole);
        void ClearHoles();
        const std::vector<uint8_t>* Holes() const { return m_Holes.get(); }   // null when there are none

        // ---- differences from another terrain of the same resolution: the smallest rectangle of samples whose height
        // or hole differs, and of paint texels that differ (save games store only what was sculpted at run time).
        // An empty rectangle has z < x.
        struct Patch {
            glm::ivec4 Rect{ 0, 0, -1, -1 };          // samples x0, z0, x1, z1 (inclusive)
            std::vector<float> Heights;               // the rectangle, row-major
            std::vector<uint8_t> Holes;               // the same, 1 = hole; empty = no holes in it on either side
            glm::ivec4 SplatRect{ 0, 0, -1, -1 };     // paint texels
            std::vector<uint8_t> Splat;               // RGBA8
            bool Empty() const { return Rect.z < Rect.x && SplatRect.z < SplatRect.x; }
        };
        bool PatchFrom(const TerrainData& base, Patch& out) const;   // false: the resolutions differ
        bool ApplyPatch(const Patch& patch);                          // false: it doesn't fit (nothing changed)

        // ---- what changed since the last call (samples, inclusive): physics rebuilds that part, navigation re-bakes it.
        // False if nothing changed. Any copy starts with what its original had pending.
        bool TakeEditRect(glm::ivec4& rect) const;

        // ---- editing. Marks what changed (chunks to rebuild, paint to upload) and bumps Revision.
        void ApplyBrush(const TerrainBrush& brush, const glm::vec2& size, const glm::vec2& centre, float dt);
        void Generate(const TerrainNoise& noise, const glm::vec2& size);
        void Fill(float height);                         // flat at this height
        void FillPaint(int layer);                       // everything painted with one layer
        // Paint by the shape of the ground: steepLayer where it is steeper than steepDegrees, lowLayer below lowHeight,
        // highLayer above highHeight, baseLayer elsewhere (-1 = not used), with soft edges (about 6 degrees / 1 m)
        struct AutoPaintRules {
            int BaseLayer = 0;
            int SteepLayer = 2;  float SteepDegrees = 32.0f;
            int LowLayer = 3;    float LowHeight = 0.5f;
            int HighLayer = -1;  float HighHeight = 20.0f;
        };
        void AutoPaint(const glm::vec2& size, const AutoPaintRules& rules);
        // Heights from an image (8 or 16 bit grey; resampled to this resolution): black = low, white = low + range
        bool ImportHeightmap(const std::string& imagePath, float low, float range, std::string* error = nullptr);
        // A copy at another resolution (heights and paint resampled)
        std::shared_ptr<TerrainData> Resampled(uint32_t resolution) const;

        // Bumped by every change. Hash() is of the contents (cached per revision): scene JSON writes it, so the
        // editor's undo history sees terrain edits and the save game diff sees nothing when nothing changed.
        uint64_t Revision() const { return m_Revision; }
        uint64_t Hash() const;

        // ---- ray test in the entity's space (direction need not be unit length). t along the direction.
        // throughHoles false: holes count as ground (the editor's brush can reach a hole to fill it)
        bool Raycast(const glm::vec2& size, const glm::vec3& origin, const glm::vec3& direction, float maxT, float& t, bool throughHoles = true) const;

        // ---- rendering (GL thread): rebuild the chunks that changed and upload changed paint
        // Levels of detail: level k draws every 2^k-th sample (0 = all, at most MaxLodLevels - 1 = every 16th) from the
        // chunk's own full-resolution vertices, through index lists shared by every chunk of that shape. Neighbours
        // differ by at most one level, and the finer side folds its odd edge vertices onto the coarser one's (Mask:
        // bit 0 = the -X edge, 1 = +X, 2 = -Z, 3 = +Z), so there are no cracks. Part = the variant to draw.
        static constexpr int MaxLodLevels = 5;
        struct Chunk {
            std::shared_ptr<Renderable> Geometry;
            glm::vec3 Min{ 0.0f }, Max{ 0.0f };
            float Error[MaxLodLevels] = {};      // the most a level's surface is off the full one (metres, the entity's Y)
            uint8_t Levels = 1;                  // how many levels this chunk's shape allows
            uint8_t Level = 0, Mask = 0;         // runtime: drawn with these (SelectLods)
            bool LevelChanged = false;           // SelectLods changed Level or Mask this frame
            // Geomorphing (SelectLods with morphing on): the vertices this level drops next (those of level Level but
            // not Level + 1) slide onto the coarser surface by Morph (0..1) before the chunk goes coarser, and start
            // there when it goes finer, so a level change never pops. Wanted = the level the error asks for.
            float Morph = 0.0f;
            uint8_t Wanted = 0;
            float Drawn[5] = {};                 // what it was drawn with: the -X, +X, -Z, +Z edges' factors, the inside's
            int Part() const { return Level * 16 + Mask; }
        };
        void UpdateGPU(const glm::vec2& size);
        const std::vector<Chunk>& Chunks() const { return m_Chunks; }
        // Pick each chunk's level for this frame: the coarsest whose error, seen from eye (the entity's space) through
        // pixelsPerMetre (pixels a metre at 1 m distance covers, height-scaled by heightScale), stays within maxPixels
        // (going coarser needs 80% of it, so a level doesn't flicker at the edge). maxPixels <= 0: always full detail.
        // Then neighbours are kept within one level and the stitch masks set. Returns how many chunks are coarser than 0.
        // dt > 0 and morph: levels change only once the morph allows it (geomorphing, MorphSeconds per level); else at once.
        static constexpr float MorphSeconds = 0.2f;
        uint32_t SelectLods(const glm::vec3& eye, const glm::vec3& axisScale, float pixelsPerMetre, float maxPixels,
                            float dt = 0.0f, bool morph = false);
        uint32_t MorphingChunks() const { return m_Morphing; }      // chunks whose morph moved in the last SelectLods
        // The surface as drawn now (levels and morphs of the last SelectLods), at a point of the entity's space; false
        // off the terrain or before it was drawn. Exact at the samples the chunk's level keeps.
        bool DrawnHeight(const glm::vec2& size, float x, float z, float& height) const;
        uint32_t ChunksPerSide() const { return m_ChunksPerSide; }
        uint32_t SplatTexture() const;                   // GL texture (RGBA8, linear), 0 before UpdateGPU
        TerrainMaterial Material;                        // filled each frame by Scene::BuildDrawList (DrawBatch::Terrain)
        uint64_t DrawnRevision = ~0ull;                  // Scene::BuildDrawList: the revision drawn last frame

        // ---- files
        bool Save(const std::string& path) const;        // written to a temporary file, then renamed
        static std::shared_ptr<TerrainData> Load(const std::string& path, std::string* error = nullptr);

    private:
        void MarkHeights(int x0, int z0, int x1, int z1);   // samples changed (inclusive)
        void MarkSplat(int x0, int z0, int x1, int z1);     // texels changed (inclusive)
        void MarkAll();
        float SampleHeight(float gx, float gz) const;       // grid coordinates, the triangles' surface

        uint32_t m_Res = 0, m_SplatRes = 0;
        // Shared with copies until one of them changes it (copy on write): a sculpt stroke copies only the heights,
        // a paint stroke only the weights, so undo steps stay small
        std::shared_ptr<std::vector<float>> m_Heights;
        std::shared_ptr<std::vector<uint8_t>> m_Splat;
        void OwnHeights() { if (m_Heights.use_count() > 1) m_Heights = std::make_shared<std::vector<float>>(*m_Heights); }
        void OwnSplat() { if (m_Splat.use_count() > 1) m_Splat = std::make_shared<std::vector<uint8_t>>(*m_Splat); }
        std::shared_ptr<std::vector<uint8_t>> m_Holes;      // per sample, 1 = hole; null = none (copy on write too)
        void OwnHoles();
        bool ChunkHasHoles(int sx, int sz, int qx, int qz) const;
        mutable glm::ivec4 m_EditRect{ 0 };                 // TakeEditRect: samples changed since the last call
        mutable bool m_EditPending = false;
        uint64_t m_Revision = 1;
        mutable uint64_t m_HashRevision = 0, m_Hash = 0;
        mutable uint64_t m_RangeRevision = 0;
        mutable float m_Min = 0.0f, m_Max = 0.0f;

        // GPU side
        std::vector<Chunk> m_Chunks;
        uint32_t m_ChunksPerSide = 0;
        // Geomorph factors of the edges between chunks (shared by both sides, so no cracks): m_EdgeX[cz * (n + 1) + cx]
        // = the edge on chunk cx's -X side, m_EdgeZ[cz * n + cx] = the one on chunk cz's -Z side
        std::vector<float> m_EdgeX, m_EdgeZ;
        uint32_t m_Morphing = 0;
        // A sample's morph: the level it goes at (dropped going from it to the next; 99 = never) and how far its height
        // and normal move to lie on that next level's surface
        int MorphTarget(int x, int z, float& dh, glm::vec3* dn = nullptr, float dx = 1.0f, float dz = 1.0f) const;
        glm::vec3 SampleNormal(int x, int z, float dx, float dz) const;
        std::vector<uint8_t> m_ChunkDirty;                  // per chunk
        glm::vec2 m_BuiltSize{ 0.0f };
        struct GLTexture;
        std::shared_ptr<GLTexture> m_SplatTex;              // shared by copies until one of them paints
        bool m_SplatOwned = false;
        bool m_SplatDirty = true;
        glm::ivec4 m_SplatRect{ 0 };                        // dirty texels: x0, z0, x1, z1 (inclusive)
    };

    // The world-space surface under a point of the first terrain that covers it (any rotation and scale of the
    // terrain entity). False if no terrain is there. normal: optional, world space.
    bool TerrainSurfaceAt(Scene& scene, float x, float z, float& y, glm::vec3* normal = nullptr);
    // A hash of every terrain's placement, size and contents (the grass scatters again when it changes)
    uint64_t TerrainsHash(Scene& scene);

} // namespace Engine
