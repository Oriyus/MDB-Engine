#include "Renderer/VolumetricClouds.h"
#include "Renderer/Camera.h"
#include "Renderer/Shader.h"
#include "Scene/Scene.h"
#include "Scene/Sky.h"
#include "Core/Log.h"
#include <glad/glad.h>
#include <algorithm>
#include <chrono>
#include <cmath>

namespace Engine {

    namespace {
        constexpr int kShapeSize = 64, kDetailSize = 32;

        uint32_t MakeTarget(uint32_t w, uint32_t h, GLenum format) {
            uint32_t t = 0;
            glCreateTextures(GL_TEXTURE_2D, 1, &t);
            glTextureStorage2D(t, 1, format, (GLsizei)w, (GLsizei)h);
            const GLint filter = format == GL_R32F ? GL_NEAREST : GL_LINEAR;   // float32 isn't filterable everywhere (WebGL)
            glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, filter);
            glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, filter);
            glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            return t;
        }
    }

    bool VolumetricClouds::Active(const SkySettings& sky) {
        return sky.Physical && sky.VolumetricClouds && sky.Clouds > 0.0f && sky.CloudDensity > 0.0f;
    }

    float VolumetricClouds::ShadowArea(const SkySettings& sky) { return 16000.0f * std::clamp(sky.CloudScale, 0.05f, 1.0f); }

    VolumetricClouds::VolumetricClouds(const std::string& shaderDir) : m_ShaderDir(shaderDir) {
        glCreateVertexArrays(1, &m_VAO);
        glCreateFramebuffers(1, &m_FBO);
    }

    VolumetricClouds::~VolumetricClouds() {
        uint32_t tex[] = { m_Shape, m_Detail, m_Light, m_Dist, m_History[0], m_History[1], m_ShadowTex };
        for (uint32_t t : tex) if (t) glDeleteTextures(1, &t);
        glDeleteFramebuffers(1, &m_FBO);
        if (m_ShadowFBO) glDeleteFramebuffers(1, &m_ShadowFBO);
        glDeleteVertexArrays(1, &m_VAO);
    }

    void VolumetricClouds::Reload() {
        for (auto* s : { m_March.get(), m_Resolve.get(), m_Composite.get(), m_Shadow.get() }) if (s) s->Reload();
        if (m_Noise) {                       // the noise shader changed: make the volumes again
            m_Noise->Reload();
            if (m_Shape) glDeleteTextures(1, &m_Shape);
            if (m_Detail) glDeleteTextures(1, &m_Detail);
            m_Shape = m_Detail = 0;
        }
        m_HistoryValid = false;
    }

    void VolumetricClouds::MakeNoise() {
        if (m_Shape && m_Detail) return;
        const auto start = std::chrono::steady_clock::now();
        if (!m_Noise) m_Noise = std::make_unique<Shader>(m_ShaderDir + "tonemap.vert", m_ShaderDir + "cloud_noise.frag");
        GLint viewport[4], target = 0;
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
        uint32_t fbo = 0;
        glCreateFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glBindVertexArray(m_VAO);
        m_Noise->Bind();
        auto make = [&](uint32_t& tex, int size, int kind) {
            glCreateTextures(GL_TEXTURE_3D, 1, &tex);
            glTextureStorage3D(tex, 1, GL_RGBA8, size, size, size);
            glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_REPEAT);
            glTextureParameteri(tex, GL_TEXTURE_WRAP_R, GL_REPEAT);
            m_Noise->SetInt("u_Kind", kind);
            m_Noise->SetFloat("u_Size", (float)size);
            glViewport(0, 0, size, size);
            for (int z = 0; z < size; z++) {
                glNamedFramebufferTextureLayer(fbo, GL_COLOR_ATTACHMENT0, tex, 0, z);
                const GLenum buf = GL_COLOR_ATTACHMENT0;
                glNamedFramebufferDrawBuffers(fbo, 1, &buf);
                m_Noise->SetFloat("u_Slice", (float)z);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
        };
        if (!m_Shape) make(m_Shape, kShapeSize, 0);
        if (!m_Detail) make(m_Detail, kDetailSize, 1);
        glBindVertexArray(0);
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)target);
        glDeleteFramebuffers(1, &fbo);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);
        ENGINE_INFO("Volumetric clouds: noise volumes made in {:.1f} ms",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }

    void VolumetricClouds::Resize(uint32_t w, uint32_t h) {
        w = std::max(w / 2, 1u); h = std::max(h / 2, 1u);
        if (w == m_Width && h == m_Height && m_Light) return;
        uint32_t tex[] = { m_Light, m_Dist, m_History[0], m_History[1] };
        for (uint32_t t : tex) if (t) glDeleteTextures(1, &t);
        m_Light = MakeTarget(w, h, GL_RGBA16F);
        m_Dist = MakeTarget(w, h, GL_R32F);
        m_History[0] = MakeTarget(w, h, GL_RGBA16F);
        m_History[1] = MakeTarget(w, h, GL_RGBA16F);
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
        glBindTextureUnit(4, m_Shape);
        glBindTextureUnit(5, m_Detail);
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
            m_ShadowTex = MakeTarget(ShadowSize, ShadowSize, GL_R16F);
            glCreateFramebuffers(1, &m_ShadowFBO);
            glNamedFramebufferTexture(m_ShadowFBO, GL_COLOR_ATTACHMENT0, m_ShadowTex, 0);
        }
        // Centred on where the camera's own sun ray meets the layer, snapped to whole texels (no swimming as it moves)
        const glm::vec3 sun = glm::normalize(f.SunDir);
        const glm::vec3 above = cameraPos + sun * std::max(sky.CloudBottom - cameraPos.y, 0.0f) / std::max(sun.y, 0.02f);
        const float area = ShadowArea(sky);
        const float texel = area / ShadowSize;
        const glm::vec2 origin = glm::floor(glm::vec2(above.x, above.z) / texel) * texel - area * 0.5f;

        GLint viewport[4], target = 0;
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
        glBindFramebuffer(GL_FRAMEBUFFER, m_ShadowFBO);
        glViewport(0, 0, ShadowSize, ShadowSize);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        m_Shadow->Bind();
        SetCloudUniforms(*m_Shadow, sky, f);
        m_Shadow->SetVec4("u_ShadowArea", glm::vec4(origin, area, 0.0f));
        m_Shadow->SetVec3("u_SunDir", sun);
        glBindVertexArray(m_VAO);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)target);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);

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
        GLint viewport[4], target = 0;
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glBindVertexArray(m_VAO);
        glBindFramebuffer(GL_FRAMEBUFFER, m_FBO);
        glViewport(0, 0, (GLsizei)m_Width, (GLsizei)m_Height);

        // 1. March: light + transmittance, and the cloud's distance
        glNamedFramebufferTexture(m_FBO, GL_COLOR_ATTACHMENT0, m_Light, 0);
        glNamedFramebufferTexture(m_FBO, GL_COLOR_ATTACHMENT1, m_Dist, 0);
        const GLenum two[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
        glNamedFramebufferDrawBuffers(m_FBO, 2, two);
        m_March->Bind();
        Environment::SetSkyUniforms(*m_March, physical);
        SetCloudUniforms(*m_March, sky, f);
        m_March->SetMat4("u_InvViewProj", invVP);
        m_March->SetVec3("u_CamPos", camera.Position);
        m_March->SetInt("u_Frame", (int)(m_Frame++ & 0x7FFFFFFF));
        m_March->SetInt("u_Steps", std::clamp(Steps, 8, 128));
        m_March->SetInt("u_Env", 6);
        glBindTextureUnit(6, envCube);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        // 2. Resolve into the other history texture
        const int next = 1 - m_HistoryIndex;
        glNamedFramebufferTexture(m_FBO, GL_COLOR_ATTACHMENT0, m_History[next], 0);
        glNamedFramebufferTexture(m_FBO, GL_COLOR_ATTACHMENT1, 0, 0);
        const GLenum one = GL_COLOR_ATTACHMENT0;
        glNamedFramebufferDrawBuffers(m_FBO, 1, &one);
        m_Resolve->Bind();
        m_Resolve->SetInt("u_Current", 0);
        m_Resolve->SetInt("u_CurrentDist", 1);
        m_Resolve->SetInt("u_History", 2);
        m_Resolve->SetMat4("u_InvViewProj", invVP);
        m_Resolve->SetMat4("u_PrevViewProj", m_PrevViewProj);
        m_Resolve->SetVec3("u_CamPos", camera.Position);
        m_Resolve->SetInt("u_HistoryValid", m_HistoryValid ? 1 : 0);
        m_Resolve->SetFloat("u_Blend", 0.12f);
        glBindTextureUnit(0, m_Light);
        glBindTextureUnit(1, m_Dist);
        glBindTextureUnit(2, m_History[m_HistoryIndex]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        m_HistoryIndex = next;
        m_HistoryValid = true;
        m_PrevViewProj = vp;

        // 3. Composite over the scene (depth tested, not written; entity IDs kept so clicks pick through)
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)target);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glEnable(GL_BLEND);
        glBlendFunci(0, GL_ONE, GL_SRC_ALPHA);
        glColorMaski(1, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        m_Composite->Bind();
        m_Composite->SetInt("u_Clouds", 0);
        m_Composite->SetInt("u_CloudDist", 1);
        m_Composite->SetMat4("u_InvViewProj", glm::inverse(view.GetViewProjection()));
        m_Composite->SetMat4("u_ViewProj", view.GetViewProjection());
        m_Composite->SetVec3("u_CamPos", view.Position);
        m_Composite->SetFloat("u_Intensity", f.Intensity);
        glBindTextureUnit(0, m_History[m_HistoryIndex]);
        glBindTextureUnit(1, m_Dist);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
        glEnable(GL_CULL_FACE);
        glBindVertexArray(0);
        for (uint32_t u : { 0u, 1u, 2u, 4u, 5u, 6u }) glBindTextureUnit(u, 0);
    }

} // namespace Engine
