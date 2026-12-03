#include "Scene/Terrain.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Renderer/Mesh.h"
#include "Renderer/RenderStats.h"
#include "Renderer/VertexArray.h"
#include "Renderer/Buffer.h"
#include "Core/Log.h"
#include "Runtime/AssetPrefetch.h"
#include <cstring>

#include <glad/glad.h>
#include <stb_image.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <functional>
#include <map>
#include <utility>

namespace Engine {

    namespace {
        constexpr char kMagic[4] = { 'M', 'D', 'B', 'T' };
        constexpr uint32_t kVersion = 2;                  // 2 = 1 + holes (one byte per sample); written as 1 without holes

        // 0..1 weight of a brush at t = distance / radius
        float BrushWeight(float t, float falloff) {
            if (t >= 1.0f) return 0.0f;
            const float inner = 1.0f - std::clamp(falloff, 0.0f, 1.0f);
            if (t <= inner) return 1.0f;
            const float s = (t - inner) / std::max(1.0f - inner, 1e-4f);
            return 1.0f - s * s * (3.0f - 2.0f * s);
        }

        float Hash2(int x, int y, uint32_t seed) {
            uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + seed * 2246822519u;
            h = (h ^ (h >> 13)) * 1274126177u;
            return ((h ^ (h >> 16)) & 0xFFFFFFu) / 16777216.0f;
        }
        // Smooth value noise, 0..1, one feature per unit (quintic fade: no creases between cells)
        float ValueNoise(float px, float py, uint32_t seed) {
            const float fx = std::floor(px), fy = std::floor(py);
            const float tx = px - fx, ty = py - fy;
            const float ux = tx * tx * tx * (tx * (tx * 6.0f - 15.0f) + 10.0f);
            const float uy = ty * ty * ty * (ty * (ty * 6.0f - 15.0f) + 10.0f);
            const int x = (int)fx, y = (int)fy;
            const float a = Hash2(x, y, seed), b = Hash2(x + 1, y, seed), c = Hash2(x, y + 1, seed), d = Hash2(x + 1, y + 1, seed);
            return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uy;
        }
        float Fbm(float x, float y, int octaves, float persistence, float ridges, uint32_t seed) {
            float sum = 0.0f, amp = 1.0f, norm = 0.0f, freq = 1.0f;
            for (int o = 0; o < octaves; o++) {
                float n = ValueNoise(x * freq + o * 17.31f, y * freq - o * 9.17f, seed + (uint32_t)o * 1013u);
                if (ridges > 0.0f) n = n + (1.0f - std::abs(n * 2.0f - 1.0f) - n) * ridges;   // folded: sharp crests
                sum += n * amp;
                norm += amp;
                amp *= persistence;
                freq *= 2.03f;
            }
            return norm > 0.0f ? sum / norm : 0.5f;
        }

        uint64_t Fnv(uint64_t h, const void* data, size_t bytes) {
            const auto* p = static_cast<const uint8_t*>(data);
            size_t i = 0;
            for (; i + 8 <= bytes; i += 8) {               // a word at a time (a 513 terrain is 2 MB)
                uint64_t w;
                std::memcpy(&w, p + i, 8);
                h = (h ^ w) * 0x100000001B3ull;
            }
            for (; i < bytes; i++) h = (h ^ p[i]) * 0x100000001B3ull;
            return h;
        }
    }

    // ---------------------------------------------------------------- GL texture holder
    struct TerrainData::GLTexture {
        uint32_t ID = 0;
        GLTexture() = default;
        GLTexture(const GLTexture&) = delete;
        ~GLTexture() { if (ID) glDeleteTextures(1, &ID); }
    };

    uint32_t TerrainData::SplatResolutionFor(uint32_t resolution) {
        return std::clamp((resolution - 1) * 2, 64u, 1024u);
    }

    TerrainData::TerrainData(uint32_t resolution, float height) {
        m_Res = std::clamp(resolution, MinResolution, MaxResolution);
        m_SplatRes = SplatResolutionFor(m_Res);
        m_Heights = std::make_shared<std::vector<float>>(size_t(m_Res) * m_Res, height);
        m_Splat = std::make_shared<std::vector<uint8_t>>(size_t(m_SplatRes) * m_SplatRes * 4, 0);
        for (size_t i = 0; i < m_Splat->size(); i += 4) (*m_Splat)[i] = 255;   // all layer 0
        MarkAll();
    }

    TerrainData::TerrainData(const TerrainData& o)
        : Material(o.Material), m_Res(o.m_Res), m_SplatRes(o.m_SplatRes), m_Heights(o.m_Heights), m_Splat(o.m_Splat), m_Holes(o.m_Holes), m_EditRect(o.m_EditRect), m_EditPending(o.m_EditPending),
          m_Revision(o.m_Revision), m_HashRevision(o.m_HashRevision), m_Hash(o.m_Hash),
          m_RangeRevision(o.m_RangeRevision), m_Min(o.m_Min), m_Max(o.m_Max),
          m_Chunks(o.m_Chunks), m_ChunksPerSide(o.m_ChunksPerSide), m_EdgeX(o.m_EdgeX), m_EdgeZ(o.m_EdgeZ), m_ChunkDirty(o.m_ChunkDirty), m_BuiltSize(o.m_BuiltSize),
          m_SplatTex(o.m_SplatTex), m_SplatOwned(false), m_SplatDirty(o.m_SplatDirty), m_SplatRect(o.m_SplatRect) {}

    TerrainData::~TerrainData() = default;

    float TerrainData::At(int x, int z) const {
        x = std::clamp(x, 0, (int)m_Res - 1);
        z = std::clamp(z, 0, (int)m_Res - 1);
        return (*m_Heights)[size_t(z) * m_Res + x];
    }

    void TerrainData::Set(int x, int z, float h) {
        if (x < 0 || z < 0 || x >= (int)m_Res || z >= (int)m_Res) return;
        OwnHeights();
        (*m_Heights)[size_t(z) * m_Res + x] = h;
        MarkHeights(x, z, x, z);
    }

    // The surface of the two triangles of a grid square, split along (0,0)-(1,1) like Jolt's height field
    float TerrainData::SampleHeight(float gx, float gz) const {
        const float maxG = (float)(m_Res - 1);
        gx = std::clamp(gx, 0.0f, maxG);
        gz = std::clamp(gz, 0.0f, maxG);
        const int x = std::min((int)gx, (int)m_Res - 2), z = std::min((int)gz, (int)m_Res - 2);
        const float fx = gx - x, fz = gz - z;
        const float h00 = At(x, z), h10 = At(x + 1, z), h01 = At(x, z + 1), h11 = At(x + 1, z + 1);
        if (fx > fz) return h00 + (h10 - h00) * fx + (h11 - h10) * fz;
        return h00 + (h11 - h01) * fx + (h01 - h00) * fz;
    }

    bool TerrainData::HeightAt(const glm::vec2& size, float x, float z, float& h) const {
        const float gx = (x / size.x + 0.5f) * (m_Res - 1), gz = (z / size.y + 0.5f) * (m_Res - 1);
        const float maxG = (float)(m_Res - 1);
        if (!(gx >= 0.0f && gz >= 0.0f && gx <= maxG && gz <= maxG)) return false;
        if (m_Holes) {                                    // the triangle under the point (SampleHeight's split)
            const int x = std::min((int)gx, (int)m_Res - 2), z = std::min((int)gz, (int)m_Res - 2);
            const bool upper = gx - x > gz - z;           // a, b (x+1, z), d   else   a, c (x, z+1), d
            if (HoleAt(x, z) || HoleAt(x + 1, z + 1) || (upper ? HoleAt(x + 1, z) : HoleAt(x, z + 1))) return false;
        }
        h = SampleHeight(gx, gz);
        return true;
    }

    glm::vec3 TerrainData::NormalAt(const glm::vec2& size, float x, float z) const {
        const float dx = size.x / (m_Res - 1), dz = size.y / (m_Res - 1);
        const float gx = (x / size.x + 0.5f) * (m_Res - 1), gz = (z / size.y + 0.5f) * (m_Res - 1);
        const float hl = SampleHeight(gx - 1.0f, gz), hr = SampleHeight(gx + 1.0f, gz);
        const float hb = SampleHeight(gx, gz - 1.0f), hf = SampleHeight(gx, gz + 1.0f);
        return glm::normalize(glm::vec3(-(hr - hl) / (2.0f * dx), 1.0f, -(hf - hb) / (2.0f * dz)));
    }

    float TerrainData::MinHeight() const {
        if (m_RangeRevision != m_Revision) {
            const auto [mn, mx] = std::minmax_element(m_Heights->begin(), m_Heights->end());
            m_Min = *mn; m_Max = *mx;
            m_RangeRevision = m_Revision;
        }
        return m_Min;
    }
    float TerrainData::MaxHeight() const { MinHeight(); return m_Max; }

    glm::vec4 TerrainData::WeightsAt(float u, float v) const {
        const float sx = std::clamp(u * m_SplatRes - 0.5f, 0.0f, (float)m_SplatRes - 1.0f);
        const float sz = std::clamp(v * m_SplatRes - 0.5f, 0.0f, (float)m_SplatRes - 1.0f);
        const int x0 = (int)sx, z0 = (int)sz;
        const int x1 = std::min(x0 + 1, (int)m_SplatRes - 1), z1 = std::min(z0 + 1, (int)m_SplatRes - 1);
        const float fx = sx - x0, fz = sz - z0;
        auto texel = [&](int x, int z) {
            const uint8_t* p = &(*m_Splat)[(size_t(z) * m_SplatRes + x) * 4];
            return glm::vec4(p[0], p[1], p[2], p[3]);
        };
        glm::vec4 w = glm::mix(glm::mix(texel(x0, z0), texel(x1, z0), fx), glm::mix(texel(x0, z1), texel(x1, z1), fx), fz);
        const float sum = w.x + w.y + w.z + w.w;
        return sum > 0.0f ? w / sum : glm::vec4(1, 0, 0, 0);
    }

    // ---------------------------------------------------------------- holes
    bool TerrainData::HoleAt(int x, int z) const {
        if (!m_Holes || x < 0 || z < 0 || x >= (int)m_Res || z >= (int)m_Res) return false;
        return (*m_Holes)[size_t(z) * m_Res + x] != 0;
    }

    void TerrainData::OwnHoles() {
        if (!m_Holes) m_Holes = std::make_shared<std::vector<uint8_t>>(size_t(m_Res) * m_Res, 0);
        else if (m_Holes.use_count() > 1) m_Holes = std::make_shared<std::vector<uint8_t>>(*m_Holes);
    }

    void TerrainData::SetHole(int x, int z, bool hole) {
        if (x < 0 || z < 0 || x >= (int)m_Res || z >= (int)m_Res || HoleAt(x, z) == hole) return;
        OwnHoles();
        (*m_Holes)[size_t(z) * m_Res + x] = hole ? 1 : 0;
        if (!hole && std::find(m_Holes->begin(), m_Holes->end(), 1) == m_Holes->end()) m_Holes.reset();
        MarkHeights(x, z, x, z);
    }

    void TerrainData::ClearHoles() {
        if (!m_Holes) return;
        m_Holes.reset();
        MarkHeights(0, 0, (int)m_Res - 1, (int)m_Res - 1);
    }

    bool TerrainData::ChunkHasHoles(int sx, int sz, int qx, int qz) const {
        if (!m_Holes) return false;
        for (int z = sz; z <= sz + qz; z++)
            for (int x = sx; x <= sx + qx; x++)
                if ((*m_Holes)[size_t(z) * m_Res + x]) return true;
        return false;
    }

    bool TerrainData::PatchFrom(const TerrainData& base, Patch& out) const {
        out = Patch{};
        if (m_Res != base.m_Res || m_SplatRes != base.m_SplatRes) return false;
        const int n = (int)m_Res;
        glm::ivec4 r(n, n, -1, -1);
        const std::vector<float>& a = *m_Heights, & b = *base.m_Heights;
        const bool holes = m_Holes || base.m_Holes;
        for (int z = 0; z < n; z++)
            for (int x = 0; x < n; x++) {
                const size_t i = size_t(z) * n + x;
                if (a[i] != b[i] || (holes && HoleAt(x, z) != base.HoleAt(x, z)))
                    r = glm::ivec4(std::min(r.x, x), std::min(r.y, z), std::max(r.z, x), std::max(r.w, z));
            }
        if (r.z >= r.x) {
            out.Rect = r;
            bool anyHole = false;
            for (int z = r.y; z <= r.w; z++)
                for (int x = r.x; x <= r.z; x++) {
                    out.Heights.push_back(a[size_t(z) * n + x]);
                    const bool h = HoleAt(x, z);
                    out.Holes.push_back(h ? 1 : 0);
                    anyHole = anyHole || h || base.HoleAt(x, z);
                }
            if (!anyHole) out.Holes.clear();
        }
        const int s = (int)m_SplatRes;
        glm::ivec4 q(s, s, -1, -1);
        const std::vector<uint8_t>& p = *m_Splat, & o = *base.m_Splat;
        if (&p != &o)
            for (int z = 0; z < s; z++)
                for (int x = 0; x < s; x++) {
                    const size_t i = (size_t(z) * s + x) * 4;
                    if (std::memcmp(&p[i], &o[i], 4) != 0)
                        q = glm::ivec4(std::min(q.x, x), std::min(q.y, z), std::max(q.z, x), std::max(q.w, z));
                }
        if (q.z >= q.x) {
            out.SplatRect = q;
            for (int z = q.y; z <= q.w; z++)
                out.Splat.insert(out.Splat.end(), p.begin() + (size_t(z) * s + q.x) * 4, p.begin() + (size_t(z) * s + q.z + 1) * 4);
        }
        return true;
    }

    bool TerrainData::ApplyPatch(const Patch& patch) {
        const glm::ivec4 r = patch.Rect, q = patch.SplatRect;
        const bool heights = r.z >= r.x, paint = q.z >= q.x;
        const size_t hn = heights ? size_t(r.z - r.x + 1) * (r.w - r.y + 1) : 0;
        const size_t sn = paint ? size_t(q.z - q.x + 1) * (q.w - q.y + 1) * 4 : 0;
        if (heights && (r.x < 0 || r.y < 0 || r.z >= (int)m_Res || r.w >= (int)m_Res || patch.Heights.size() != hn ||
                        (!patch.Holes.empty() && patch.Holes.size() != hn))) return false;
        if (paint && (q.x < 0 || q.y < 0 || q.z >= (int)m_SplatRes || q.w >= (int)m_SplatRes || patch.Splat.size() != sn)) return false;
        if (heights) {
            OwnHeights();
            const int w = r.z - r.x + 1;
            for (int z = r.y; z <= r.w; z++)
                std::copy_n(patch.Heights.begin() + size_t(z - r.y) * w, w, m_Heights->begin() + size_t(z) * m_Res + r.x);
            if (!patch.Holes.empty()) {
                OwnHoles();
                for (int z = r.y; z <= r.w; z++)
                    std::copy_n(patch.Holes.begin() + size_t(z - r.y) * w, w, m_Holes->begin() + size_t(z) * m_Res + r.x);
                if (std::find(m_Holes->begin(), m_Holes->end(), 1) == m_Holes->end()) m_Holes.reset();
            }
            MarkHeights(r.x, r.y, r.z, r.w);
        }
        if (paint) {
            OwnSplat();
            const size_t w = size_t(q.z - q.x + 1) * 4;
            for (int z = q.y; z <= q.w; z++)
                std::copy_n(patch.Splat.begin() + size_t(z - q.y) * w, w, m_Splat->begin() + (size_t(z) * m_SplatRes + q.x) * 4);
            MarkSplat(q.x, q.y, q.z, q.w);
        }
        return true;
    }

    bool TerrainData::TakeEditRect(glm::ivec4& rect) const {
        if (!m_EditPending) return false;
        rect = m_EditRect;
        m_EditPending = false;
        return true;
    }

    // ---------------------------------------------------------------- change tracking
    void TerrainData::MarkHeights(int x0, int z0, int x1, int z1) {
        m_Revision++;
        if (!m_EditPending) m_EditRect = glm::ivec4(x0, z0, x1, z1);
        else m_EditRect = glm::ivec4(std::min(m_EditRect.x, x0), std::min(m_EditRect.y, z0), std::max(m_EditRect.z, x1), std::max(m_EditRect.w, z1));
        m_EditPending = true;
        // Normals read the neighbours, so the chunks one sample around the change are rebuilt too
        const int n = (int)((m_Res - 1 + ChunkQuads - 1) / ChunkQuads);
        auto first = [](int s) { return s <= (int)ChunkQuads ? 0 : (s - 1) / (int)ChunkQuads; };
        const int cx0 = first(std::max(x0 - 1, 0)), cz0 = first(std::max(z0 - 1, 0));
        const int cx1 = std::min(n - 1, (x1 + 1) / (int)ChunkQuads), cz1 = std::min(n - 1, (z1 + 1) / (int)ChunkQuads);
        if (m_ChunkDirty.size() != size_t(n) * n) m_ChunkDirty.assign(size_t(n) * n, 1);
        for (int cz = cz0; cz <= cz1; cz++)
            for (int cx = cx0; cx <= cx1; cx++) m_ChunkDirty[size_t(cz) * n + cx] = 1;
    }

    void TerrainData::MarkSplat(int x0, int z0, int x1, int z1) {
        m_Revision++;
        if (!m_SplatDirty) m_SplatRect = glm::ivec4(x0, z0, x1, z1);
        else m_SplatRect = glm::ivec4(std::min(m_SplatRect.x, x0), std::min(m_SplatRect.y, z0),
                                      std::max(m_SplatRect.z, x1), std::max(m_SplatRect.w, z1));
        m_SplatDirty = true;
    }

    void TerrainData::MarkAll() {
        MarkHeights(0, 0, (int)m_Res - 1, (int)m_Res - 1);
        MarkSplat(0, 0, (int)m_SplatRes - 1, (int)m_SplatRes - 1);
    }

    uint64_t TerrainData::Hash() const {
        if (m_HashRevision != m_Revision || m_Hash == 0) {
            uint64_t h = 1469598103934665603ull;
            h = Fnv(h, &m_Res, sizeof(m_Res));
            h = Fnv(h, m_Heights->data(), m_Heights->size() * sizeof(float));
            h = Fnv(h, m_Splat->data(), m_Splat->size());
            if (m_Holes) h = Fnv(h, m_Holes->data(), m_Holes->size());
            m_Hash = h ? h : 1;
            m_HashRevision = m_Revision;
        }
        return m_Hash;
    }

    // ---------------------------------------------------------------- editing
    void TerrainData::ApplyBrush(const TerrainBrush& b, const glm::vec2& size, const glm::vec2& c, float dt) {
        const float radius = std::max(b.Radius, 0.01f);
        const float strength = std::clamp(b.Strength, 0.0f, 1.0f);

        if (b.Mode == TerrainBrushMode::Paint) {
            const int layer = std::clamp(b.Layer, 0, 3);
            const float res = (float)m_SplatRes;
            const int x0 = std::max(0, (int)std::floor(((c.x - radius) / size.x + 0.5f) * res - 0.5f));
            const int x1 = std::min((int)m_SplatRes - 1, (int)std::ceil(((c.x + radius) / size.x + 0.5f) * res - 0.5f));
            const int z0 = std::max(0, (int)std::floor(((c.y - radius) / size.y + 0.5f) * res - 0.5f));
            const int z1 = std::min((int)m_SplatRes - 1, (int)std::ceil(((c.y + radius) / size.y + 0.5f) * res - 0.5f));
            if (x0 > x1 || z0 > z1) return;
            OwnSplat();
            for (int z = z0; z <= z1; z++) {
                for (int x = x0; x <= x1; x++) {
                    const glm::vec2 p(((x + 0.5f) / res - 0.5f) * size.x, ((z + 0.5f) / res - 0.5f) * size.y);
                    const float w = BrushWeight(glm::length(p - c) / radius, b.Falloff);
                    if (w <= 0.0f) continue;
                    const float a = std::clamp(w * strength * dt * 8.0f, 0.0f, 1.0f);
                    uint8_t* s = &(*m_Splat)[(size_t(z) * m_SplatRes + x) * 4];
                    if (s[layer] == 255) continue;
                    int q[4], sum = 0;
                    for (int i = 0; i < 4; i++) {
                        const float v = s[i] / 255.0f * (1.0f - a) + (i == layer ? a : 0.0f);
                        q[i] = (int)std::lround(v * 255.0f);
                        sum += q[i];
                    }
                    q[layer] = std::clamp(q[layer] + 255 - sum, 0, 255);
                    // Low strength at a high frame rate can round to no change: always move at least one step
                    if (q[layer] == s[layer] && a > 0.001f) {
                        int big = layer == 0 ? 1 : 0;
                        for (int i = 0; i < 4; i++) if (i != layer && q[i] > q[big]) big = i;
                        if (q[big] > 0) { q[big]--; q[layer]++; }
                    }
                    for (int i = 0; i < 4; i++) s[i] = (uint8_t)q[i];
                }
            }
            MarkSplat(x0, z0, x1, z1);
            return;
        }

        const float g = (float)(m_Res - 1);
        const float dx = size.x / g, dz = size.y / g;
        const int x0 = std::max(0, (int)std::floor(((c.x - radius) / size.x + 0.5f) * g));
        const int x1 = std::min((int)m_Res - 1, (int)std::ceil(((c.x + radius) / size.x + 0.5f) * g));
        const int z0 = std::max(0, (int)std::floor(((c.y - radius) / size.y + 0.5f) * g));
        const int z1 = std::min((int)m_Res - 1, (int)std::ceil(((c.y + radius) / size.y + 0.5f) * g));
        if (x0 > x1 || z0 > z1) return;
        OwnHeights();

        // Raise / lower: metres per second, growing with the brush so big hills take as long as small bumps
        const float rate = strength * std::max(radius, 1.0f) * 0.8f;
        std::vector<float> before;                       // Smooth reads the heights as they were
        if (b.Mode == TerrainBrushMode::Smooth) {
            before.reserve(size_t(x1 - x0 + 3) * (z1 - z0 + 3));
            for (int z = z0 - 1; z <= z1 + 1; z++) for (int x = x0 - 1; x <= x1 + 1; x++) before.push_back(At(x, z));
        }
        const int bw = x1 - x0 + 3;
        if (b.Mode == TerrainBrushMode::Hole || b.Mode == TerrainBrushMode::Fill) {
            const bool hole = b.Mode == TerrainBrushMode::Hole;
            if (!hole && !m_Holes) return;
            bool changed = false;
            for (int z = z0; z <= z1; z++)
                for (int x = x0; x <= x1; x++) {
                    const glm::vec2 p(x * dx - size.x * 0.5f, z * dz - size.y * 0.5f);
                    if (BrushWeight(glm::length(p - c) / radius, b.Falloff) <= 0.5f || HoleAt(x, z) == hole) continue;
                    OwnHoles();
                    (*m_Holes)[size_t(z) * m_Res + x] = hole ? 1 : 0;
                    changed = true;
                }
            if (!changed) return;
            if (!hole && std::find(m_Holes->begin(), m_Holes->end(), 1) == m_Holes->end()) m_Holes.reset();
            MarkHeights(x0, z0, x1, z1);
            return;
        }
        auto old = [&](int x, int z) { return before[size_t(z - z0 + 1) * bw + (x - x0 + 1)]; };

        for (int z = z0; z <= z1; z++) {
            for (int x = x0; x <= x1; x++) {
                const glm::vec2 p(x * dx - size.x * 0.5f, z * dz - size.y * 0.5f);
                const float w = BrushWeight(glm::length(p - c) / radius, b.Falloff);
                if (w <= 0.0f) continue;
                float& h = (*m_Heights)[size_t(z) * m_Res + x];
                switch (b.Mode) {
                case TerrainBrushMode::Raise: h += rate * w * dt; break;
                case TerrainBrushMode::Lower: h -= rate * w * dt; break;
                case TerrainBrushMode::Add: h += b.Amount * w; break;
                case TerrainBrushMode::Smooth: {
                    float sum = 0.0f;
                    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) sum += old(x + i, z + j);
                    h += (sum / 9.0f - h) * std::clamp(w * strength * dt * 15.0f, 0.0f, 1.0f);
                    break;
                }
                case TerrainBrushMode::Flatten:
                    h += (b.Target - h) * std::clamp(w * strength * dt * 6.0f, 0.0f, 1.0f);
                    break;
                case TerrainBrushMode::Noise: {
                    const float scale = std::max(b.NoiseScale, 0.1f);
                    const float n = Fbm(p.x / scale, p.y / scale, 3, 0.5f, 0.0f, b.Seed) * 2.0f - 1.0f;
                    h += n * rate * 0.6f * w * dt;
                    break;
                }
                default: break;
                }
            }
        }
        MarkHeights(x0, z0, x1, z1);
    }

    void TerrainData::Generate(const TerrainNoise& n, const glm::vec2& size) {
        OwnHeights();
        std::vector<float> v(m_Heights->size());
        float mn = 1e30f, mx = -1e30f;
        const float feature = std::max(n.FeatureSize, 0.01f);
        const int octaves = std::clamp(n.Octaves, 1, 10);
        const float dx = size.x / (m_Res - 1), dz = size.y / (m_Res - 1);   // metres per sample
        for (uint32_t z = 0; z < m_Res; z++) {
            for (uint32_t x = 0; x < m_Res; x++) {
                const float f = Fbm(x * dx / feature, z * dz / feature, octaves, std::clamp(n.Roughness, 0.0f, 1.0f),
                                    std::clamp(n.Ridges, 0.0f, 1.0f), n.Seed);
                v[size_t(z) * m_Res + x] = f;
                mn = std::min(mn, f); mx = std::max(mx, f);
            }
        }
        const float range = std::max(mx - mn, 1e-6f);
        for (size_t i = 0; i < v.size(); i++) {
            const float t = (v[i] - mn) / range;          // 0..1 over this terrain
            if (n.Add) (*m_Heights)[i] += (t - 0.5f) * n.Height;
            else       (*m_Heights)[i] = t * n.Height;
        }
        MarkHeights(0, 0, (int)m_Res - 1, (int)m_Res - 1);
    }

    void TerrainData::Fill(float height) {
        OwnHeights();
        std::fill(m_Heights->begin(), m_Heights->end(), height);
        MarkHeights(0, 0, (int)m_Res - 1, (int)m_Res - 1);
    }

    void TerrainData::FillPaint(int layer) {
        layer = std::clamp(layer, 0, 3);
        OwnSplat();
        for (size_t i = 0; i < m_Splat->size(); i += 4)
            for (int k = 0; k < 4; k++) (*m_Splat)[i + k] = k == layer ? 255 : 0;
        MarkSplat(0, 0, (int)m_SplatRes - 1, (int)m_SplatRes - 1);
    }

    void TerrainData::AutoPaint(const glm::vec2& size, const AutoPaintRules& r) {
        OwnSplat();
        const float res = (float)m_SplatRes;
        auto layerOk = [](int l) { return l >= 0 && l < 4; };
        for (uint32_t z = 0; z < m_SplatRes; z++) {
            for (uint32_t x = 0; x < m_SplatRes; x++) {
                const float lx = ((x + 0.5f) / res - 0.5f) * size.x, lz = ((z + 0.5f) / res - 0.5f) * size.y;
                float h = 0.0f;
                HeightAt(size, lx, lz, h);
                const glm::vec3 n = NormalAt(size, lx, lz);
                const float slope = glm::degrees(std::acos(std::clamp(n.y, -1.0f, 1.0f)));
                float w[4] = { 0, 0, 0, 0 };
                float rest = 1.0f;                        // what the base layer gets
                auto take = [&](int layer, float amount) {
                    if (!layerOk(layer) || amount <= 0.0f) return;
                    amount *= rest;
                    w[layer] += amount;
                    rest -= amount;
                };
                // Steep ground first (cliffs stay rock at any height), then low, then high
                take(r.SteepLayer, glm::smoothstep(r.SteepDegrees - 3.0f, r.SteepDegrees + 3.0f, slope));
                take(r.LowLayer, 1.0f - glm::smoothstep(r.LowHeight - 0.5f, r.LowHeight + 0.5f, h));
                take(r.HighLayer, glm::smoothstep(r.HighHeight - 0.5f, r.HighHeight + 0.5f, h));
                if (layerOk(r.BaseLayer)) w[r.BaseLayer] += rest;
                else {                                    // no base layer: the rest goes to whatever is there
                    float s = w[0] + w[1] + w[2] + w[3];
                    if (s <= 0.0f) { w[0] = 1.0f; s = 1.0f; }
                    for (float& v : w) v /= s;
                }
                uint8_t* p = &(*m_Splat)[(size_t(z) * m_SplatRes + x) * 4];
                int q[4], sum = 0, big = 0;
                for (int i = 0; i < 4; i++) { q[i] = (int)std::lround(w[i] * 255.0f); sum += q[i]; if (q[i] > q[big]) big = i; }
                q[big] = std::clamp(q[big] + 255 - sum, 0, 255);
                for (int i = 0; i < 4; i++) p[i] = (uint8_t)q[i];
            }
        }
        MarkSplat(0, 0, (int)m_SplatRes - 1, (int)m_SplatRes - 1);
    }

    bool TerrainData::ImportHeightmap(const std::string& path, float low, float range, std::string* error) {
        int w = 0, h = 0, ch = 0;
        stbi_set_flip_vertically_on_load(false);         // row 0 = the top of the image = -Z
        stbi_us* px = stbi_load_16(path.c_str(), &w, &h, &ch, 1);
        stbi_set_flip_vertically_on_load(true);          // what Texture2D expects
        OwnHeights();
        if (!px) {
            if (error) *error = stbi_failure_reason() ? stbi_failure_reason() : "can't read the image";
            return false;
        }
        for (uint32_t z = 0; z < m_Res; z++) {
            for (uint32_t x = 0; x < m_Res; x++) {
                const float sx = (float)x / (m_Res - 1) * (w - 1), sz = (float)z / (m_Res - 1) * (h - 1);
                const int ix = std::min((int)sx, w - 1), iz = std::min((int)sz, h - 1);
                const int jx = std::min(ix + 1, w - 1), jz = std::min(iz + 1, h - 1);
                const float fx = sx - ix, fz = sz - iz;
                auto P = [&](int a, int b) { return px[size_t(b) * w + a] / 65535.0f; };
                const float v = (P(ix, iz) * (1 - fx) + P(jx, iz) * fx) * (1 - fz) + (P(ix, jz) * (1 - fx) + P(jx, jz) * fx) * fz;
                (*m_Heights)[size_t(z) * m_Res + x] = low + v * range;
            }
        }
        stbi_image_free(px);
        MarkHeights(0, 0, (int)m_Res - 1, (int)m_Res - 1);
        return true;
    }

    std::shared_ptr<TerrainData> TerrainData::Resampled(uint32_t resolution) const {
        auto out = std::make_shared<TerrainData>(resolution);
        const uint32_t r = out->m_Res;
        for (uint32_t z = 0; z < r; z++)
            for (uint32_t x = 0; x < r; x++)
                (*out->m_Heights)[size_t(z) * r + x] = SampleHeight((float)x / (r - 1) * (m_Res - 1), (float)z / (r - 1) * (m_Res - 1));
        const uint32_t s = out->m_SplatRes;
        for (uint32_t z = 0; z < s; z++) {
            for (uint32_t x = 0; x < s; x++) {
                const glm::vec4 w = WeightsAt((x + 0.5f) / s, (z + 0.5f) / s) * 255.0f;
                uint8_t* p = &(*out->m_Splat)[(size_t(z) * s + x) * 4];
                int q[4] = { (int)std::lround(w.x), (int)std::lround(w.y), (int)std::lround(w.z), (int)std::lround(w.w) };
                int big = 0;
                for (int i = 1; i < 4; i++) if (q[i] > q[big]) big = i;
                q[big] = std::clamp(q[big] + 255 - (q[0] + q[1] + q[2] + q[3]), 0, 255);
                for (int i = 0; i < 4; i++) p[i] = (uint8_t)q[i];
            }
        }
        if (m_Holes) {
            out->OwnHoles();
            for (uint32_t z = 0; z < r; z++)
                for (uint32_t x = 0; x < r; x++)
                    (*out->m_Holes)[size_t(z) * r + x] = HoleAt((int)std::lround((float)x / (r - 1) * (m_Res - 1)), (int)std::lround((float)z / (r - 1) * (m_Res - 1))) ? 1 : 0;
        }
        out->MarkAll();
        return out;
    }

    // ---------------------------------------------------------------- ray test
    bool TerrainData::Raycast(const glm::vec2& size, const glm::vec3& o, const glm::vec3& d, float maxT, float& tHit, bool throughHoles) const {
        // Clip to the terrain's box first
        const glm::vec3 bmin(-size.x * 0.5f, MinHeight() - 0.01f, -size.y * 0.5f);
        const glm::vec3 bmax(size.x * 0.5f, MaxHeight() + 0.01f, size.y * 0.5f);
        float t0 = 0.0f, t1 = maxT;
        for (int a = 0; a < 3; a++) {
            if (std::abs(d[a]) < 1e-12f) {
                if (o[a] < bmin[a] || o[a] > bmax[a]) return false;
                continue;
            }
            float ta = (bmin[a] - o[a]) / d[a], tb = (bmax[a] - o[a]) / d[a];
            if (ta > tb) std::swap(ta, tb);
            t0 = std::max(t0, ta);
            t1 = std::min(t1, tb);
            if (t0 > t1) return false;
        }
        const float len = glm::length(d);
        if (len <= 0.0f) return false;
        const float step = 0.4f * std::min(size.x, size.y) / (m_Res - 1) / len;   // under half a grid square
        auto above = [&](float t, float& f) {
            const glm::vec3 p = o + d * t;
            float h;
            const float gx = (p.x / size.x + 0.5f) * (m_Res - 1), gz = (p.z / size.y + 0.5f) * (m_Res - 1);
            const float maxG = (float)(m_Res - 1);
            if (!(gx >= 0.0f && gz >= 0.0f && gx <= maxG && gz <= maxG)) { f = 1.0f; return true; }   // off the edge: counts as above
            if (throughHoles && !HeightAt(size, p.x, p.z, h)) { f = 1.0f; return true; }            // a hole: so does that
            h = SampleHeight(gx, gz);
            f = p.y - h;
            return f >= 0.0f;
        };
        float f;
        if (!above(t0, f)) return false;                 // starts under the surface
        float prev = t0;
        for (float t = t0 + step; ; t += step) {
            const bool last = t >= t1;
            if (last) t = t1;
            if (!above(t, f)) {
                float lo = prev, hi = t;                  // the crossing is in (lo, hi]: halve it down
                for (int i = 0; i < 20; i++) {
                    const float mid = 0.5f * (lo + hi);
                    if (above(mid, f)) lo = mid; else hi = mid;
                }
                tHit = hi;
                return true;
            }
            prev = t;
            if (last) return false;
        }
    }

    // ---------------------------------------------------------------- GPU
    // ---------------------------------------------------------------- chunk levels of detail
    namespace {
        // The index lists of every level and stitch variant for one chunk shape (qx by qz grid squares), shared by all
        // chunks of that shape. Indices are into the chunk's (qx + 1) x (qz + 1) vertices, row by row.
        struct ChunkIndexSet {
            std::shared_ptr<IndexBuffer> Buffer;
            int Levels = 1;
            std::vector<uint32_t> First, Count;       // per variant: level * 16 + mask
            std::vector<uint32_t> Indices;            // a CPU copy (chunks with holes filter level 0 from it)
        };

        int LevelsFor(int qx, int qz) {
            int levels = 1;
            while (levels < TerrainData::MaxLodLevels) {
                const int s = 1 << levels;
                if (qx % s || qz % s) break;
                levels++;
            }
            return levels;
        }

        std::shared_ptr<ChunkIndexSet> IndexSetFor(int qx, int qz) {
            static std::map<std::pair<int, int>, std::weak_ptr<ChunkIndexSet>> cache;   // GL thread only
            auto& slot = cache[{ qx, qz }];
            if (auto set = slot.lock()) return set;
            auto set = std::make_shared<ChunkIndexSet>();
            set->Levels = LevelsFor(qx, qz);
            std::vector<uint32_t> idx;
            const uint32_t row = (uint32_t)qx + 1;
            for (int k = 0; k < set->Levels; k++) {
                const int s = 1 << k, s2 = s * 2;
                // A stitch needs the coarser neighbour's samples along that edge (its length a multiple of 2s)
                const int valid = (qz % s2 == 0 ? 3 : 0) | (qx % s2 == 0 ? 12 : 0);
                for (int variant = 0; variant < 16; variant++) {
                    const int mask = variant & valid;
                    set->First.push_back((uint32_t)idx.size());
                    double area = 0.0;
                    bool flipped = false;
                    auto vert = [&](int x, int z) {
                        // Fold an odd vertex of a stitched edge onto the even one before it (a boundary edge collapse)
                        if (((mask & 1) && x == 0) || ((mask & 2) && x == qx)) z -= z % s2;
                        if (((mask & 4) && z == 0) || ((mask & 8) && z == qz)) x -= x % s2;
                        return glm::ivec2(x, z);
                    };
                    auto tri = [&](glm::ivec2 a, glm::ivec2 b, glm::ivec2 c) {
                        if (a == b || b == c || a == c) return;           // collapsed
                        const double cross = double(b.x - a.x) * (c.y - a.y) - double(b.y - a.y) * (c.x - a.x);
                        area += cross * 0.5;
                        if (cross >= 0.0) flipped = true;                 // every triangle winds the same way (negative here)
                        for (glm::ivec2 p : { a, b, c }) idx.push_back((uint32_t)p.y * row + (uint32_t)p.x);
                    };
                    for (int z = 0; z < qz; z += s)
                        for (int x = 0; x < qx; x += s) {
                            const glm::ivec2 a = vert(x, z), b = vert(x + s, z), c = vert(x, z + s), d = vert(x + s, z + s);
                            tri(a, c, d);                                 // split a-d like Jolt (and the full level)
                            tri(a, d, b);
                        }
                    set->Count.push_back((uint32_t)idx.size() - set->First.back());
                    if (flipped || std::abs(area + double(qx) * qz) > 1e-6)
                        ENGINE_ERROR("Terrain LOD: chunk {}x{} level {} stitch {} doesn't tile its square", qx, qz, k, mask);
                }
            }
            set->Buffer = std::make_shared<IndexBuffer>(idx.data(), (uint32_t)idx.size());
            set->Indices = std::move(idx);
            slot = set;
            return set;
        }

        // A chunk with holes: level 0 only (its 16 stitch variants), leaving out every triangle with a hole sample at a
        // corner (Jolt's rule). Its own set, not shared.
        std::shared_ptr<ChunkIndexSet> HoleIndexSet(const ChunkIndexSet& shared, int qx, const std::function<bool(int, int)>& hole) {
            auto set = std::make_shared<ChunkIndexSet>();
            set->Levels = 1;
            std::vector<uint32_t> idx;
            const uint32_t row = (uint32_t)qx + 1;
            for (int v = 0; v < 16; v++) {
                set->First.push_back((uint32_t)idx.size());
                const uint32_t first = shared.First[v], end = first + shared.Count[v];
                for (uint32_t i = first; i + 2 < end; i += 3) {
                    const uint32_t a = shared.Indices[i], b = shared.Indices[i + 1], c = shared.Indices[i + 2];
                    if (hole(a % row, a / row) || hole(b % row, b / row) || hole(c % row, c / row)) continue;
                    idx.push_back(a); idx.push_back(b); idx.push_back(c);
                }
                set->Count.push_back((uint32_t)idx.size() - set->First.back());
            }
            if (idx.empty()) idx = { 0, 0, 0 };          // an all-hole chunk: one degenerate triangle keeps the buffer valid
            set->Buffer = std::make_shared<IndexBuffer>(idx.data(), (uint32_t)idx.size());
            return set;
        }

        // One terrain chunk: its full-resolution vertices with the shared index lists (a part per level and stitch).
        // No CPU copies are kept (physics and grass read the heights).
        // Geomorphing, per vertex (lit.vert / shadow.vert location 7, 8): x = height change onto the next level's
        // surface, y = the level it goes at (99 = never), z = the chunk edge it lies on (0..3 = -X, +X, -Z, +Z; -1 inside);
        // then the normal's change
        struct MorphVertex { glm::vec4 Morph; glm::vec3 Normal; };
        class TerrainChunkMesh : public Renderable {
        public:
            TerrainChunkMesh(const std::vector<Vertex>& vertices, const std::vector<MorphVertex>& morph,
                std::shared_ptr<ChunkIndexSet> set, const glm::vec3& mn, const glm::vec3& mx) : m_Set(std::move(set)), m_Min(mn), m_Max(mx) {
                auto vb = std::make_shared<VertexBuffer>(reinterpret_cast<const float*>(vertices.data()),
                    (uint32_t)(vertices.size() * sizeof(Vertex)));
                vb->SetLayout({
                    { ShaderDataType::Float3 }, { ShaderDataType::Float3 }, { ShaderDataType::Float2 },
                    { ShaderDataType::UByte4Norm, 5 }, { ShaderDataType::UByte4Norm, 6 } });
                auto mb = std::make_shared<VertexBuffer>(reinterpret_cast<const float*>(morph.data()),
                    (uint32_t)(morph.size() * sizeof(MorphVertex)));
                mb->SetLayout({ { ShaderDataType::Float4, 7 }, { ShaderDataType::Float3, 8 } });
                m_VAO = std::make_unique<VertexArray>();
                m_VAO->AddVertexBuffer(vb);
                m_VAO->AddVertexBuffer(mb);
                m_VAO->SetIndexBuffer(m_Set->Buffer);
            }
            // This frame's morph: the four edges' factors, the inside's, and the level drawn (SelectLods)
            void SetMorph(const float* f, int level) const {
                m_Edges = glm::vec4(f[0], f[1], f[2], f[3]);
                m_Inside = glm::vec2(f[4], (float)level);
            }
            // Constant attributes 9 (edges) and 10 (inside, level): no other mesh reads them, and other meshes' morph
            // attribute (7) is the default 0, so they never move
            void BeforeDraw() const override {
                glVertexAttrib4f(9, m_Edges.x, m_Edges.y, m_Edges.z, m_Edges.w);
                glVertexAttrib4f(10, m_Inside.x, m_Inside.y, 0.0f, 0.0f);
            }
            void Draw() const override { DrawPart(0, 0); }
            void DrawInstanced(uint32_t count) const override { DrawPart(0, count); }
            uint32_t SubmeshCount() const override { return (uint32_t)m_Set->First.size(); }
            void DrawSubmesh(uint32_t part) const override { DrawPart(part, 0); }
            void DrawSubmeshInstanced(uint32_t part, uint32_t count) const override { if (count) DrawPart(part, count); }
            void GetLocalBounds(glm::vec3& mn, glm::vec3& mx) const override { mn = m_Min; mx = m_Max; }
            uint32_t TriangleCount() const override { return m_Set->Count[0] / 3; }
            bool GetIndexedDraw(int32_t part, IndexedDraw& out) const override {
                if (part < 0 || part >= (int32_t)m_Set->First.size()) part = 0;
                out.Vao = m_VAO->GetID();
                out.Count = m_Set->Count[part];
                out.FirstIndex = m_Set->First[part];
                return true;
            }
        private:
            void DrawPart(uint32_t part, uint32_t instances) const {
                if (part >= m_Set->First.size()) part = 0;
                const uint32_t count = m_Set->Count[part];
                const void* offset = (const void*)(uintptr_t(m_Set->First[part]) * sizeof(uint32_t));
                BeforeDraw();
                RenderStats::DrawCalls++;
                m_VAO->Bind();
                if (instances == 0) {
                    RenderStats::Triangles += count / 3;
                    glDrawElements(GL_TRIANGLES, (GLsizei)count, GL_UNSIGNED_INT, offset);
                }
                else {
                    RenderStats::Triangles += count / 3 * instances;
                    RenderStats::Instances += instances;
                    glDrawElementsInstanced(GL_TRIANGLES, (GLsizei)count, GL_UNSIGNED_INT, offset, (GLsizei)instances);
                }
            }
            std::shared_ptr<ChunkIndexSet> m_Set;
            std::unique_ptr<VertexArray> m_VAO;
            glm::vec3 m_Min, m_Max;
            mutable glm::vec4 m_Edges{ 0.0f };
            mutable glm::vec2 m_Inside{ 0.0f };
        };

        int TrailingZeros(int v) {
            if (v == 0) return 99;
            int t = 0;
            while (!(v & 1)) { v >>= 1; t++; }
            return t;
        }
    }

    uint32_t TerrainData::SelectLods(const glm::vec3& eye, const glm::vec3& axisScale, float pixelsPerMetre, float maxPixels,
                                      float dt, bool morph) {
        const int n = (int)m_ChunksPerSide;
        if (n == 0 || m_Chunks.size() != size_t(n) * n) return 0;
        std::vector<uint8_t> want(m_Chunks.size());
        for (size_t i = 0; i < m_Chunks.size(); i++) {
            Chunk& c = m_Chunks[i];
            if (maxPixels <= 0.0f || !c.Geometry) { want[i] = 0; continue; }
            // Nearest point of the chunk's box, measured in metres of the world (the entity's scale per axis)
            const glm::vec3 nearest = glm::clamp(eye, c.Min, c.Max);
            const float distance = std::max(glm::length((nearest - eye) * axisScale), 1e-3f);
            const float toPixels = axisScale.y * pixelsPerMetre / distance;
            auto coarsest = [&](float limit) {
                int k = 0;
                while (k + 1 < c.Levels && c.Error[k + 1] * toPixels <= limit) k++;
                return k;
            };
            int level = std::min<int>(c.Level, c.Levels - 1);
            if (c.Error[level] * toPixels > maxPixels) level = coarsest(maxPixels);   // too coarse now: refine
            else level = std::max(level, coarsest(maxPixels * 0.8f));                 // coarser only with a margin
            want[i] = (uint8_t)level;
        }
        // Neighbours within one level: lower any chunk more than one above a neighbour, until nothing changes
        for (bool changed = true; changed;) {
            changed = false;
            for (int z = 0; z < n; z++)
                for (int x = 0; x < n; x++) {
                    uint8_t& w = want[size_t(z) * n + x];
                    auto clampTo = [&](int nx, int nz) {
                        if (nx < 0 || nz < 0 || nx >= n || nz >= n) return;
                        const uint8_t limit = (uint8_t)(want[size_t(nz) * n + nx] + 1);
                        if (w > limit) { w = limit; changed = true; }
                    };
                    clampTo(x - 1, z); clampTo(x + 1, z); clampTo(x, z - 1); clampTo(x, z + 1);
                }
        }
        if (m_EdgeX.size() != size_t(n + 1) * n) { m_EdgeX.assign(size_t(n + 1) * n, 0.0f); m_EdgeZ.assign(size_t(n + 1) * n, 0.0f); }
        m_Morphing = 0;
        std::vector<uint8_t> before(m_Chunks.size());
        std::vector<float> morphBefore(m_Chunks.size());
        for (size_t i = 0; i < m_Chunks.size(); i++) { before[i] = m_Chunks[i].Level; morphBefore[i] = m_Chunks[i].Morph; }
        auto at = [&](int x, int z) -> Chunk* { return (x < 0 || z < 0 || x >= n || z >= n) ? nullptr : &m_Chunks[size_t(z) * n + x]; };
        // The edge on each side (0 -X, 1 +X, 2 -Z, 3 +Z) of chunk (x, z), and the neighbour there
        auto edge = [&](int x, int z, int side) -> float& {
            switch (side) {
            case 0: return m_EdgeX[size_t(z) * (n + 1) + x];
            case 1: return m_EdgeX[size_t(z) * (n + 1) + x + 1];
            case 2: return m_EdgeZ[size_t(z) * n + x];
            default: return m_EdgeZ[size_t(z + 1) * n + x];
            }
        };
        auto across = [&](int x, int z, int side) { return at(x + (side == 1) - (side == 0), z + (side == 3) - (side == 2)); };
        // An edge's morph is used while both sides are at the same level and both could draw the next one (else 0)
        auto edgeLive = [&](const Chunk& c, const Chunk* o) {
            return (!o || o->Level == c.Level) && c.Level + 1 < c.Levels && (!o || c.Level + 1 < o->Levels);
        };
        auto approach = [](float& v, float target, float step) {
            const float old = v;
            v = target > v ? std::min(target, v + step) : std::max(target, v - step);
            return v != old;
        };

        const bool gated = morph && dt > 0.0f && maxPixels > 0.0f;
        if (!gated) {
            for (size_t i = 0; i < m_Chunks.size(); i++) { m_Chunks[i].Level = want[i]; m_Chunks[i].Wanted = want[i]; m_Chunks[i].Morph = 0.0f; }
            std::fill(m_EdgeX.begin(), m_EdgeX.end(), 0.0f);
            std::fill(m_EdgeZ.begin(), m_EdgeZ.end(), 0.0f);
        }
        else {
            // How fast: a level per MorphSeconds, four times that while the level drawn is twice the error allowed
            std::vector<float> step(m_Chunks.size());
            for (size_t i = 0; i < m_Chunks.size(); i++) {
                Chunk& c = m_Chunks[i];
                c.Wanted = want[i];
                c.Level = std::min<uint8_t>(c.Level, c.Levels - 1);
                const glm::vec3 nearest = glm::clamp(eye, c.Min, c.Max);
                const float distance = std::max(glm::length((nearest - eye) * axisScale), 1e-3f);
                const bool urgent = c.Error[c.Level] * axisScale.y * pixelsPerMetre / distance > 2.0f * maxPixels;
                step[i] = dt / MorphSeconds * (urgent ? 4.0f : 1.0f);
                // inside: onto the coarser surface while it wants to go coarser, back while it wants finer or stays
                if (approach(c.Morph, c.Wanted > c.Level && c.Level + 1 < c.Levels ? 1.0f : 0.0f, step[i])) m_Morphing++;
            }
            // edges: back to 0 if either side wants finer, else onto the coarser line if either wants coarser
            for (int z = 0; z < n; z++)
                for (int x = 0; x < n; x++)
                    for (int side : { 0, 2 }) {
                        const Chunk& c = *at(x, z);
                        const Chunk* o = across(x, z, side);
                        float& e = edge(x, z, side);
                        if (!edgeLive(c, o)) { if (!o || o->Level == c.Level) e = 0.0f; continue; }
                        const bool finer = c.Wanted < c.Level || (o && o->Wanted < o->Level);
                        const bool coarser = c.Wanted > c.Level || (o && o->Wanted > o->Level);
                        const size_t oi = o ? size_t(o - m_Chunks.data()) : size_t(z) * n + x;
                        approach(e, !finer && coarser ? 1.0f : 0.0f, std::max(step[size_t(z) * n + x], step[oi]));
                    }
            for (int x = 0; x < n; x++) {                       // the +X border column and the +Z border row
                for (int z = 0; z < n; z++) if (x == n - 1) {
                    const Chunk& c = *at(x, z);
                    float& e = edge(x, z, 1);
                    if (!edgeLive(c, nullptr)) { e = 0.0f; continue; }
                    approach(e, c.Wanted < c.Level ? 0.0f : c.Wanted > c.Level ? 1.0f : 0.0f, step[size_t(z) * n + x]);
                }
                const Chunk& c = *at(x, n - 1);
                float& e = edge(x, n - 1, 3);
                if (!edgeLive(c, nullptr)) { e = 0.0f; continue; }
                approach(e, c.Wanted < c.Level ? 0.0f : c.Wanted > c.Level ? 1.0f : 0.0f, step[size_t(n - 1) * n + x]);
            }
            // Level changes, only where the morph is done (the dropped vertices already lie on the coarser surface, or
            // the reappearing ones start there) and the neighbours stay within one level
            for (int z = 0; z < n; z++)
                for (int x = 0; x < n; x++) {
                    Chunk& c = *at(x, z);
                    const int L = c.Level;
                    auto edgesAt = [&](float v) {
                        for (int side = 0; side < 4; side++) {
                            const Chunk* o = across(x, z, side);
                            if (edgeLive(c, o) && edge(x, z, side) != v) return false;
                        }
                        return true;
                    };
                    auto neighbours = [&](int lo, int hi) {
                        for (int side = 0; side < 4; side++) {
                            const Chunk* o = across(x, z, side);
                            if (o && (o->Level < lo || o->Level > hi)) return false;
                        }
                        return true;
                    };
                    if (c.Wanted > L && L + 1 < c.Levels && c.Morph >= 1.0f && edgesAt(1.0f) && neighbours(L, L + 2)) {
                        c.Level = (uint8_t)(L + 1);
                        c.Morph = 0.0f;
                        for (int side = 0; side < 4; side++) {   // a coarser neighbour's edge, now shared: its next level's vertices unmoved
                            const Chunk* o = across(x, z, side);
                            if (!o || o->Level == L + 1) edge(x, z, side) = 0.0f;
                        }
                    }
                    else if (c.Wanted < L && c.Morph <= 0.0f && edgesAt(0.0f) && neighbours(L - 2, L)) {
                        c.Level = (uint8_t)(L - 1);
                        c.Morph = 1.0f;                          // the vertices coming back start on the surface they leave
                        for (int side = 0; side < 4; side++) {   // a finer neighbour's edge, now shared: folded = fully morphed
                            const Chunk* o = across(x, z, side);
                            if (!o || o->Level == L - 1) edge(x, z, side) = 1.0f;
                        }
                    }
                }
        }

        uint32_t reduced = 0;
        for (int z = 0; z < n; z++)
            for (int x = 0; x < n; x++) {
                const size_t i = size_t(z) * n + x;
                Chunk& c = m_Chunks[i];
                const uint8_t level = c.Level;
                uint8_t mask = 0;
                for (int side = 0; side < 4; side++) {
                    const Chunk* o = across(x, z, side);
                    if (o && o->Level > level) { mask |= (uint8_t)(1u << side); c.Drawn[side] = 1.0f; }   // folded
                    else c.Drawn[side] = edgeLive(c, o) ? edge(x, z, side) : 0.0f;
                }
                c.Drawn[4] = level + 1 < c.Levels ? c.Morph : 0.0f;
                // a morph moving changes the shape too: the shadows that see it are drawn again
                c.LevelChanged = before[i] != level || c.Mask != mask || morphBefore[i] != c.Morph;
                c.Mask = mask;
                if (c.Geometry) static_cast<const TerrainChunkMesh*>(c.Geometry.get())->SetMorph(c.Drawn, level);
                if (level > 0) reduced++;
            }
        return reduced;
    }

    glm::vec3 TerrainData::SampleNormal(int x, int z, float dx, float dz) const {
        return glm::normalize(glm::vec3(-(At(x + 1, z) - At(x - 1, z)) / (2.0f * dx), 1.0f,
                                        -(At(x, z + 1) - At(x, z - 1)) / (2.0f * dz)));
    }

    int TerrainData::MorphTarget(int x, int z, float& dh, glm::vec3* dn, float dx, float dz) const {
        dh = 0.0f;
        if (dn) *dn = glm::vec3(0.0f);
        const int t = std::min(TrailingZeros(x), TrailingZeros(z));
        if (t >= MaxLodLevels - 1) return 99;               // kept by every level
        const int s = 2 << t;                               // the next level's spacing
        const int x0 = x / s * s, z0 = z / s * s;
        if (x0 + s > (int)m_Res - 1 || z0 + s > (int)m_Res - 1) return 99;
        const float fx = float(x - x0) / s, fz = float(z - z0) / s;   // 0 or 1/2: on an edge or the a-d diagonal
        auto surface = [&](float ha, float hb, float hc, float hd) {
            return fz >= fx ? ha + fz * (hc - ha) + fx * (hd - hc) : ha + fx * (hb - ha) + fz * (hd - hb);
        };
        dh = surface(At(x0, z0), At(x0 + s, z0), At(x0, z0 + s), At(x0 + s, z0 + s)) - At(x, z);
        if (dn) {
            const glm::vec3 a = SampleNormal(x0, z0, dx, dz), b = SampleNormal(x0 + s, z0, dx, dz);
            const glm::vec3 c = SampleNormal(x0, z0 + s, dx, dz), d = SampleNormal(x0 + s, z0 + s, dx, dz);
            const glm::vec3 nrm = fz >= fx ? a + fz * (c - a) + fx * (d - c) : a + fx * (b - a) + fz * (d - b);
            *dn = glm::normalize(nrm) - SampleNormal(x, z, dx, dz);
        }
        return t;
    }

    bool TerrainData::DrawnHeight(const glm::vec2& size, float x, float z, float& height) const {
        const int n = (int)m_ChunksPerSide;
        if (n == 0 || m_Chunks.size() != size_t(n) * n || size.x <= 0.0f || size.y <= 0.0f) return false;
        const float g = (float)(m_Res - 1);
        const float gx = (x / size.x + 0.5f) * g, gz = (z / size.y + 0.5f) * g;
        if (gx < 0.0f || gz < 0.0f || gx > g || gz > g) return false;
        const int cx = std::min((int)gx / (int)ChunkQuads, n - 1), cz = std::min((int)gz / (int)ChunkQuads, n - 1);
        const Chunk& c = m_Chunks[size_t(cz) * n + cx];
        if (!c.Geometry) return false;
        const int sx = cx * (int)ChunkQuads, sz = cz * (int)ChunkQuads;
        const int qx = std::min((int)ChunkQuads, (int)m_Res - 1 - sx), qz = std::min((int)ChunkQuads, (int)m_Res - 1 - sz);
        const int s = 1 << c.Level;
        const float lx = gx - sx, lz = gz - sz;
        const int x0 = std::clamp((int)std::floor(lx / s) * s, 0, qx - s), z0 = std::clamp((int)std::floor(lz / s) * s, 0, qz - s);
        auto corner = [&](int ix, int iz) {
            float h = At(sx + ix, sz + iz), dh;
            if (MorphTarget(sx + ix, sz + iz, dh) == c.Level) {
                const int e = ix == 0 ? 0 : ix == qx ? 1 : iz == 0 ? 2 : iz == qz ? 3 : 4;
                h += c.Drawn[e] * dh;
            }
            return h;
        };
        const float ha = corner(x0, z0), hb = corner(x0 + s, z0), hc = corner(x0, z0 + s), hd = corner(x0 + s, z0 + s);
        const float fx = std::clamp((lx - x0) / s, 0.0f, 1.0f), fz = std::clamp((lz - z0) / s, 0.0f, 1.0f);
        height = fz >= fx ? ha + fz * (hc - ha) + fx * (hd - hc) : ha + fx * (hb - ha) + fz * (hd - hb);
        return true;
    }

    void TerrainData::UpdateGPU(const glm::vec2& size) {
        const int n = (int)((m_Res - 1 + ChunkQuads - 1) / ChunkQuads);
        m_ChunksPerSide = (uint32_t)n;
        if (m_Chunks.size() != size_t(n) * n) { m_Chunks.assign(size_t(n) * n, Chunk{}); m_ChunkDirty.assign(size_t(n) * n, 1); }
        if (m_ChunkDirty.size() != m_Chunks.size()) m_ChunkDirty.assign(m_Chunks.size(), 1);
        if (size != m_BuiltSize) { std::fill(m_ChunkDirty.begin(), m_ChunkDirty.end(), 1); m_BuiltSize = size; }

        const float g = (float)(m_Res - 1);
        const float dx = size.x / g, dz = size.y / g;
        std::vector<Vertex> verts;
        for (int cz = 0; cz < n; cz++) {
            for (int cx = 0; cx < n; cx++) {
                const size_t ci = size_t(cz) * n + cx;
                if (!m_ChunkDirty[ci] && m_Chunks[ci].Geometry) continue;
                m_ChunkDirty[ci] = 0;
                const int sx = cx * (int)ChunkQuads, sz = cz * (int)ChunkQuads;
                const int qx = std::min((int)ChunkQuads, (int)m_Res - 1 - sx), qz = std::min((int)ChunkQuads, (int)m_Res - 1 - sz);
                verts.clear();
                verts.reserve(size_t(qx + 1) * (qz + 1));
                std::vector<MorphVertex> morph;
                morph.reserve(size_t(qx + 1) * (qz + 1));
                glm::vec3 mn(1e30f), mx(-1e30f);
                for (int z = sz; z <= sz + qz; z++) {
                    for (int x = sx; x <= sx + qx; x++) {
                        Vertex v;
                        v.Position = glm::vec3(x * dx - size.x * 0.5f, At(x, z), z * dz - size.y * 0.5f);
                        v.Normal = glm::normalize(glm::vec3(-(At(x + 1, z) - At(x - 1, z)) / (2.0f * dx), 1.0f,
                                                            -(At(x, z + 1) - At(x, z - 1)) / (2.0f * dz)));
                        v.TexCoord = glm::vec2(x / g, z / g);
                        mn = glm::min(mn, v.Position); mx = glm::max(mx, v.Position);
                        verts.push_back(v);
                        MorphVertex m;
                        float dh;
                        const int t = MorphTarget(x, z, dh, &m.Normal, dx, dz);
                        const int e = x == sx ? 0 : x == sx + qx ? 1 : z == sz ? 2 : z == sz + qz ? 3 : -1;
                        m.Morph = glm::vec4(dh, (float)t, (float)e, 0.0f);
                        morph.push_back(m);
                    }
                }
                // Triangles a (x,z) c (x,z+1) d (x+1,z+1) and a d b (x+1,z): counter-clockwise from above, split a-d like
                // Jolt; the index lists of every level are shared by the chunks of this shape (IndexSetFor)
                auto set = IndexSetFor(qx, qz);
                if (ChunkHasHoles(sx, sz, qx, qz))
                    set = HoleIndexSet(*set, qx, [&](int x, int z) { return HoleAt(sx + x, sz + z); });
                Chunk& ch = m_Chunks[ci];
                // the box holds the morphed surface too (it lies between samples of the same chunk)
                ch.Geometry = std::make_shared<TerrainChunkMesh>(verts, morph, set, mn, mx);   // a new one: copies keep the old
                ch.Min = mn;
                ch.Max = mx;
                ch.Levels = (uint8_t)set->Levels;
                ch.Level = std::min<uint8_t>(ch.Level, ch.Levels - 1);
                ch.Mask = 0;
                ch.Morph = 0.0f;
                ch.LevelChanged = true;
                // Each level's error: the most a full-resolution sample is off that level's surface (made monotonic,
                // so a coarser level never looks better than a finer one)
                for (int k = 0; k < MaxLodLevels; k++) ch.Error[k] = 0.0f;
                for (int k = 1; k < ch.Levels; k++) {
                    const int s = 1 << k;
                    float err = ch.Error[k - 1];
                    for (int z = 0; z <= qz; z++)
                        for (int x = 0; x <= qx; x++) {
                            const int x0 = std::min(x / s * s, qx - s), z0 = std::min(z / s * s, qz - s);
                            const float fx = float(x - x0) / s, fz = float(z - z0) / s;
                            const float ha = At(sx + x0, sz + z0), hb = At(sx + x0 + s, sz + z0);
                            const float hc = At(sx + x0, sz + z0 + s), hd = At(sx + x0 + s, sz + z0 + s);
                            const float h = fz >= fx ? ha + fz * (hc - ha) + fx * (hd - hc)     // triangle a c d
                                                     : ha + fx * (hb - ha) + fz * (hd - hb);    // triangle a d b
                            err = std::max(err, std::abs(At(sx + x, sz + z) - h));
                        }
                    ch.Error[k] = err;
                }
            }
        }

        // The paint: a texture of its own once this copy paints (until then it may share its original's)
        if (!m_SplatTex || (m_SplatDirty && !m_SplatOwned)) {
            auto tex = std::make_shared<GLTexture>();
            const int levels = 1 + (int)std::floor(std::log2((float)m_SplatRes));
            glCreateTextures(GL_TEXTURE_2D, 1, &tex->ID);
            glTextureStorage2D(tex->ID, levels, GL_RGBA8, m_SplatRes, m_SplatRes);
            glTextureParameteri(tex->ID, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTextureParameteri(tex->ID, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTextureParameteri(tex->ID, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTextureParameteri(tex->ID, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            m_SplatTex = tex;
            m_SplatOwned = true;
            m_SplatDirty = true;
            m_SplatRect = glm::ivec4(0, 0, (int)m_SplatRes - 1, (int)m_SplatRes - 1);
        }
        if (m_SplatDirty) {
            const glm::ivec4 r = m_SplatRect;
            glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)m_SplatRes);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTextureSubImage2D(m_SplatTex->ID, 0, r.x, r.y, r.z - r.x + 1, r.w - r.y + 1, GL_RGBA, GL_UNSIGNED_BYTE,
                                &(*m_Splat)[(size_t(r.y) * m_SplatRes + r.x) * 4]);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glGenerateTextureMipmap(m_SplatTex->ID);
            m_SplatDirty = false;
        }
    }

    uint32_t TerrainData::SplatTexture() const { return m_SplatTex ? m_SplatTex->ID : 0; }

    // ---------------------------------------------------------------- files
    bool TerrainData::Save(const std::string& path) const {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::create_directories(fs::path(path).parent_path(), ec);
        const std::string tmp = path + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) { ENGINE_ERROR("Terrain: can't write {}", tmp); return false; }
            f.write(kMagic, 4);
            const uint32_t version = m_Holes ? kVersion : 1u;
            f.write(reinterpret_cast<const char*>(&version), 4);
            f.write(reinterpret_cast<const char*>(&m_Res), 4);
            f.write(reinterpret_cast<const char*>(&m_SplatRes), 4);
            f.write(reinterpret_cast<const char*>(m_Heights->data()), (std::streamsize)(m_Heights->size() * sizeof(float)));
            f.write(reinterpret_cast<const char*>(m_Splat->data()), (std::streamsize)m_Splat->size());
            if (m_Holes) f.write(reinterpret_cast<const char*>(m_Holes->data()), (std::streamsize)m_Holes->size());
            if (!f) { ENGINE_ERROR("Terrain: writing {} failed", tmp); return false; }
        }
        fs::rename(tmp, path, ec);
        if (ec) {                                         // rename over an existing file can fail on some setups
            fs::remove(path, ec);
            fs::rename(tmp, path, ec);
            if (ec) { ENGINE_ERROR("Terrain: can't replace {}: {}", path, ec.message()); return false; }
        }
        return true;
    }

    std::shared_ptr<TerrainData> TerrainData::Load(const std::string& path, std::string* error) {
        auto fail = [&](const std::string& why) -> std::shared_ptr<TerrainData> { if (error) *error = why; return nullptr; };
        std::unique_ptr<std::istream> in;
        if (std::string pre; AssetPrefetch::TakeFile(path, pre)) in = std::make_unique<std::istringstream>(std::move(pre));   // read ahead
        else in = std::make_unique<std::ifstream>(std::filesystem::u8path(path), std::ios::binary);
        std::istream& f = *in;
        if (!f) return fail("can't open the file");
        char magic[4];
        uint32_t version = 0, res = 0, splatRes = 0;
        f.read(magic, 4);
        f.read(reinterpret_cast<char*>(&version), 4);
        f.read(reinterpret_cast<char*>(&res), 4);
        f.read(reinterpret_cast<char*>(&splatRes), 4);
        if (!f || std::memcmp(magic, kMagic, 4) != 0) return fail("not a terrain file");
        if (version < 1 || version > kVersion) return fail("unknown version " + std::to_string(version));
        if (res < MinResolution || res > MaxResolution || splatRes < 1 || splatRes > 4096) return fail("bad size");
        auto d = std::make_shared<TerrainData>(res);
        d->m_SplatRes = splatRes;
        d->m_Splat->assign(size_t(splatRes) * splatRes * 4, 0);
        f.read(reinterpret_cast<char*>(d->m_Heights->data()), (std::streamsize)(d->m_Heights->size() * sizeof(float)));
        f.read(reinterpret_cast<char*>(d->m_Splat->data()), (std::streamsize)d->m_Splat->size());
        if (!f) return fail("the file is cut short");
        if (version >= 2) {
            auto holes = std::make_shared<std::vector<uint8_t>>(d->m_Heights->size(), 0);
            f.read(reinterpret_cast<char*>(holes->data()), (std::streamsize)holes->size());
            if (!f) return fail("the file is cut short");
            if (std::find(holes->begin(), holes->end(), 1) != holes->end()) d->m_Holes = holes;
        }
        d->MarkAll();
        return d;
    }

    // ---------------------------------------------------------------- scene helpers
    bool TerrainSurfaceAt(Scene& scene, float x, float z, float& y, glm::vec3* normal) {
        auto& reg = scene.Registry();
        for (auto [e, t] : reg.view<TerrainComponent>().each()) {
            if (!t.Data) continue;
            const glm::mat4 M = scene.GetWorldMatrix(e);
            const glm::mat4 inv = glm::inverse(M);
            const glm::vec3 down = glm::vec3(inv * glm::vec4(0.0f, -1.0f, 0.0f, 0.0f));
            glm::vec3 local;
            if (std::abs(down.x) + std::abs(down.z) < 1e-5f * std::abs(down.y)) {
                // Not tilted (the usual case): straight down in its own space too
                local = glm::vec3(inv * glm::vec4(x, 0.0f, z, 1.0f));
                float h;
                if (!t.Data->HeightAt(t.Size, local.x, local.z, h)) continue;
                local.y = h;
            }
            else {
                // Tilted: a ray down through it, from above its highest point
                const glm::vec3 top = glm::vec3(M * glm::vec4(0.0f, t.Data->MaxHeight(), 0.0f, 1.0f));
                const float above = std::abs(top.y) + glm::length(t.Size) * glm::length(glm::vec3(M[0])) + 10.0f;
                const glm::vec3 o = glm::vec3(inv * glm::vec4(x, above, z, 1.0f));
                float hit;
                if (!t.Data->Raycast(t.Size, o, down, 1e6f, hit)) continue;
                local = o + down * hit;
            }
            y = (M * glm::vec4(local, 1.0f)).y;
            if (normal) {
                const glm::vec3 n = t.Data->NormalAt(t.Size, local.x, local.z);
                *normal = glm::normalize(glm::transpose(glm::mat3(inv)) * n);
            }
            return true;
        }
        return false;
    }

    uint64_t TerrainsHash(Scene& scene) {
        uint64_t h = 1469598103934665603ull;
        auto& reg = scene.Registry();
        for (auto [e, t] : reg.view<TerrainComponent>().each()) {
            if (!t.Data) continue;
            const glm::mat4 M = scene.GetWorldMatrix(e);
            const TerrainData* data = t.Data.get();          // a copy (undo, a new stroke) counts as a change too
            const uint64_t revision = t.Data->Revision();    // cheap: no pass over the contents every frame
            h = Fnv(h, &M, sizeof(M));
            h = Fnv(h, &t.Size, sizeof(t.Size));
            h = Fnv(h, &data, sizeof(data));
            h = Fnv(h, &revision, sizeof(revision));
        }
        return h;
    }

} // namespace Engine
