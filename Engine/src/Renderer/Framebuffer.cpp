#include "Renderer/Framebuffer.h"
#include "Core/Log.h"
#include "RHI/Gfx.h"

#include <glad/glad.h>
#include <algorithm>

namespace Engine {

    static constexpr uint32_t kMaxSize = 8192;

    Framebuffer::Framebuffer(uint32_t width, uint32_t height)
        : m_Width(std::clamp(width, 1u, kMaxSize)), m_Height(std::clamp(height, 1u, kMaxSize)) {
        Invalidate();
    }

    Framebuffer::~Framebuffer() { Destroy(); }

    void Framebuffer::Destroy() {
        if (m_FBO) Gfx::DeleteFramebuffer(m_FBO);
        for (uint32_t t : { m_ColorTex, m_IdTex, m_VelocityTex, m_Depth }) if (t) Gfx::DeleteTexture(t);
        m_FBO = m_ColorTex = m_IdTex = m_Depth = m_VelocityTex = 0;
    }

    static uint32_t Target(Gfx::Format f, uint32_t w, uint32_t h, Gfx::Filter filter) {
        Gfx::TextureDesc d;
        d.Fmt = f;
        d.Width = w;
        d.Height = h;
        const uint32_t t = Gfx::CreateTexture(d);
        Gfx::SamplerDesc s;
        s.Min = s.Mag = filter;
        s.Mipmaps = false;
        s.U = s.V = s.W = Gfx::Wrap::Clamp;
        Gfx::SetSampler(t, s);
        return t;
    }

    void Framebuffer::Invalidate() {
        Destroy();
        m_FBO = Gfx::CreateFramebuffer();
        // Attachment 0: what the user sees
        m_ColorTex = Target(Gfx::Format::RGBA16F, m_Width, m_Height, Gfx::Filter::Linear);
        Gfx::FramebufferTexture(m_FBO, 0, m_ColorTex);
        // Attachment 1: one 32-bit integer per pixel = entity ID
        m_IdTex = Target(Gfx::Format::R32I, m_Width, m_Height, Gfx::Filter::Nearest);
        Gfx::FramebufferTexture(m_FBO, 1, m_IdTex);
        // Attachment 2: motion vectors for temporal anti-aliasing (screen UV moved since last frame). Off by default:
        // only passes that write it switch it on (SetVelocityWrites); cleared to kNoVelocity = "work it out from depth"
        m_VelocityTex = Target(Gfx::Format::RG16F, m_Width, m_Height, Gfx::Filter::Nearest);
        Gfx::FramebufferTexture(m_FBO, 2, m_VelocityTex);
        // Depth + stencil as a texture, so the SSAO pass can read it
        m_Depth = Target(Gfx::Format::Depth24S8, m_Width, m_Height, Gfx::Filter::Nearest);
        Gfx::FramebufferTexture(m_FBO, Gfx::DepthAttachment, m_Depth);
        Gfx::FramebufferDrawBuffers(m_FBO, 0b011);

        if (Gfx::IsGL() && glCheckNamedFramebufferStatus(m_FBO, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            ENGINE_ERROR("Framebuffer is incomplete ({}x{})", m_Width, m_Height);
    }

    void Framebuffer::Resize(uint32_t width, uint32_t height) {
        width = std::clamp(width, 1u, kMaxSize);
        height = std::clamp(height, 1u, kMaxSize);
        if (width == m_Width && height == m_Height) return;
        m_Width = width;
        m_Height = height;
        Invalidate();
    }

    void Framebuffer::Bind() const {
        Gfx::BindFramebuffer(m_FBO);
        Gfx::Viewport(0, 0, (int)m_Width, (int)m_Height);
    }

    void Framebuffer::Unbind() { Gfx::BindFramebuffer(0); }

    void Framebuffer::SetVelocityWrites(bool on) const {
        Gfx::FramebufferDrawBuffers(m_FBO, on ? 0b111 : 0b011);
    }

    void Framebuffer::Clear(float r, float g, float b, float a) const {
        if (Gfx::IsGL()) {   // named clears: no bind (other code binds framebuffers with GL directly)
            const float color[4] = { r, g, b, a };
            const GLint noEntity = -1;
            glClearNamedFramebufferfv(m_FBO, GL_COLOR, 0, color);
            glClearNamedFramebufferiv(m_FBO, GL_COLOR, 1, &noEntity);
            glClearNamedFramebufferfi(m_FBO, GL_DEPTH_STENCIL, 0, 1.0f, 0);
            const float noVelocity[4] = { kNoVelocity, kNoVelocity, 0.0f, 0.0f };
            SetVelocityWrites(true);
            glClearNamedFramebufferfv(m_FBO, GL_COLOR, 2, noVelocity);
            SetVelocityWrites(false);
            return;
        }
        const uint32_t bound = Gfx::BoundFramebuffer();
        Gfx::BindFramebuffer(m_FBO);
        Gfx::ClearColor(0, glm::vec4(r, g, b, a));
        Gfx::ClearColorInt(1, glm::ivec4(-1));
        Gfx::ClearDepth(1.0f);
        // Motion vectors: cleared through the framebuffer (draw buffer 2, switched on for the clear). glClearTexImage
        // with float data wrote -infinity into this RG16F target on the NVIDIA driver here, not the value given.
        SetVelocityWrites(true);
        Gfx::ClearColor(2, glm::vec4(kNoVelocity, kNoVelocity, 0.0f, 0.0f));
        SetVelocityWrites(false);
        if (bound != m_FBO) Gfx::BindFramebuffer(bound);
    }

    int Framebuffer::ReadEntityID(int x, int y) const {
        if (x < 0 || y < 0 || x >= (int)m_Width || y >= (int)m_Height) return -1;
        GLint id = -1;
        if (Gfx::IsVulkan()) { Gfx::ReadTexture(m_IdTex, 0, 0, (uint32_t)x, (uint32_t)y, 1, 1, Gfx::Format::R32I, &id, sizeof(id)); return id; }
        glNamedFramebufferReadBuffer(m_FBO, GL_COLOR_ATTACHMENT1);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_FBO);
        glReadPixels(x, y, 1, 1, GL_RED_INTEGER, GL_INT, &id);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        return id;
    }

    std::vector<int> Framebuffer::ReadEntityIDs(int x, int y, int w, int h) const {
        const int x0 = std::max(x, 0), y0 = std::max(y, 0);
        const int x1 = std::min(x + w, (int)m_Width), y1 = std::min(y + h, (int)m_Height);
        std::vector<int> ids;
        if (x1 <= x0 || y1 <= y0) return ids;
        std::vector<GLint> px(size_t(x1 - x0) * size_t(y1 - y0));
        if (Gfx::IsVulkan()) Gfx::ReadTexture(m_IdTex, 0, 0, (uint32_t)x0, (uint32_t)y0, uint32_t(x1 - x0), uint32_t(y1 - y0), Gfx::Format::R32I, px.data(), px.size() * 4);
        else {
            glNamedFramebufferReadBuffer(m_FBO, GL_COLOR_ATTACHMENT1);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m_FBO);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glReadPixels(x0, y0, x1 - x0, y1 - y0, GL_RED_INTEGER, GL_INT, px.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        }
        std::sort(px.begin(), px.end());
        px.erase(std::unique(px.begin(), px.end()), px.end());
        for (GLint id : px) if (id >= 0) ids.push_back(id);
        return ids;
    }

    float Framebuffer::ReadDepth(int x, int y) const {
        if (x < 0 || y < 0 || x >= (int)m_Width || y >= (int)m_Height) return 1.0f;
        float depth = 1.0f;
        if (Gfx::IsVulkan()) { Gfx::ReadTexture(m_Depth, 0, 0, (uint32_t)x, (uint32_t)y, 1, 1, Gfx::Format::Depth32F, &depth, sizeof(depth)); return depth; }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_FBO);
        glReadPixels(x, y, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        return depth;
    }

} // namespace Engine
