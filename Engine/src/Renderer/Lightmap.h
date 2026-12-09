#pragma once
// Baked lighting: lightmaps (the indirect light of a level baked into textures on its Static meshes).
//
// A bake (Renderer/LightmapBake, editor and Lua lightmaps.bake) unwraps every geometry that gets one (xatlas: UVs where no two
// triangles overlap, 0..1), gives every object a square of a page (the same unwrap for every object using that geometry,
// placed in its own square), traces the light arriving at each texel (sky, light bounced off lit surfaces, emission; the
// direct light of the sun and lamps stays real-time) and writes it all to one file, Assets/Lightmaps/<scene>.lightmap:
//
//   "MDBLMAP1", uint32 version, uint32 page size, uint32 page count, uint64 world hash (ReflectionProbes::WorldHash: what it
//   was baked from), float texels per metre, int32 samples, int32 bounces, float seconds,
//   uint32 unwraps: { string geometry name, uint32 parts: { uint32 n: n x (uint32 source vertex, float u, float v),
//                     uint32 m: m x uint32 index } }
//   uint32 entries: { uint64 entity ID, uint32 unwrap, int32 page, float scale x, scale y, offset x, offset y }
//   pages: page count x size x size x RGBA half floats (rgb: the mean radiance arriving, ambient intensity included; a: the
//   share of the sun the texel sees, 1 without a sun mask)
//   (version 2) uint32 sun mask, uint32 n, n x (uint64 lamp ID, int32 channel 1..3), uint32 has mask pages, [page count x size x size x RGBA8: rgb
//   = how much of each mask lamp the texel sees]
//   (version 3) uint32 has direction pages, [page count x size x size x RGBA8: the light's mean direction x 0.5 + 0.5]
//   (strings: uint32 length + bytes)
//
// At run time (both platforms) Scene::Lightmaps holds the file; BuildDrawList draws a part that has an entry with a
// LightmapGeometry (the source's vertices re-indexed by the unwrap, plus the lightmap UV at location 11) and puts the square
// in InstanceData::Lightmap (page + 2 in Normal[3].w); lit.frag takes the diffuse ambient light from the page instead of the
// sky / probes / light volumes.
#include "Renderer/Renderable.h"

#include <glm/glm.hpp>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

    class VertexArray;
    class VertexBuffer;

    struct LightmapPart {
        std::vector<uint32_t> Xref;          // per new vertex: the source part's vertex it copies
        std::vector<glm::vec2> Uv;           // per new vertex: the lightmap UV, 0..1 of the geometry's unwrap
        std::vector<uint32_t> Indices;       // into the new vertices
    };
    struct LightmapUnwrap {
        std::string Geometry;                // the geometry's name (ResourceRegistry::GeometryName)
        std::vector<LightmapPart> Parts;     // one per part (Renderable::SubmeshCount, in order)
    };
    struct LightmapEntry {
        uint32_t Unwrap = 0;
        int Page = 0;
        glm::vec4 Rect{ 1.0f, 1.0f, 0.0f, 0.0f };   // the unwrap's 0..1 -> the page: uv x xy + zw
    };

    // The source geometry's vertices re-indexed by an unwrap, plus the lightmap UV (location 11). Materials, bounds and
    // collision come from the source.
    class LightmapGeometry : public Renderable {
    public:
        LightmapGeometry(std::shared_ptr<Renderable> source, const LightmapUnwrap& unwrap);
        ~LightmapGeometry() override;
        bool Valid() const { return m_Valid; }
        const Renderable* Source() const { return m_Source.get(); }

        void Draw() const override;
        void DrawInstanced(uint32_t count) const override;
        void DrawSubmesh(uint32_t i) const override;
        void DrawSubmeshInstanced(uint32_t i, uint32_t count) const override;
        uint32_t SubmeshCount() const override { return (uint32_t)m_Ranges.size(); }
        const Material* GetSubmeshMaterial(uint32_t i) const override { return m_Source->GetSubmeshMaterial(i); }
        void GetLocalBounds(glm::vec3& mn, glm::vec3& mx) const override { m_Source->GetLocalBounds(mn, mx); }
        void GetCollisionGeometry(std::vector<glm::vec3>& p, std::vector<uint32_t>& i) const override { m_Source->GetCollisionGeometry(p, i); }
        uint32_t TriangleCount() const override { return m_IndexCount / 3; }
        bool GetIndexedDraw(int32_t part, IndexedDraw& out) const override;

    private:
        std::shared_ptr<Renderable> m_Source;
        std::unique_ptr<VertexArray> m_VAO;
        std::vector<std::pair<uint32_t, uint32_t>> m_Ranges;   // per part: first index, count
        uint32_t m_IndexCount = 0;
        bool m_Valid = false;
    };

    struct LightmapSet {
        static constexpr uint32_t kVersion = 3;     // 2: the shadowmask, 3: directions (older ones still load)
        int PageSize = 1024, PageCount = 0;
        std::vector<uint16_t> Pages;         // PageCount x PageSize^2 x RGBA half
        std::vector<LightmapUnwrap> Unwraps;
        std::unordered_map<uint64_t, LightmapEntry> Entries;   // by IDComponent
        uint64_t WorldHash = 0;
        float TexelsPerMetre = 0.0f, Seconds = 0.0f;
        int Samples = 0, Bounces = 0;
        // Shadowmask (version 2): how much of the sun each texel sees is the pages' alpha (SunMask; else alpha is 1), and up to
        // three channels of lamps (MaskLamps: IDComponent, channel 1..3; lamps sharing a channel never reach the same texels) are
        // rgb of MaskPages (PageCount x size^2 x RGBA8, after the light pages in
        // Texture()'s layers). lit.frag uses them where the real-time shadow isn't there: past the sun's shadow distance (or
        // with sun shadows off), for a mask lamp without shadow maps this frame.
        bool SunMask = false;
        std::vector<std::pair<uint64_t, int>> MaskLamps;
        std::vector<uint8_t> MaskPages;
        // Directional (version 3): per texel the mean direction the light arrives from, weighted by brightness (rgb = d x 0.5 +
        // 0.5; its length = how one-sided: 0 all round .. 1 one way), RGBA8 like MaskPages, layers after them. lit.frag shades
        // normal-mapped surfaces by how they face it (Renderer/Lightmap.h: DirLayer).
        std::vector<uint8_t> DirPages;

        ~LightmapSet();
        bool Save(const std::string& path, std::string* error = nullptr) const;
        static std::shared_ptr<LightmapSet> Load(const std::string& path, std::string* error = nullptr);

        // GL thread: the pages as one RGBA16F 2D array texture (made on first call)
        uint32_t Texture();
        // The drawing geometry for an entry's unwrap on this source (made once per source; null if the source isn't the one
        // baked: a different vertex count)
        const LightmapGeometry* GeometryFor(uint32_t unwrap, const std::shared_ptr<Renderable>& source);
        // The light at a page texel (tests, lightmaps.texel)
        glm::vec3 Texel(int page, int x, int y) const;
        glm::vec4 Mask(int page, int x, int y) const;   // sun, lamp 1..3 visibility 0..1 (1 where nothing was baked)
        int MaskChannel(uint64_t lightId) const;          // 1..3: the lamp's channel in the mask pages, 0 = none
        int MaskLayers() const { return MaskPages.empty() ? 0 : PageCount; }   // the first mask layer (0 = none)
        int DirLayer() const { return DirPages.empty() ? 0 : PageCount * (MaskPages.empty() ? 1 : 2); }   // the first direction layer (0 = none)

    private:
        uint32_t m_Texture = 0;
        // per (unwrap, source): kept for the set's life, so a draw list's pointer stays good
        struct Built { std::shared_ptr<LightmapGeometry> Geometry; bool Failed = false; };
        std::map<std::pair<uint32_t, const Renderable*>, Built> m_Built;
    };

} // namespace Engine
