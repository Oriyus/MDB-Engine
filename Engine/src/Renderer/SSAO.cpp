#include "Renderer/SSAO.h"
#include "Renderer/Shader.h"
#include "Core/Log.h"

#include "RHI/Gfx.h"
#include <algorithm>

namespace Engine {

    static void MakeTarget(uint32_t w, uint32_t h, uint32_t& tex, uint32_t& fbo, Gfx::Format format) {
        tex = Gfx::CreateRenderTexture(format, w, h);   // linear, clamped
        fbo = Gfx::CreateFramebufferWith(tex);
    }

    SSAO::SSAO(uint32_t width, uint32_t height)
        : m_Width(std::max(width, 1u)), m_Height(std::max(height, 1u)) {
        m_VAO = Gfx::CreateVertexArray();
        Invalidate();
    }

    SSAO::~SSAO() {
        Destroy();
        Gfx::DeleteVertexArray(m_VAO);
    }

    void SSAO::Destroy() {
        if (m_RawFBO)  Gfx::DeleteFramebuffer(m_RawFBO);
        if (m_BlurFBO) Gfx::DeleteFramebuffer(m_BlurFBO);
        if (m_RawTex)  Gfx::DeleteTexture(m_RawTex);
        if (m_BlurTex) Gfx::DeleteTexture(m_BlurTex);
        m_RawFBO = m_BlurFBO = m_RawTex = m_BlurTex = 0;
    }

    void SSAO::Invalidate() {
        Destroy();
        MakeTarget(m_Width, m_Height, m_RawTex, m_RawFBO, Gfx::Format::RG16F);   // AO and the view depth (for the depth-aware blur)
        MakeTarget(m_Width, m_Height, m_BlurTex, m_BlurFBO, Gfx::Format::RG16F);  // blurred AO and the view depth (the upsample weighs by it)
    }

    void SSAO::Resize(uint32_t width, uint32_t height) {
        width = std::max(width, 1u);
        height = std::max(height, 1u);
        if (width == m_Width && height == m_Height) return;
        m_Width = width;
        m_Height = height;
        Invalidate();
    }

    void SSAO::Compute(uint32_t depthTexture, const glm::mat4& projection, Shader& aoShader, Shader& blurShader) {
        Gfx::SetDepthTest(false);
        Gfx::SetCull(Gfx::Cull::None);
        Gfx::SetBlend(-1, {});
        Gfx::BindVertexArray(m_VAO);

        // 1) raw occlusion from depth
        Gfx::BindFramebuffer(m_RawFBO);
        Gfx::Viewport(0, 0, (int)m_Width, (int)m_Height);
        aoShader.Bind();
        aoShader.SetInt("u_Depth", 0);
        aoShader.SetMat4("u_Proj", projection);
        aoShader.SetMat4("u_InvProj", glm::inverse(projection));
        aoShader.SetVec2("u_TargetSize", glm::vec2((float)m_Width, (float)m_Height));
        aoShader.SetFloat("u_Radius", Radius);
        aoShader.SetFloat("u_Bias", Bias);
        aoShader.SetInt("u_Samples", std::clamp(Samples, 1, 64));
        Gfx::BindTexture(0, depthTexture);
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);

        // 2) blur away the per-pixel noise
        Gfx::BindFramebuffer(m_BlurFBO);
        blurShader.Bind();
        blurShader.SetInt("u_AO", 0);
        Gfx::BindTexture(0, m_RawTex);              // AO + view depth: the blur weighs neighbours by depth
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);

        Gfx::BindVertexArray(0);
        Gfx::BindFramebuffer(0);
        Gfx::SetDepthTest(true);
        Gfx::SetCull(Gfx::Cull::Back);
    }

} // namespace Engine