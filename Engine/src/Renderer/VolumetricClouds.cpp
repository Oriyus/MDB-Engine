#include "Renderer/VolumetricClouds.h"
#include "Renderer/Camera.h"
#include "Renderer/Shader.h"
#include "Scene/Scene.h"
#include "Scene/Sky.h"
#include "Core/Log.h"
#include "RHI/Gfx.h"
#include <algorithm>
#include <chrono>
#include <vector>
#include <cmath>

namespace Engine {

    namespace {
        constexpr int kShapeSize = 64, kDetailSize = 32;

        uint32_t MakeTarget(uint32_t w, uint32_t h, Gfx::Format format) {
            // float32 isn't filterable everywhere (WebGL): nearest for it, linear otherwise; clamped
            return Gfx::CreateRenderTexture(format, w, h, format != Gfx::Format::R32F);
        }
        // A fullscreen triangle with no depth, blend or culling (the defaults are put back by the caller)
        void Plain() {
            Gfx::SetDepthTest(false);
            Gfx::SetBlend(-1, {});
            Gfx::SetCull(Gfx::Cull::None);
        }
        void Defaults() {
            Gfx::SetDepthTest(true);
            Gfx::SetCull(Gfx::Cull::Back);
        }
    }

    bool VolumetricClouds::Active(const SkySettings& sky) {
        return sky.Physical && sky.VolumetricClouds && sky.Clouds > 0.0f && sky.CloudDensity > 0.0f;
    }

    float VolumetricClouds::ShadowArea(const SkySettings& sky) { return 16000.0f * std::clamp(sky.CloudScale, 0.05f, 1.0f); }

    VolumetricClouds::VolumetricClouds(const std::string& shaderDir) : m_ShaderDir(shaderDir) {
        m_VAO = Gfx::CreateVertexArray();
    }

    VolumetricClouds::~VolumetricClouds() {
        uint32_t tex[] = { m_Shape, m_Detail, m_Light, m_Dist, m_History[0], m_History[1], m_ShadowTex };
        for (uint32_t t : tex) if (t) Gfx::DeleteTexture(t);
        for (uint32_t fb : { m_FBO, m_HistoryFBO[0], m_HistoryFBO[1], m_ShadowFBO }) if (fb) Gfx::DeleteFramebuffer(fb);
        Gfx::DeleteVertexArray(m_VAO);
    }

    void VolumetricClouds::Reload() {
        for (auto* s : { m_March.get(), m_Resolve.get(), m_Composite.get(), m_Shadow.get() }) if (s) s->Reload();
        if (m_Noise) {                       // the noise shader changed: make the volumes again
            m_Noise->Reload();
            if (m_Shape) Gfx::DeleteTexture(m_Shape);
            if (m_Detail) Gfx::DeleteTexture(m_Detail);
            m_Shape = m_Detail = 0;
        }
        m_HistoryValid = false;
    }

    void VolumetricClouds::MakeNoise() {
        if (m_Shape && m_Detail) return;
        const auto start = std::chrono::steady_clock::now();
        if (!m_Noise) m_Noise = std::make_unique<Shader>(m_ShaderDir + "tonemap.vert", m_ShaderDir + "cloud_noise.frag");
        int viewport[4];
        Gfx::GetViewport(viewport);
        const uint32_t target = Gfx::BoundFramebuffer();
        Plain();
        Gfx::BindVertexArray(m_VAO);
        m_Noise->Bind();
        auto make = [&](uint32_t& tex, int size, int kind) {
            Gfx::TextureDesc d;
            d.Type = Gfx::TextureType::Tex3D;
            d.Fmt = Gfx::Format::RGBA8;
            d.Width = d.Height = d.Layers = (uint32_t)size;
            tex = Gfx::CreateTexture(d);
            Gfx::SamplerDesc s;                    // linear, repeating, no mips
            s.Mipmaps = false;
            Gfx::SetSampler(tex, s);
            m_Noise->SetInt("u_Kind", kind);
            m_Noise->SetFloat("u_Size", (float)size);
            // a framebuffer per slice (attachments are not changed while drawing: Vulkan's passes keep theirs)
            std::vector<uint32_t> fbos((size_t)size);
            for (int z = 0; z < size; z++) {
                fbos[(size_t)z] = Gfx::CreateFramebuffer();
                Gfx::FramebufferTexture(fbos[(size_t)z], 0, tex, 0, z);
                Gfx::FramebufferDrawBuffers(fbos[(size_t)z], 1);
                Gfx::BindFramebuffer(fbos[(size_t)z]);
                Gfx::Viewport(0, 0, size, size);
                m_Noise->SetFloat("u_Slice", (float)z);
                Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
            }
            Gfx::BindFramebuffer(target);
            for (uint32_t fb : fbos) Gfx::DeleteFramebuffer(fb);
        };
        if (!m_Shape) make(m_Shape, kShapeSize, 0);
        if (!m_Detail) make(m_Detail, kDetailSize, 1);
        Gfx::BindVertexArray(0);
        Gfx::BindFramebuffer(target);
        Gfx::Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        Defaults();
        ENGINE_INFO("Volumetric clouds: noise volumes made in {:.1f} ms",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }

    void VolumetricClouds::Resize(uint32_t w, uint32_t h) {
        w = std::max(w / 2, 1u); h = std::max(h / 2, 1u);
        if (w == m_Width && h == m_Height && m_Light) return;
        uint32_t tex[] = { m_Light, m_Dist, m_History[0], m_History[1] };
        for (uint32_t t : tex) if (t) Gfx::DeleteTexture(t);
        for (uint32_t fb : { m_FBO, m_HistoryFBO[0], m_HistoryFBO[1] }) if (fb) Gfx::DeleteFramebuffer(fb);
        m_Light = MakeTarget(w, h, Gfx::Format::RGBA16F);
        m_Dist = MakeTarget(w, h, Gfx::Format::R32F);
        m_History[0] = MakeTarget(w, h, Gfx::Format::RGBA16F);
        m_History[1] = MakeTarget(w, h, Gfx::Format::RGBA16F);
        m_FBO = Gfx::CreateFramebufferWith(m_Light);              // the march: light + distance
        Gfx::FramebufferTexture(m_FBO, 1, m_Dist);
        Gfx::FramebufferDrawBuffers(m_FBO, 0b11);
        m_HistoryFBO[0] = Gfx::CreateFramebufferWith(m_History[0]);
        m_HistoryFBO[1] = Gfx::CreateFramebufferWith(m_History[1]);
        m_Width = w; m_Height = h;
        m_HistoryValid = false;
    }

    void VolumetricClouds::SetCloudUniforms(Shader& s, const SkySettings& sky, const Frame& f) const {
        s.SetInt("u_CloudShape", 4);
        s.SetInt("u_CloudDetail", 5);
        s.SetVec4("u_CloudLayer", glm::vec4(sky.CloudBottom, std::max(sky.CloudThickness, 10.0f), std::clamp(sky.Clouds, 0.0f, 1.0f),
                                            std::clamp(sky.CloudDensity, 0.0f, 2.0f)));
        // the wind carries the shapes (an offset growing with time; wrapped at the shapes' repeat, so no float drift)
        const float repeat = 14000.0f * std::max(sky.CloudScale, 0.05f);
        const glm::vec2 off = f.Wind * f.Time;
        s.SetVec4("u_CloudMove", glm::vec4(std::fmod(off.x, repeat), std::fmod(off.y, repeat), std::max(sky.CloudScale, 0.05f), std::fmod(f.Time, 10000.0f)));
        Gfx::BindTexture(4, m_Shape);
        Gfx::BindTexture(5, m_Detail);
    }

    void VolumetricClouds::UpdateShadow(Scene& scene, const SkySettings& sky, const Frame& f, const glm::vec3& cameraPos) {
        scene.CloudShadowMap = 0;
        if (!Active(sky) || sky.CloudShadows <= 0.0f || f.SunDir.y < 0.02f) return;
#ifdef __EMSCRIPTEN__
        return;                              // lit.frag on the web has no sampler left for it
#endif
        MakeNoise();
        if (!m_Shadow) {
            m_Shadow = std::make_unique<Shader>(m_ShaderDir + "tonemap.vert", m_ShaderDir + "cloud_shadow.frag");
            m_Shadow->QuietMissing = true;    // no detail noise
        }
        if (!m_ShadowTex) {
            m_ShadowTex = MakeTarget(ShadowSize, ShadowSize, Gfx::Format::R16F);
            m_ShadowFBO = Gfx::CreateFramebufferWith(m_ShadowTex);
        }
        // Centred on where the camera's own sun ray meets the layer, snapped to whole texels (no swimming as it moves)
        const glm::vec3 sun = glm::normalize(f.SunDir);
        const glm::vec3 above = cameraPos + sun * std::max(sky.CloudBottom - cameraPos.y, 0.0f) / std::max(sun.y, 0.02f);
        const float area = ShadowArea(sky);
        const float texel = area / ShadowSize;
        const glm::vec2 origin = glm::floor(glm::vec2(above.x, above.z) / texel) * texel - area * 0.5f;

        int viewport[4];
        Gfx::GetViewport(viewport);
        const uint32_t target = Gfx::BoundFramebuffer();
        Gfx::BindFramebuffer(m_ShadowFBO);
        Gfx::Viewport(0, 0, ShadowSize, ShadowSize);
        Plain();
        m_Shadow->Bind();
        SetCloudUniforms(*m_Shadow, sky, f);
        m_Shadow->SetVec4("u_ShadowArea", glm::vec4(origin, area, 0.0f));
        m_Shadow->SetVec3("u_SunDir", sun);
        Gfx::BindVertexArray(m_VAO);
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
        Gfx::BindVertexArray(0);
        Gfx::BindFramebuffer(target);
        Gfx::Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        Defaults();

        scene.CloudShadowMap = m_ShadowTex;
        scene.CloudShadowArea = glm::vec4(origin, 1.0f / area, std::clamp(sky.CloudShadows, 0.0f, 1.0f));
        scene.CloudShadowBase = sky.CloudBottom;
        scene.CloudShadowSun = sun;
    }

    void VolumetricClouds::Render(const SkySettings& sky, const Frame& f, const Camera& camera, const Camera& view, uint32_t envCube,
                                  uint32_t width, uint32_t height, const Environment::PhysicalSky& physical) {
        if (!Active(sky) || !envCube) return;
        MakeNoise();
        Resize(width, height);
        if (!m_March) {
            m_March = std::make_unique<Shader>(m_ShaderDir + "tonemap.vert", m_ShaderDir + "clouds.frag");
            m_Resolve = std::make_unique<Shader>(m_ShaderDir + "tonemap.vert", m_ShaderDir + "clouds_resolve.frag");
            m_Composite = std::make_unique<Shader>(m_ShaderDir + "tonemap.vert", m_ShaderDir + "clouds_composite.frag");
            m_March->QuietMissing = true;     // given every sky uniform, uses some
        }
        const glm::mat4 vp = camera.GetViewProjection();
        const glm::mat4 invVP = glm::inverse(vp);
        int viewport[4];
        Gfx::GetViewport(viewport);
        const uint32_t target = Gfx::BoundFramebuffer();
        Plain();
        Gfx::SetDepthWrite(false);
        Gfx::BindVertexArray(m_VAO);
        Gfx::BindFramebuffer(m_FBO);
        Gfx::Viewport(0, 0, (int)m_Width, (int)m_Height);

        // 1. March: light + transmittance, and the cloud's distance
        m_March->Bind();
        Environment::SetSkyUniforms(*m_March, physical);
        SetCloudUniforms(*m_March, sky, f);
        m_March->SetMat4("u_InvViewProj", invVP);
        m_March->SetVec3("u_CamPos", camera.Position);
        m_March->SetInt("u_Frame", (int)(m_Frame++ & 0x7FFFFFFF));
        m_March->SetInt("u_Steps", std::clamp(Steps, 8, 128));
        m_March->SetInt("u_Env", 6);
        Gfx::BindTexture(6, envCube);
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);

        // 2. Resolve into the other history texture
        const int next = 1 - m_HistoryIndex;
        Gfx::BindFramebuffer(m_HistoryFBO[next]);
        Gfx::Viewport(0, 0, (int)m_Width, (int)m_Height);
        m_Resolve->Bind();
        m_Resolve->SetInt("u_Current", 0);
        m_Resolve->SetInt("u_CurrentDist", 1);
        m_Resolve->SetInt("u_History", 2);
        m_Resolve->SetMat4("u_InvViewProj", invVP);
        m_Resolve->SetMat4("u_PrevViewProj", m_PrevViewProj);
        m_Resolve->SetVec3("u_CamPos", camera.Position);
        m_Resolve->SetInt("u_HistoryValid", m_HistoryValid ? 1 : 0);
        m_Resolve->SetFloat("u_Blend", 0.12f);
        Gfx::BindTexture(0, m_Light);
        Gfx::BindTexture(1, m_Dist);
        Gfx::BindTexture(2, m_History[m_HistoryIndex]);
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
        m_HistoryIndex = next;
        m_HistoryValid = true;
        m_PrevViewProj = vp;

        // 3. Composite over the scene (depth tested, not written; entity IDs kept so clicks pick through)
        Gfx::BindFramebuffer(target);
        Gfx::Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        Gfx::SetDepthTest(true);
        Gfx::SetDepthFunc(Gfx::Compare::Less);
        Gfx::BlendState over;
        over.On = true;
        over.Src = over.SrcA = Gfx::BlendFactor::One;
        over.Dst = over.DstA = Gfx::BlendFactor::SrcAlpha;
        Gfx::SetBlend(0, over);
        Gfx::SetColorMask(1, false, false, false, false);
        m_Composite->Bind();
        m_Composite->SetInt("u_Clouds", 0);
        m_Composite->SetInt("u_CloudDist", 1);
        m_Composite->SetMat4("u_InvViewProj", glm::inverse(view.GetViewProjection()));
        m_Composite->SetMat4("u_ViewProj", view.GetViewProjection());
        m_Composite->SetVec3("u_CamPos", view.Position);
        m_Composite->SetFloat("u_Intensity", f.Intensity);
        Gfx::BindTexture(0, m_History[m_HistoryIndex]);
        Gfx::BindTexture(1, m_Dist);
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
        Gfx::SetColorMask(1, true, true, true, true);
        Gfx::SetBlend(-1, {});
        Gfx::SetDepthWrite(true);
        Gfx::SetCull(Gfx::Cull::Back);
        Gfx::BindVertexArray(0);
        for (uint32_t u : { 0u, 1u, 2u, 4u, 5u, 6u }) Gfx::BindTexture(u, 0);
    }

} // namespace Engine
