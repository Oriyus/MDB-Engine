#include "Renderer/PostProcess.h"
#include "Renderer/Shader.h"
#include "Core/Log.h"
#include "RHI/Gfx.h"

#include <glad/glad.h>
#include <algorithm>

namespace Engine {

    PostProcess::PostProcess(uint32_t width, uint32_t height)
        : m_Width(std::max(width, 1u)), m_Height(std::max(height, 1u)) {
        m_VAO = Gfx::CreateVertexArray();   // core profile needs a VAO bound even with no vertex data
        Invalidate();
    }

    PostProcess::~PostProcess() {
        Destroy();
        Gfx::DeleteVertexArray(m_VAO);
    }

    void PostProcess::Destroy() {
        if (m_FBO)   Gfx::DeleteFramebuffer(m_FBO);
        if (m_Tex)   Gfx::DeleteTexture(m_Tex);
        if (m_AAFBO) Gfx::DeleteFramebuffer(m_AAFBO);
        if (m_AATex) Gfx::DeleteTexture(m_AATex);
        m_FBO = m_Tex = m_AAFBO = m_AATex = 0;
    }

    void PostProcess::Invalidate() {
        Destroy();

        auto make = [&](uint32_t& tex, uint32_t& fbo) {
            tex = Gfx::CreateRenderTexture(Gfx::Format::RGBA8, m_Width, m_Height);
            fbo = Gfx::CreateFramebufferWith(tex);
            };
        make(m_Tex, m_FBO);
        make(m_AATex, m_AAFBO);
    }

    void PostProcess::Resize(uint32_t width, uint32_t height) {
        width = std::max(width, 1u);
        height = std::max(height, 1u);
        if (width == m_Width && height == m_Height) return;
        m_Width = width;
        m_Height = height;
        Invalidate();
    }

    void PostProcess::Apply(uint32_t hdr, uint32_t ao, uint32_t bloom, Shader& shader, const PostSettings& s) {
        Gfx::BindFramebuffer(m_FBO);
        Gfx::Viewport(0, 0, (int)m_Width, (int)m_Height);

        Gfx::SetDepthTest(false);
        Gfx::SetCull(Gfx::Cull::None);

        shader.Bind();
        shader.SetInt("u_Scene", 0);
        shader.SetInt("u_AO", 1);
        shader.SetInt("u_Bloom", 2);
        shader.SetFloat("u_Exposure", s.Exposure);
        shader.SetInt("u_ToneMap", s.ToneMap);
        shader.SetInt("u_Gamma", s.Gamma ? 1 : 0);

        shader.SetInt("u_UseAO", (s.AOEnabled && ao) ? 1 : 0);
        shader.SetFloat("u_AOStrength", s.AOStrength);
        shader.SetInt("u_AODebug", s.AODebug ? 1 : 0);
        shader.SetInt("u_UseBloom", (s.BloomEnabled && bloom) ? 1 : 0);
        shader.SetFloat("u_BloomIntensity", s.BloomIntensity);

        // Colour grading. White balance as channel gains that keep the brightness (so it only shifts the colour)
        glm::vec3 wb(1.0f + 0.2f * s.Temperature + 0.1f * s.Tint, 1.0f - 0.1f * s.Tint, 1.0f - 0.2f * s.Temperature + 0.1f * s.Tint);
        wb /= glm::dot(wb, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        shader.SetVec3("u_WhiteBalance", wb);
        shader.SetFloat("u_Contrast", std::max(s.Contrast, 0.01f));
        shader.SetFloat("u_Saturation", std::max(s.Saturation, 0.0f));
        shader.SetVec3("u_ShadowTint", s.ShadowTint);
        shader.SetVec3("u_HighlightTint", s.HighlightTint);
        shader.SetFloat("u_Vignette", std::clamp(s.Vignette, 0.0f, 1.0f));
        shader.SetFloat("u_Grain", std::max(s.Grain, 0.0f));
        shader.SetFloat("u_GrainSeed", (float)(m_Frame++ % 997));     // a new pattern every frame
        shader.SetFloat("u_Chromatic", std::clamp(s.Chromatic, 0.0f, 1.0f));
        shader.SetInt("u_ColorVision", std::clamp(s.ColorVision, 0, 3));
        shader.SetFloat("u_ColorVisionStrength", std::clamp(s.ColorVisionStrength, 0.0f, 1.0f));
        shader.SetInt("u_ColorVisionSimulate", s.ColorVisionSimulate ? 1 : 0);

        Gfx::BindTexture(0, hdr);
        Gfx::BindTexture(1, ao);       // 0 simply unbinds when the effect is off
        Gfx::BindTexture(2, bloom);
        Gfx::BindVertexArray(m_VAO);
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
        Gfx::BindVertexArray(0);

        Gfx::SetDepthTest(true);
        Gfx::SetCull(Gfx::Cull::Back);
        Gfx::BindFramebuffer(0);
    }

    void PostProcess::ApplyFinal(Shader& fxaa, Shader& sharpen, bool useFXAA, float sharpenAmount) {
        m_UseAA = false;
        const bool doSharpen = sharpenAmount > 0.001f;
        if (!useFXAA && !doSharpen) return;

        Gfx::Viewport(0, 0, (int)m_Width, (int)m_Height);
        Gfx::SetDepthTest(false);
        Gfx::SetCull(Gfx::Cull::None);
        Gfx::BindVertexArray(m_VAO);
        auto pass = [&](Shader& shader) {      // read the current output, write the other target
            Gfx::BindFramebuffer(m_UseAA ? m_FBO : m_AAFBO);
            shader.Bind();
            shader.SetInt("u_Src", 0);
            Gfx::BindTexture(0, m_UseAA ? m_AATex : m_Tex);
            Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
            m_UseAA = !m_UseAA;
        };
        if (useFXAA) pass(fxaa);
        if (doSharpen) {
            sharpen.Bind();
            sharpen.SetFloat("u_Sharpen", std::min(sharpenAmount, 1.0f));
            pass(sharpen);
        }
        Gfx::BindTexture(0, 0);
        Gfx::BindVertexArray(0);
        Gfx::SetDepthTest(true);
        Gfx::SetCull(Gfx::Cull::Back);
        Gfx::BindFramebuffer(0);
    }

    void PostProcess::ApplyPass(Shader& shader, const std::function<void(Shader&, uint32_t)>& setup) {
        const uint32_t src = m_UseAA ? m_AATex : m_Tex;
        Gfx::Viewport(0, 0, (int)m_Width, (int)m_Height);
        Gfx::SetDepthTest(false);
        Gfx::SetCull(Gfx::Cull::None);
        Gfx::BindVertexArray(m_VAO);
        Gfx::BindFramebuffer(m_UseAA ? m_FBO : m_AAFBO);
        shader.Bind();
        shader.SetInt("u_Src", 0);
        Gfx::BindTexture(0, src);
        if (setup) setup(shader, src);
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
        m_UseAA = !m_UseAA;
        Gfx::BindTexture(0, 0);
        Gfx::BindVertexArray(0);
        Gfx::SetDepthTest(true);
        Gfx::SetCull(Gfx::Cull::Back);
        Gfx::BindFramebuffer(0);
    }

} // namespace Engine