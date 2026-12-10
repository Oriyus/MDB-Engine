#include "Renderer/Bloom.h"
#include "Renderer/Shader.h"
#include "Core/Log.h"

#include "RHI/Gfx.h"
#include <algorithm>

namespace Engine {

    Bloom::Bloom(uint32_t width, uint32_t height)
        : m_Width(std::max(width, 1u)), m_Height(std::max(height, 1u)) {
        m_VAO = Gfx::CreateVertexArray();
        Invalidate();
    }

    Bloom::~Bloom() {
        Destroy();
        Gfx::DeleteVertexArray(m_VAO);
    }

    void Bloom::Destroy() {
        for (auto& l : m_Levels) {
            if (l.FBO) Gfx::DeleteFramebuffer(l.FBO);
            if (l.Tex) Gfx::DeleteTexture(l.Tex);
            l = Level{};
        }
    }

    void Bloom::Invalidate() {
        Destroy();
        uint32_t w = std::max(m_Width / 2, 1u);     // level 0 is half resolution
        uint32_t h = std::max(m_Height / 2, 1u);
        for (auto& l : m_Levels) {
            l.W = w;
            l.H = h;
            l.Tex = Gfx::CreateRenderTexture(Gfx::Format::RGBA16F, w, h);   // linear, clamped
            l.FBO = Gfx::CreateFramebufferWith(l.Tex);

            w = std::max(w / 2, 1u);
            h = std::max(h / 2, 1u);
        }
    }

    void Bloom::Resize(uint32_t width, uint32_t height) {
        width = std::max(width, 1u);
        height = std::max(height, 1u);
        if (width == m_Width && height == m_Height) return;
        m_Width = width;
        m_Height = height;
        Invalidate();
    }

    void Bloom::Compute(uint32_t hdrTexture, Shader& down, Shader& up) {
        Gfx::SetDepthTest(false);
        Gfx::SetCull(Gfx::Cull::None);
        Gfx::SetBlend(-1, {});
        Gfx::BindVertexArray(m_VAO);

        // Downsample chain: scene -> level 0 (with threshold) -> level 1 -> ... each half the size
        down.Bind();
        down.SetInt("u_Src", 0);
        down.SetFloat("u_Threshold", Threshold);
        down.SetFloat("u_Knee", Knee);
        down.SetFloat("u_MaxBrightness", MaxBrightness);

        uint32_t src = hdrTexture;
        for (uint32_t i = 0; i < Levels; i++) {
            Gfx::BindFramebuffer(m_Levels[i].FBO);
            Gfx::Viewport(0, 0, (int)m_Levels[i].W, (int)m_Levels[i].H);
            down.SetInt("u_FirstPass", i == 0 ? 1 : 0);
            Gfx::BindTexture(0, src);
            Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
            src = m_Levels[i].Tex;
        }

        // Upsample chain: blur each level and ADD it onto the larger one above it
        up.Bind();
        up.SetInt("u_Src", 0);
        up.SetFloat("u_Radius", Radius);
        Gfx::BlendState add;
        add.On = true;
        add.Src = add.Dst = add.SrcA = add.DstA = Gfx::BlendFactor::One;
        Gfx::SetBlend(0, add);
        for (int i = (int)Levels - 2; i >= 0; i--) {
            Gfx::BindFramebuffer(m_Levels[i].FBO);
            Gfx::Viewport(0, 0, (int)m_Levels[i].W, (int)m_Levels[i].H);
            Gfx::BindTexture(0, m_Levels[i + 1].Tex);
            Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
        }
        Gfx::SetBlend(-1, {});

        Gfx::BindVertexArray(0);
        Gfx::BindFramebuffer(0);
        Gfx::SetDepthTest(true);
        Gfx::SetCull(Gfx::Cull::Back);
    }

} // namespace Engine