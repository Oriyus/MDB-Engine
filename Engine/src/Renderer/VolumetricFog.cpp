#include "Renderer/VolumetricFog.h"
#include "Renderer/Shader.h"
#include "Renderer/Camera.h"
#include "Scene/Scene.h"

#include "RHI/Gfx.h"
#include <algorithm>
#include <cmath>

namespace Engine {

    VolumetricFog::VolumetricFog() {
        m_VAO = Gfx::CreateVertexArray();
    }

    VolumetricFog::~VolumetricFog() {
        if (m_FBO) Gfx::DeleteFramebuffer(m_FBO);
        for (uint32_t t : { m_Near, m_Far, m_Range }) if (t) Gfx::DeleteTexture(t);
        if (m_VAO) Gfx::DeleteVertexArray(m_VAO);
    }

    void VolumetricFog::Resize(uint32_t width, uint32_t height) {
        const uint32_t w = std::max(1u, (width + 1) / 2), h = std::max(1u, (height + 1) / 2);
        if (m_Near && w == m_Width && h == m_Height) return;
        if (m_FBO) Gfx::DeleteFramebuffer(m_FBO);
        for (uint32_t t : { m_Near, m_Far, m_Range }) if (t) Gfx::DeleteTexture(t);
        auto make = [&](Gfx::Format format) { return Gfx::CreateRenderTexture(format, w, h, false); };   // nearest, clamped
        m_Near = make(Gfx::Format::RGBA16F);  // rgb in-scattered light, a transmittance, to the block's nearest depth
        m_Far = make(Gfx::Format::RGBA16F);   // the same to its farthest depth
        m_Range = make(Gfx::Format::RG32F);   // those two distances
        m_FBO = Gfx::CreateFramebufferWith(m_Near);
        Gfx::FramebufferTexture(m_FBO, 1, m_Far);
        Gfx::FramebufferTexture(m_FBO, 2, m_Range);
        Gfx::FramebufferDrawBuffers(m_FBO, 0b111);
        m_Width = w;
        m_Height = h;
    }

    void VolumetricFog::Render(Scene& scene, const Camera& camera, Shader& march, Shader& composite, const DrawList& list,
                               const ShadowContext* shadows, const Environment* env, uint32_t depthTex,
                               uint32_t width, uint32_t height, const VolumetricFogSettings& s) {
        const auto now = std::chrono::steady_clock::now();
        m_Time += std::clamp(std::chrono::duration<float>(now - m_Last).count(), 0.0f, 0.1f);
        m_Last = now;
        Resize(width, height);

        const uint32_t target = Gfx::BoundFramebuffer();
        int viewport[4];
        Gfx::GetViewport(viewport);

        // 1) March at half resolution
        march.QuietMissing = true;                  // it takes only part of the lighting uniforms
        march.Bind();
        scene.SetLightingUniforms(camera, march, list, shadows, env);
        march.SetInt("u_Depth", 9);
        march.SetMat4("u_InvViewProjection", glm::inverse(camera.GetViewProjection()));
        march.SetFloat("u_Density", std::max(s.Density, 0.0f));
        march.SetFloat("u_HeightFalloff", std::max(s.HeightFalloff, 0.05f));
        march.SetFloat("u_BaseHeight", s.BaseHeight);
        march.SetVec3("u_FogColor", glm::pow(glm::clamp(s.Color, glm::vec3(0.0f), glm::vec3(1.0f)), glm::vec3(2.2f)));
        march.SetFloat("u_Anisotropy", std::clamp(s.Anisotropy, -0.95f, 0.95f));
        march.SetFloat("u_SunScale", s.SunIntensity);
        march.SetInt("u_FogPointShadows", s.PointShadows ? 1 : 0);
        march.SetFloat("u_AmbientScale", s.AmbientIntensity);
        march.SetFloat("u_PointScale", s.PointLightIntensity);
        march.SetFloat("u_NoiseScale", std::max(s.NoiseScale, 0.001f));
        march.SetFloat("u_NoiseAmount", std::clamp(s.NoiseAmount, 0.0f, 1.0f));
        const float a = glm::radians(s.WindDirection);
        march.SetVec3("u_Wind", glm::vec3(std::cos(a), 0.05f, std::sin(a)) * (s.WindSpeed * m_Time));
        march.SetFloat("u_MaxDistance", std::max(s.MaxDistance, 1.0f));
        march.SetInt("u_Steps", std::clamp(s.Steps, 8, 96));
        Gfx::BindTexture(9, depthTex);

        Gfx::BindFramebuffer(m_FBO);
        Gfx::Viewport(0, 0, (int)m_Width, (int)m_Height);
        Gfx::SetDepthTest(false);
        Gfx::SetDepthWrite(false);
        Gfx::SetBlend(-1, {});
        Gfx::BindVertexArray(m_VAO);
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);

        // 2) Blend into the target: colour x transmittance + in-scattered light
        Gfx::BindFramebuffer(target);
        Gfx::Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        composite.Bind();
        composite.SetInt("u_NearFog", 10);
        composite.SetInt("u_FarFog", 11);
        composite.SetInt("u_Range", 12);
        composite.SetFloat("u_MaxDistance", std::max(s.MaxDistance, 1.0f));
        composite.SetInt("u_Depth", 9);
        composite.SetMat4("u_InvProjection", glm::inverse(camera.GetProjection()));
        Gfx::BindTexture(10, m_Near);
        Gfx::BindTexture(11, m_Far);
        Gfx::BindTexture(12, m_Range);
        Gfx::BlendState over;
        over.On = true;
        over.Src = over.SrcA = Gfx::BlendFactor::One;
        over.Dst = over.DstA = Gfx::BlendFactor::SrcAlpha;
        Gfx::SetBlend(0, over);
        Gfx::SetColorMask(1, false, false, false, false);   // entity IDs stay (clicks pick through fog)
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
        Gfx::SetColorMask(1, true, true, true, true);
        Gfx::SetBlend(-1, {});
        Gfx::BindVertexArray(0);
        Gfx::SetDepthWrite(true);
        Gfx::SetDepthTest(true);
    }

} // namespace Engine
