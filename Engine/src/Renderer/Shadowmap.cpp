#include "Renderer/ShadowMap.h"
#include "Core/Log.h"
#include "RHI/Gfx.h"
#include <glad/glad.h>
#include <algorithm>

namespace Engine {

    // ------------------------------------------------------------ the shadow atlas
    ShadowAtlas::ShadowAtlas(uint32_t size) { Resize(size); }

    ShadowAtlas::~ShadowAtlas() { Release(); }

    void ShadowAtlas::Release() {
        if (m_FBO) Gfx::DeleteFramebuffer(m_FBO);
        if (m_Tex) Gfx::DeleteTexture(m_Tex);
        if (m_DebugView) glDeleteTextures(1, &m_DebugView);
        m_FBO = m_Tex = m_RawSampler = m_DebugView = 0;
    }


    void ShadowAtlas::Resize(uint32_t size) {
        uint32_t s = 1024;
        while (s < size && s < 8192) s <<= 1;
        if (s != m_Size) Release();                 // made again at the new size on next use
        m_Size = s;
        m_Used = 0;
        m_Free.assign((size_t)Level(MinTile) + 1, {});
        m_Free[0].push_back(glm::uvec2(0));
    }

    int ShadowAtlas::Level(uint32_t tile) const {
        int level = 0;
        for (uint32_t s = m_Size; s > tile && s > MinTile; s >>= 1) level++;
        return level;
    }

    bool ShadowAtlas::Alloc(uint32_t tile, glm::uvec2& at) {
        if (tile < MinTile || tile > m_Size) return false;
        const int level = Level(tile);
        // The smallest free square at least this big, split down to this size (the other three quarters go free)
        int from = level;
        while (from >= 0 && m_Free[(size_t)from].empty()) from--;
        if (from < 0) return false;
        glm::uvec2 p = m_Free[(size_t)from].back();
        m_Free[(size_t)from].pop_back();
        for (int l = from + 1; l <= level; l++) {
            const uint32_t h = m_Size >> l;
            m_Free[(size_t)l].push_back(p + glm::uvec2(h, 0));
            m_Free[(size_t)l].push_back(p + glm::uvec2(0, h));
            m_Free[(size_t)l].push_back(p + glm::uvec2(h, h));
        }
        at = p;
        m_Used += (uint64_t)tile * tile;
        return true;
    }

    void ShadowAtlas::Free(const glm::uvec2& at, uint32_t tile) {
        int level = Level(tile);
        m_Used -= std::min<uint64_t>(m_Used, (uint64_t)tile * tile);
        glm::uvec2 p = at;
        // While its three neighbours (the other quarters of the square above) are free too, merge them
        while (level > 0) {
            const uint32_t h = m_Size >> level;
            const glm::uvec2 parent(p.x & ~(2 * h - 1), p.y & ~(2 * h - 1));
            auto& list = m_Free[(size_t)level];
            int found[3], n = 0;
            for (const glm::uvec2 q : { parent, parent + glm::uvec2(h, 0), parent + glm::uvec2(0, h), parent + glm::uvec2(h, h) }) {
                if (q == p) continue;
                for (int i = 0; i < (int)list.size(); i++) if (list[(size_t)i] == q) { found[n++] = i; break; }
            }
            if (n < 3) break;
            std::sort(found, found + 3);
            for (int k = 2; k >= 0; k--) { list[(size_t)found[k]] = list.back(); list.pop_back(); }
            p = parent;
            level--;
        }
        m_Free[(size_t)level].push_back(p);
    }

    void ShadowAtlas::Allocate() const {
        Gfx::TextureDesc d;
        d.Fmt = Gfx::Format::Depth16;
        d.Width = d.Height = m_Size;
        m_Tex = Gfx::CreateTexture(d);
        Gfx::SamplerDesc s;                        // hardware PCF: 2 x 2 compares, filtered
        s.Mipmaps = false;
        s.U = s.V = Gfx::Wrap::Clamp;
        s.CompareOn = true;
        s.CompareOp = Gfx::Compare::LessEqual;
        Gfx::SetSampler(m_Tex, s);
        m_FBO = Gfx::CreateFramebuffer();
        Gfx::FramebufferTexture(m_FBO, Gfx::DepthAttachment, m_Tex);
        Gfx::FramebufferDrawBuffers(m_FBO, 0);
        Gfx::BindFramebuffer(m_FBO);
        Gfx::Scissor(false);
        Gfx::ClearDepth(1.0f);
    }

    void ShadowAtlas::BindTile(const glm::uvec2& at, uint32_t tile) const {
        if (!m_Tex) Allocate();
        Gfx::BindFramebuffer(m_FBO);
        Gfx::Viewport((int)at.x, (int)at.y, (int)tile, (int)tile);
        Gfx::Scissor(true, (int)at.x, (int)at.y, (int)tile, (int)tile);   // the clear (and nothing drawn) leaves the square
        Gfx::ClearDepth(1.0f);
    }

    uint32_t ShadowAtlas::DebugView() const {
        if (!m_Tex) return 0;
        if (Gfx::IsVulkan()) return m_Tex;                // (Vulkan: sampled without comparison, shown grey by the ImGui renderer)
        if (!m_DebugView) {
            glGenTextures(1, &m_DebugView);             // a view needs a fresh name (glGen, not glCreate)
            glTextureView(m_DebugView, GL_TEXTURE_2D, m_Tex, GL_DEPTH_COMPONENT16, 0, 1, 0, 1);
            glTextureParameteri(m_DebugView, GL_TEXTURE_COMPARE_MODE, GL_NONE);
            glTextureParameteri(m_DebugView, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTextureParameteri(m_DebugView, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            const GLint grey[4] = { GL_RED, GL_RED, GL_RED, GL_ONE };
            glTextureParameteriv(m_DebugView, GL_TEXTURE_SWIZZLE_RGBA, grey);
        }
        return m_DebugView;
    }

    void ShadowAtlas::EndTiles() const { Gfx::Scissor(false); }

    void ShadowAtlas::BindTexture(uint32_t unit, uint32_t rawUnit) const {
        Gfx::BindTexture(unit, m_Tex);
        if (!m_Tex) return;
        Gfx::SamplerDesc raw;                       // the PCSS blocker search reads the depths themselves
        raw.Min = raw.Mag = Gfx::Filter::Nearest;
        raw.Mipmaps = false;
        raw.U = raw.V = Gfx::Wrap::Clamp;
        Gfx::BindTexture(rawUnit, m_Tex);
        Gfx::BindSampler(rawUnit, &raw);
    }

    // ------------------------------------------------------------ sun
    DirectionalShadowMap::DirectionalShadowMap(uint32_t size) : m_Size(size) {
        Gfx::TextureDesc d;
        d.Type = Gfx::TextureType::Tex2DArray;
        d.Fmt = Gfx::Format::Depth32F;
        d.Width = d.Height = size;
        d.Layers = MaxCascades;
        m_Tex = Gfx::CreateTexture(d);
        Gfx::SamplerDesc s;
        s.Min = s.Mag = Gfx::Filter::Nearest;
        s.Mipmaps = false;
        s.U = s.V = Gfx::Wrap::Border;              // outside the sun's area counts as "nothing in the way" = lit
        s.Border = glm::vec4(1.0f);
        Gfx::SetSampler(m_Tex, s);
        m_FBO = Gfx::CreateFramebuffer();
        Gfx::FramebufferTexture(m_FBO, Gfx::DepthAttachment, m_Tex, 0, 0);
        Gfx::FramebufferDrawBuffers(m_FBO, 0);
    }

    DirectionalShadowMap::~DirectionalShadowMap() {
        Gfx::DeleteFramebuffer(m_FBO);
        Gfx::DeleteTexture(m_Tex);
        if (m_StaticTex) Gfx::DeleteTexture(m_StaticTex);
    }

    void DirectionalShadowMap::Bind(uint32_t cascade) const {
        Gfx::FramebufferTexture(m_FBO, Gfx::DepthAttachment, m_Tex, 0, (int)cascade);
        Gfx::BindFramebuffer(m_FBO);
        Gfx::Viewport(0, 0, (int)m_Size, (int)m_Size);
        Gfx::ClearDepth(1.0f);
    }

    void DirectionalShadowMap::BindStatic(uint32_t cascade) const {
        if (!m_StaticTex) m_StaticTex = Gfx::CreateTexture(Gfx::DescribeTexture(m_Tex));
        Gfx::FramebufferTexture(m_FBO, Gfx::DepthAttachment, m_StaticTex, 0, (int)cascade);
        Gfx::BindFramebuffer(m_FBO);
        Gfx::Viewport(0, 0, (int)m_Size, (int)m_Size);
        Gfx::ClearDepth(1.0f);
    }

    void DirectionalShadowMap::RestoreStatic(uint32_t cascade) const {
        if (m_StaticTex) Gfx::CopyTexture(m_StaticTex, 0, cascade, m_Tex, 0, cascade, m_Size, m_Size);
        Gfx::FramebufferTexture(m_FBO, Gfx::DepthAttachment, m_Tex, 0, (int)cascade);
        Gfx::BindFramebuffer(m_FBO);
        Gfx::Viewport(0, 0, (int)m_Size, (int)m_Size);
    }

    void DirectionalShadowMap::BindTexture(uint32_t slot) const { Gfx::BindTexture(slot, m_Tex); }

} // namespace Engine
