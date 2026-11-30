#include "Renderer/ReflectionProbes.h"
#include "Renderer/Camera.h"
#include "Renderer/DrawList.h"
#include "Renderer/Environment.h"
#include "Renderer/Shader.h"
#include "Renderer/RenderStats.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Core/Log.h"
#include "Core/Profiler.h"

#include <glad/glad.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

#ifndef __EMSCRIPTEN__
namespace Engine {

    namespace {
        // The six GL cube faces (+X -X +Y -Y +Z -Z) as cameras: the up vectors that make an ordinary render land the
        // right way round in a cube face (cubebake.vert's directions)
        const glm::vec3 kFaceDir[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
        const glm::vec3 kFaceUp[6] = { { 0, -1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, -1, 0 }, { 0, -1, 0 } };

        uint64_t HashFloats(uint64_t h, const float* f, size_t n) {
            for (size_t i = 0; i < n; i++) {
                uint32_t b;
                std::memcpy(&b, &f[i], 4);
                h = (h ^ b) * 1099511628211ull;
            }
            return h;
        }
    }

    ReflectionProbes::ReflectionProbes(const std::string& shaderDir) : m_ShaderDir(shaderDir) {
        m_Draws = std::make_unique<DrawList>();
    }

    ReflectionProbes::~ReflectionProbes() {
        if (m_Array) glDeleteTextures(1, &m_Array);
        if (m_Capture) glDeleteTextures(1, &m_Capture);
        if (m_Depth) glDeleteRenderbuffers(1, &m_Depth);
        if (m_FBO) glDeleteFramebuffers(1, &m_FBO);
        if (m_VAO) glDeleteVertexArrays(1, &m_VAO);
    }

    void ReflectionProbes::ReloadShaders() {
        if (m_Prefilter) m_Prefilter->Reload();
        if (m_Irradiance) m_Irradiance->Reload();
        m_BakeAll = true;                        // lit.frag may have changed too
    }

    void ReflectionProbes::Allocate() {
        if (m_Array) return;
        glCreateTextures(GL_TEXTURE_CUBE_MAP_ARRAY, 1, &m_Array);
        glTextureStorage3D(m_Array, (GLsizei)Levels, GL_RGBA16F, (GLsizei)Size, (GLsizei)Size, (GLsizei)(6 * Capacity));
        glTextureParameteri(m_Array, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTextureParameteri(m_Array, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(m_Array, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(m_Array, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTextureParameteri(m_Array, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        glTextureParameteri(m_Array, GL_TEXTURE_MAX_LEVEL, (GLint)Levels - 1);

        // The capture: one cube with every mip (the prefilter reads blurrier mips for rough levels), a depth buffer
        uint32_t mips = 1;
        while ((CaptureSize >> mips) > 0) mips++;
        glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, &m_Capture);
        glTextureStorage2D(m_Capture, (GLsizei)mips, GL_RGBA16F, (GLsizei)CaptureSize, (GLsizei)CaptureSize);
        glTextureParameteri(m_Capture, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTextureParameteri(m_Capture, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(m_Capture, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(m_Capture, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTextureParameteri(m_Capture, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        glCreateRenderbuffers(1, &m_Depth);
        glNamedRenderbufferStorage(m_Depth, GL_DEPTH_COMPONENT32F, (GLsizei)CaptureSize, (GLsizei)CaptureSize);
        glCreateFramebuffers(1, &m_FBO);
        glNamedFramebufferDrawBuffer(m_FBO, GL_COLOR_ATTACHMENT0);
        glCreateVertexArrays(1, &m_VAO);

        const std::string vs = m_ShaderDir + "cubebake.vert";
        m_Prefilter = std::make_unique<Shader>(vs, m_ShaderDir + "prefilter.frag");
        m_Irradiance = std::make_unique<Shader>(vs, m_ShaderDir + "irradiance.frag");

        // The captures' own shadows: a small atlas (made on first use) and sun map
        m_Atlas = std::make_unique<ShadowAtlas>(2048);
        m_Sun = std::make_unique<DirectionalShadowMap>(1024);
        m_Shadows.Atlas = m_Atlas.get();
        m_Shadows.Sun = m_Sun.get();
    }

    void ReflectionProbes::Update(Scene& scene, const Shaders& shaders, const Environment* env, const ShadowSettings& settings) {
        auto& reg = scene.Registry();
        auto view = reg.view<ReflectionProbeComponent>();
        if (view.begin() == view.end() && m_Slots.empty()) return;

        for (auto& [id, s] : m_Slots) s.Seen = false;
        // The sky's part of what a capture shows: a change re-bakes every probe (a new sky comes through RequestBakeAll).
        // The sun is left out on purpose: a script turning it every frame would re-bake every probe every frame
        {
            const float sky[3] = { env ? env->RotationDegrees : 0.0f, scene.AmbientIntensity, (env && env->Show) ? 1.0f : 0.0f };
            const uint64_t h = HashFloats(1469598103934665603ull, sky, 3);
            if (h != m_SkyHash) { m_SkyHash = h; m_BakeAll = true; }
        }
        struct Pending { glm::vec3 Pos; uint32_t Layer; Slot* S; uint64_t Hash; };
        std::vector<Pending> pending;
        for (auto e : view) {
            const auto* idc = reg.try_get<IDComponent>(e);
            if (!idc) continue;
            const auto& p = view.get<ReflectionProbeComponent>(e);
            const glm::vec3 pos = glm::vec3(scene.GetWorldMatrix(e)[3]);
            uint64_t h = 1469598103934665603ull;
            h = HashFloats(h, &pos.x, 3);
            h = (h ^ p.BakeRequest) * 1099511628211ull;
            auto it = m_Slots.find(idc->ID);
            if (it == m_Slots.end()) {
                // A free layer
                std::vector<bool> used(Capacity, false);
                for (auto& [id, s] : m_Slots) used[s.Layer] = true;
                uint32_t layer = Capacity;
                for (uint32_t i = 0; i < Capacity; i++) if (!used[i]) { layer = i; break; }
                if (layer == Capacity) {
                    if (!m_WarnedFull) ENGINE_WARN("More than {} reflection probes: the rest are not used", Capacity);
                    m_WarnedFull = true;
                    continue;
                }
                it = m_Slots.emplace(idc->ID, Slot{ layer, 0, false, false }).first;
            }
            Slot& s = it->second;
            s.Seen = true;
            if (!s.Baked || s.Hash != h || m_BakeAll) pending.push_back({ pos, s.Layer, &s, h });
        }
        for (auto it = m_Slots.begin(); it != m_Slots.end();) {
            if (!it->second.Seen) it = m_Slots.erase(it);
            else ++it;
        }
        m_BakeAll = false;
        if (pending.empty()) return;

        PROFILE_SCOPE("Reflection probe bakes");
        const auto bakeStart = std::chrono::steady_clock::now();
        Allocate();
        // Captures use a cheaper copy of the level's shadows (no caching across frames, no contact shadows)
        m_Shadows.Settings = settings;
        m_Shadows.Settings.AtlasSize = 2048;
        m_Shadows.Settings.AtlasLights = std::min(settings.AtlasLights, 8);
        m_Shadows.Settings.SunCacheFrom = 4;
        m_Shadows.Settings.CascadeCount = std::min(settings.CascadeCount, 2);   // a 90 degree view at 256 px: two are plenty
        m_Shadows.Settings.PointUpdateInterval = 1;
        m_Shadows.Settings.ContactLength = 0.0f;
        m_Shadows.Settings.CascadeDebug = false;
        m_Shadows.PointDepth = shaders.PointDepth;
        m_Shadows.SunDepth = shaders.SunDepth;
        for (const Pending& p : pending) {
            // Bounces: each pass is lit by the probes as the pass before left them (this one included), so light that
            // came in once (a closed room lit by the sky in the first pass) dies away towards what really bounces
            // around. A new probe gets 3 passes, a re-bake 2 (it starts from its old capture)
            const int passes = p.S->Baked ? 2 : 3;
            m_BakeCount++;
            RenderStats::ProbeBakes++;
            for (int i = 0; i < passes; i++) {
                Bake(scene, shaders, env, p.Pos, p.Layer);
                p.S->Hash = p.Hash;
                p.S->Baked = true;
            }
        }
        if (Profiler::Enabled()) {          // MDB_PROFILE=1: how long the captures took (glFinish: the GPU work counts too)
            glFinish();
            ENGINE_INFO("Reflection probes: {} captured in {:.1f} ms", pending.size(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bakeStart).count());
        }
    }

    void ReflectionProbes::Bake(Scene& scene, const Shaders& shaders, const Environment* env, const glm::vec3& pos, uint32_t layer) {
        const bool shadowsOn = m_Shadows.Settings.Enabled;
        for (Shader* s : { shaders.Lit, shaders.LitArea }) s->SetInt("u_ViewMode", 0);

        // 1) The scene into each face of the capture
        for (int face = 0; face < 6; face++) {
            Camera cam(90.0f, 1.0f, 0.05f, 300.0f);
            const glm::mat4 v = glm::lookAt(glm::vec3(0.0f), kFaceDir[face], kFaceUp[face]);
            cam.SetPose(pos, glm::quat_cast(glm::transpose(glm::mat3(v))));
            scene.BuildDrawList(*m_Draws, cam, shadowsOn ? &m_Shadows : nullptr);
            // Lit by the probes as they stand (this one's last pass too: the bounces). They are read from the array while
            // this capture is drawn into its own cube, so there is no feedback loop; the array is written afterwards
            const uint32_t inView = RenderStats::Probes;
            Fill(scene, cam, *m_Draws);
            RenderStats::Probes = inView;            // the stat is the main view's
            if (shadowsOn) scene.RenderShadows(m_Shadows, *m_Draws);

            glNamedFramebufferTextureLayer(m_FBO, GL_COLOR_ATTACHMENT0, m_Capture, 0, face);
            glNamedFramebufferRenderbuffer(m_FBO, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_Depth);
            glBindFramebuffer(GL_FRAMEBUFFER, m_FBO);
            glViewport(0, 0, (GLsizei)CaptureSize, (GLsizei)CaptureSize);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
            glEnable(GL_DEPTH_TEST);
            glEnable(GL_CULL_FACE);
            glDepthFunc(GL_LESS);
            glDepthMask(GL_TRUE);
            glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            const float clear[4] = { 0.005f, 0.005f, 0.01f, 1.0f };
            glClearNamedFramebufferfv(m_FBO, GL_COLOR, 0, clear);
            const float one = 1.0f;
            glClearNamedFramebufferfv(m_FBO, GL_DEPTH, 0, &one);
            Shader& lit = m_Draws->AreaLights ? *shaders.LitArea : *shaders.Lit;
            const ShadowContext* ctx = shadowsOn ? &m_Shadows : nullptr;
            scene.Render(cam, lit, *m_Draws, ctx, env, Scene::RenderPass::Opaque);
            if (env) env->DrawSkybox(cam, scene.AmbientIntensity);
            glBindFramebuffer(GL_FRAMEBUFFER, m_FBO);
            scene.Render(cam, lit, *m_Draws, ctx, env, Scene::RenderPass::Transparent);
        }
        glGenerateTextureMipmap(m_Capture);

        // 2) Prefiltered reflections (mips 0..4) and the diffuse irradiance (mip 5) into the probe's layer
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glNamedFramebufferRenderbuffer(m_FBO, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, m_FBO);
        glBindVertexArray(m_VAO);
        glBindTextureUnit(0, m_Capture);
        auto pass = [&](Shader& sh, uint32_t level) {
            const uint32_t size = std::max(Size >> level, 1u);
            glViewport(0, 0, (GLsizei)size, (GLsizei)size);
            for (int face = 0; face < 6; face++) {
                glNamedFramebufferTextureLayer(m_FBO, GL_COLOR_ATTACHMENT0, m_Array, (GLint)level, (GLint)(layer * 6 + face));
                sh.SetInt("u_Face", face);
                glDrawArrays(GL_TRIANGLES, 0, 3);
            }
        };
        m_Prefilter->Bind();
        m_Prefilter->SetInt("u_Env", 0);
        m_Prefilter->SetFloat("u_Resolution", (float)CaptureSize);
        m_Prefilter->SetFloat("u_SourceLod", std::log2((float)CaptureSize / (float)Size));   // mirror level: the 2 x 2 average
        m_Prefilter->SetInt("u_Samples", 256);    // small maps: fewer samples do (each reads a blurrier mip); 1024 took 25 ms
        for (uint32_t mip = 0; mip + 1 < Levels; mip++) {
            m_Prefilter->SetFloat("u_Roughness", (float)mip / (float)(Levels - 2));
            pass(*m_Prefilter, mip);
        }
        m_Irradiance->Bind();
        m_Irradiance->SetInt("u_Env", 0);
        m_Irradiance->SetFloat("u_Step", 0.1f);           // about 1000 samples (the 0.04 of the environment: 6000 on only 96 texels, ~10 ms)
        m_Irradiance->SetFloat("u_SourceLod", 4.0f);      // 16 x 16 faces
        pass(*m_Irradiance, Levels - 1);

        glBindTextureUnit(0, 0);
        glBindVertexArray(0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);
    }

    void ReflectionProbes::Fill(Scene& scene, const Camera& camera, DrawList& list) {
        list.Probes.clear();
        list.ProbeTexture = 0;
        if (!m_Array || m_Slots.empty()) return;
        auto& reg = scene.Registry();
        struct Cand { float Dist, Volume; DrawList::Probe P; };
        std::vector<Cand> cands;
        for (auto [e, p] : reg.view<ReflectionProbeComponent>().each()) {
            const auto* idc = reg.try_get<IDComponent>(e);
            if (!idc) continue;
            auto it = m_Slots.find(idc->ID);
            if (it == m_Slots.end() || !it->second.Baked) continue;
            glm::vec3 t, s; glm::quat r;
            Scene::Decompose(scene.GetWorldMatrix(e), t, r, s);
            const glm::vec3 half = glm::max(glm::abs(p.Size * s) * 0.5f, glm::vec3(0.005f));
            const glm::mat4 inv = glm::inverse(glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r));
            // The camera's distance to the box (0 inside)
            const glm::vec3 lc = glm::vec3(inv * glm::vec4(camera.Position, 1.0f));
            const float dist = glm::length(glm::max(glm::abs(lc) - half, glm::vec3(0.0f)));
            Cand c;
            c.Dist = dist;
            c.Volume = half.x * half.y * half.z;
            c.P.Inv = inv;
            c.P.Center = glm::vec4(t, (float)it->second.Layer);
            c.P.Half = glm::vec4(half, std::max(p.BlendDistance, 0.0f));
            c.P.Params = glm::vec4(std::max(p.Intensity, 0.0f), p.BoxProjection ? 1.0f : 0.0f, p.Diffuse ? 1.0f : 0.0f, 0.0f);
            cands.push_back(c);
        }
        if (cands.empty()) return;
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.Dist < b.Dist; });
        if (cands.size() > (size_t)DrawList::MaxProbes) cands.resize(DrawList::MaxProbes);
        std::stable_sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.Volume < b.Volume; });
        for (const Cand& c : cands) list.Probes.push_back(c.P);
        list.ProbeTexture = m_Array;
        RenderStats::Probes = (uint32_t)list.Probes.size();
    }

} // namespace Engine
#else
// The web build (WebGL2) has no cubemap arrays: no probes, the sky lights everything
namespace Engine {
    ReflectionProbes::ReflectionProbes(const std::string& shaderDir) : m_ShaderDir(shaderDir) {}
    ReflectionProbes::~ReflectionProbes() = default;
    void ReflectionProbes::ReloadShaders() {}
    void ReflectionProbes::Update(Scene&, const Shaders&, const Environment*, const ShadowSettings&) {}
    void ReflectionProbes::Fill(Scene&, const Camera&, DrawList& list) { list.Probes.clear(); list.ProbeTexture = 0; }
}
#endif
