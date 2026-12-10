#include "Renderer/Lightmap.h"
#include "RHI/Gfx.h"

#include "Core/Log.h"
#include "Renderer/Buffer.h"
#include "Renderer/Mesh.h"
#include "Renderer/RenderStats.h"
#include "Renderer/VertexArray.h"

#include <glad/glad.h>
#include <glm/gtc/packing.hpp>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace Engine {

    // ---------------------------------------------------------------- geometry
    LightmapGeometry::LightmapGeometry(std::shared_ptr<Renderable> source, const LightmapUnwrap& unwrap)
        : m_Source(std::move(source)) {
        if (!m_Source || unwrap.Parts.size() != m_Source->SubmeshCount()) return;
        std::vector<Vertex> verts, src;
        std::vector<glm::vec2> uvs;
        std::vector<uint32_t> indices, srcIdx;
        for (uint32_t p = 0; p < m_Source->SubmeshCount(); p++) {
            src.clear(); srcIdx.clear();
            if (!m_Source->GetPartVertices((int32_t)p, src, srcIdx)) return;
            const LightmapPart& part = unwrap.Parts[p];
            if (part.Xref.size() != part.Uv.size()) return;
            const uint32_t base = (uint32_t)verts.size();
            for (size_t k = 0; k < part.Xref.size(); k++) {
                if (part.Xref[k] >= src.size()) return;        // not the geometry that was baked
                verts.push_back(src[part.Xref[k]]);
                uvs.push_back(part.Uv[k]);
            }
            m_Ranges.push_back({ (uint32_t)indices.size(), (uint32_t)part.Indices.size() });
            for (uint32_t i : part.Indices) {
                if (i >= part.Xref.size()) return;
                indices.push_back(base + i);
            }
        }
        if (indices.empty()) return;
        auto vb = std::make_shared<VertexBuffer>(reinterpret_cast<const float*>(verts.data()), (uint32_t)(verts.size() * sizeof(Vertex)));
        vb->SetLayout({ { ShaderDataType::Float3 }, { ShaderDataType::Float3 }, { ShaderDataType::Float2 },
                        { ShaderDataType::UByte4Norm, 5 }, { ShaderDataType::UByte4Norm, 6 } });
        auto ub = std::make_shared<VertexBuffer>(reinterpret_cast<const float*>(uvs.data()), (uint32_t)(uvs.size() * sizeof(glm::vec2)));
        ub->SetLayout({ { ShaderDataType::Float2, 11 } });
        m_VAO = std::make_unique<VertexArray>();
        m_VAO->AddVertexBuffer(vb);
        m_VAO->AddVertexBuffer(ub);
        m_VAO->SetIndexBuffer(std::make_shared<IndexBuffer>(indices.data(), (uint32_t)indices.size()));
        m_IndexCount = (uint32_t)indices.size();
        m_Valid = true;
    }

    LightmapGeometry::~LightmapGeometry() = default;

    void LightmapGeometry::Draw() const { DrawInstanced(1); }
    void LightmapGeometry::DrawSubmesh(uint32_t i) const { DrawSubmeshInstanced(i, 1); }

    void LightmapGeometry::DrawInstanced(uint32_t count) const {
        if (!m_Valid || count == 0) return;
        RenderStats::DrawCalls++;
        RenderStats::Triangles += m_IndexCount / 3 * count;
        RenderStats::Instances += count;
        m_VAO->Bind();
        Gfx::DrawElements(Gfx::Primitive::Triangles, m_IndexCount, 0, count);
    }

    void LightmapGeometry::DrawSubmeshInstanced(uint32_t i, uint32_t count) const {
        if (!m_Valid || count == 0 || i >= m_Ranges.size()) return;
        const auto [first, n] = m_Ranges[i];
        RenderStats::DrawCalls++;
        RenderStats::Triangles += n / 3 * count;
        RenderStats::Instances += count;
        m_VAO->Bind();
        Gfx::DrawElements(Gfx::Primitive::Triangles, n, first, count);
    }

    bool LightmapGeometry::GetIndexedDraw(int32_t part, IndexedDraw& out) const {
        if (!m_Valid) return false;
        if (part < 0) { out.Vao = m_VAO->GetID(); out.Count = m_IndexCount; out.FirstIndex = 0; return true; }
        if (part >= (int32_t)m_Ranges.size()) return false;
        out.Vao = m_VAO->GetID();
        out.FirstIndex = m_Ranges[(size_t)part].first;
        out.Count = m_Ranges[(size_t)part].second;
        return true;
    }

    // ---------------------------------------------------------------- the set
    LightmapSet::~LightmapSet() {
        if (m_Texture) Gfx::DeleteTexture(m_Texture);
    }

    namespace {
        template <class T> void Put(std::ofstream& f, const T& v) { f.write(reinterpret_cast<const char*>(&v), sizeof(T)); }
        template <class T> bool Get(std::ifstream& f, T& v) { return (bool)f.read(reinterpret_cast<char*>(&v), sizeof(T)); }
        void PutString(std::ofstream& f, const std::string& s) { Put(f, (uint32_t)s.size()); f.write(s.data(), (std::streamsize)s.size()); }
        bool GetString(std::ifstream& f, std::string& s) {
            uint32_t n = 0;
            if (!Get(f, n) || n > (1u << 20)) return false;
            s.resize(n);
            return n == 0 || (bool)f.read(s.data(), n);
        }
    }

    bool LightmapSet::Save(const std::string& path, std::string* error) const {
        const std::string tmp = path + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary);
            if (!f) { if (error) *error = "can't write " + path; return false; }
            f.write("MDBLMAP1", 8);
            Put(f, kVersion); Put(f, (uint32_t)PageSize); Put(f, (uint32_t)PageCount); Put(f, WorldHash);
            Put(f, TexelsPerMetre); Put(f, (int32_t)Samples); Put(f, (int32_t)Bounces); Put(f, Seconds);
            Put(f, (uint32_t)Unwraps.size());
            for (const LightmapUnwrap& u : Unwraps) {
                PutString(f, u.Geometry);
                Put(f, (uint32_t)u.Parts.size());
                for (const LightmapPart& p : u.Parts) {
                    Put(f, (uint32_t)p.Xref.size());
                    for (size_t k = 0; k < p.Xref.size(); k++) { Put(f, p.Xref[k]); Put(f, p.Uv[k].x); Put(f, p.Uv[k].y); }
                    Put(f, (uint32_t)p.Indices.size());
                    f.write(reinterpret_cast<const char*>(p.Indices.data()), (std::streamsize)(p.Indices.size() * sizeof(uint32_t)));
                }
            }
            Put(f, (uint32_t)Entries.size());
            for (const auto& [id, e] : Entries) {
                Put(f, id); Put(f, e.Unwrap); Put(f, (int32_t)e.Page);
                Put(f, e.Rect.x); Put(f, e.Rect.y); Put(f, e.Rect.z); Put(f, e.Rect.w);
            }
            f.write(reinterpret_cast<const char*>(Pages.data()), (std::streamsize)(Pages.size() * sizeof(uint16_t)));
            Put(f, (uint32_t)(SunMask ? 1 : 0));
            Put(f, (uint32_t)MaskLamps.size());
            for (const auto& [id, ch] : MaskLamps) { Put(f, id); Put(f, (int32_t)ch); }
            Put(f, (uint32_t)(MaskPages.empty() ? 0 : 1));
            f.write(reinterpret_cast<const char*>(MaskPages.data()), (std::streamsize)MaskPages.size());
            Put(f, (uint32_t)(DirPages.empty() ? 0 : 1));
            f.write(reinterpret_cast<const char*>(DirPages.data()), (std::streamsize)DirPages.size());
            if (!f) { if (error) *error = "write failed: " + path; return false; }
        }
        std::remove(path.c_str());
        if (std::rename(tmp.c_str(), path.c_str()) != 0) { if (error) *error = "can't replace " + path; return false; }
        return true;
    }

    std::shared_ptr<LightmapSet> LightmapSet::Load(const std::string& path, std::string* error) {
        auto fail = [&](const std::string& why) { if (error) *error = why; return std::shared_ptr<LightmapSet>(); };
        std::ifstream f(path, std::ios::binary);
        if (!f) return fail("no file " + path);
        char magic[8];
        if (!f.read(magic, 8) || std::memcmp(magic, "MDBLMAP1", 8) != 0) return fail("not a lightmap file: " + path);
        auto s = std::make_shared<LightmapSet>();
        uint32_t version = 0, size = 0, pages = 0, count = 0;
        int32_t samples = 0, bounces = 0;
        if (!Get(f, version) || version < 1 || version > kVersion) return fail("lightmap file version " + std::to_string(version) + " (expected " + std::to_string(kVersion) + "): bake again");
        if (!Get(f, size) || !Get(f, pages) || !Get(f, s->WorldHash) || !Get(f, s->TexelsPerMetre) || !Get(f, samples) ||
            !Get(f, bounces) || !Get(f, s->Seconds) || size == 0 || size > 8192 || pages > 256) return fail("bad lightmap header: " + path);
        s->PageSize = (int)size; s->PageCount = (int)pages; s->Samples = samples; s->Bounces = bounces;
        if (!Get(f, count) || count > (1u << 20)) return fail("bad lightmap file: " + path);
        s->Unwraps.resize(count);
        for (LightmapUnwrap& u : s->Unwraps) {
            uint32_t parts = 0;
            if (!GetString(f, u.Geometry) || !Get(f, parts) || parts > 4096) return fail("bad lightmap file: " + path);
            u.Parts.resize(parts);
            for (LightmapPart& p : u.Parts) {
                uint32_t n = 0, m = 0;
                if (!Get(f, n) || n > (1u << 26)) return fail("bad lightmap file: " + path);
                p.Xref.resize(n); p.Uv.resize(n);
                for (uint32_t k = 0; k < n; k++)
                    if (!Get(f, p.Xref[k]) || !Get(f, p.Uv[k].x) || !Get(f, p.Uv[k].y)) return fail("bad lightmap file: " + path);
                if (!Get(f, m) || m > (1u << 28)) return fail("bad lightmap file: " + path);
                p.Indices.resize(m);
                if (m && !f.read(reinterpret_cast<char*>(p.Indices.data()), (std::streamsize)(m * sizeof(uint32_t)))) return fail("bad lightmap file: " + path);
            }
        }
        if (!Get(f, count) || count > (1u << 24)) return fail("bad lightmap file: " + path);
        for (uint32_t k = 0; k < count; k++) {
            uint64_t id = 0; LightmapEntry e; int32_t page = 0;
            if (!Get(f, id) || !Get(f, e.Unwrap) || !Get(f, page) || !Get(f, e.Rect.x) || !Get(f, e.Rect.y) || !Get(f, e.Rect.z) || !Get(f, e.Rect.w))
                return fail("bad lightmap file: " + path);
            e.Page = page;
            if (e.Unwrap < s->Unwraps.size() && page >= 0 && page < s->PageCount) s->Entries[id] = e;
        }
        s->Pages.resize((size_t)pages * size * size * 4);
        if (!s->Pages.empty() && !f.read(reinterpret_cast<char*>(s->Pages.data()), (std::streamsize)(s->Pages.size() * sizeof(uint16_t))))
            return fail("lightmap file cut short: " + path);
        if (version >= 2) {          // the shadowmask: the sun in the pages' alpha, up to three lamps in mask pages
            uint32_t sun = 0, hasMask = 0, lamps = 0;
            if (!Get(f, sun) || !Get(f, lamps) || lamps > 65536) return fail("lightmap file cut short: " + path);
            for (uint32_t k = 0; k < lamps; k++) {
                uint64_t id = 0; int32_t ch = 0;
                if (!Get(f, id) || !Get(f, ch)) return fail("lightmap file cut short: " + path);
                if (ch >= 1 && ch <= 3) s->MaskLamps.emplace_back(id, (int)ch);
            }
            if (!Get(f, hasMask)) return fail("lightmap file cut short: " + path);
            s->SunMask = sun != 0;
            if (hasMask) {
                s->MaskPages.resize((size_t)pages * size * size * 4);
                if (!f.read(reinterpret_cast<char*>(s->MaskPages.data()), (std::streamsize)s->MaskPages.size())) return fail("lightmap file cut short: " + path);
            }
        }
        if (version >= 3) {          // directions
            uint32_t hasDir = 0;
            if (!Get(f, hasDir)) return fail("lightmap file cut short: " + path);
            if (hasDir) {
                s->DirPages.resize((size_t)pages * size * size * 4);
                if (!f.read(reinterpret_cast<char*>(s->DirPages.data()), (std::streamsize)s->DirPages.size())) return fail("lightmap file cut short: " + path);
            }
        }
        return s;
    }

    uint32_t LightmapSet::Texture() {
        if (m_Texture || PageCount <= 0) return m_Texture;
        // layers: the light pages, then the mask pages, then the direction pages (when there are any)
        const int layers = PageCount * (1 + (MaskPages.empty() ? 0 : 1) + (DirPages.empty() ? 0 : 1));
        Gfx::TextureDesc d;
        d.Type = Gfx::TextureType::Tex2DArray;
        d.Fmt = Gfx::Format::RGBA16F;
        d.Width = d.Height = (uint32_t)PageSize;
        d.Layers = (uint32_t)layers;
        m_Texture = Gfx::CreateTexture(d);
        const size_t pageBytes = (size_t)PageSize * PageSize * 8;
        Gfx::UploadTexture(m_Texture, 0, 0, 0, 0, PageSize, PageSize, PageCount, Gfx::Format::RGBA16F, Pages.data(), pageBytes * PageCount);
        // RGBA8 pages go up as half floats: WebGL2 takes only half floats or floats into an RGBA16F texture
        auto upload = [&](const std::vector<uint8_t>& bytes, int first) {
            if (bytes.empty()) return;
            std::vector<uint16_t> half(bytes.size());
            uint16_t table[256];
            for (int v = 0; v < 256; v++) table[v] = glm::packHalf1x16(v / 255.0f);
            for (size_t k = 0; k < bytes.size(); k++) half[k] = table[bytes[k]];
            Gfx::UploadTexture(m_Texture, 0, 0, 0, (uint32_t)first, PageSize, PageSize, PageCount, Gfx::Format::RGBA16F, half.data(), half.size() * 2);
        };
        upload(MaskPages, MaskLayers());
        upload(DirPages, DirLayer());
        Gfx::SamplerDesc s;                              // linear, one level, clamped
        s.Mipmaps = false;
        s.U = s.V = s.W = Gfx::Wrap::Clamp;
        Gfx::SetSampler(m_Texture, s);
        return m_Texture;
    }

    const LightmapGeometry* LightmapSet::GeometryFor(uint32_t unwrap, const std::shared_ptr<Renderable>& source) {
        if (unwrap >= Unwraps.size() || !source) return nullptr;
        Built& b = m_Built[{ unwrap, source.get() }];
        if (!b.Geometry) {
            b.Geometry = std::make_shared<LightmapGeometry>(source, Unwraps[unwrap]);
            b.Failed = !b.Geometry->Valid();
            if (b.Failed) {
                std::vector<Vertex> v; std::vector<uint32_t> ix;
                const bool got = source->SubmeshCount() > 0 && source->GetPartVertices(0, v, ix);
                ENGINE_WARN("Lightmaps: '{}' no longer matches its bake (bake again): {} part(s) here, {} baked; {} vertices{}", Unwraps[unwrap].Geometry,
                            source->SubmeshCount(), Unwraps[unwrap].Parts.size(), v.size(), got ? "" : " (no vertices)");
            }
        }
        return b.Failed ? nullptr : b.Geometry.get();
    }

    int LightmapSet::MaskChannel(uint64_t lightId) const {
        if (!lightId) return 0;
        for (const auto& [id, ch] : MaskLamps) if (id == lightId) return MaskPages.empty() ? 0 : ch;
        return 0;
    }

    glm::vec4 LightmapSet::Mask(int page, int x, int y) const {
        if (page < 0 || page >= PageCount || x < 0 || y < 0 || x >= PageSize || y >= PageSize) return glm::vec4(1.0f);
        const size_t k = (((size_t)page * PageSize + y) * PageSize + x) * 4;
        glm::vec4 m(SunMask ? glm::unpackHalf1x16(Pages[k + 3]) : 1.0f, 1.0f, 1.0f, 1.0f);
        if (!MaskPages.empty()) for (int c = 0; c < 3; c++) m[c + 1] = MaskPages[k + c] / 255.0f;
        return m;
    }

    glm::vec3 LightmapSet::Texel(int page, int x, int y) const {
        if (page < 0 || page >= PageCount || x < 0 || y < 0 || x >= PageSize || y >= PageSize) return glm::vec3(0.0f);
        const size_t k = (((size_t)page * PageSize + y) * PageSize + x) * 4;
        return glm::vec3(glm::unpackHalf1x16(Pages[k]), glm::unpackHalf1x16(Pages[k + 1]), glm::unpackHalf1x16(Pages[k + 2]));
    }

} // namespace Engine
