#include "Renderer/ReflectionProbes.h"
#include "Renderer/Camera.h"
#include "Renderer/DrawList.h"
#include "Renderer/Environment.h"
#include "Renderer/Shader.h"
#include "Renderer/RenderStats.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scene/Terrain.h"
#include "Renderer/Renderable.h"
#include "Core/Log.h"
#include "Core/Profiler.h"

#include <glad/glad.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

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

    // ---- saved captures
    namespace {
        constexpr char kProbeMagic[8] = { 'M', 'D', 'B', 'P', 'R', 'B', '0', '1' };
        constexpr uint64_t kProbeVersion = 1;    // bump when captures change (shaders, sizes, passes)
        uint64_t HashBytes(uint64_t h, const void* p, size_t n) {
            const unsigned char* b = (const unsigned char*)p;
            for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
            return h;
        }
        uint64_t HashString(uint64_t h, const std::string& s) { return HashBytes(h, s.data(), s.size() + 1); }
        size_t LevelBytes(uint32_t level) {
            const size_t s = std::max(ReflectionProbes::Size >> level, 1u);
            return s * s * 6 * 8;                 // RGBA16F, six faces
        }
        std::string IdName(uint64_t id) {
            char buf[17];
            std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)id);
            return buf;
        }
    }

    uint64_t ReflectionProbes::WorldHash(Scene& scene, const Environment* env) {
        auto& reg = scene.Registry();
        uint64_t h = HashBytes(1469598103934665603ull, &kProbeVersion, sizeof(kProbeVersion));
        // Meshes that hold still (Static), in entity order is not stable across loads: hash each, then combine
        // order-free (sum of per-entity hashes)
        uint64_t sum = 0;
        for (auto [e, mr] : reg.view<MeshRendererComponent>().each()) {
            if (!mr.Static || !mr.Geometry) continue;
            uint64_t eh = 1469598103934665603ull;
            const glm::mat4 w = scene.GetWorldMatrix(e) * mr.LocalOffset;
            eh = HashFloats(eh, &w[0][0], 16);
            glm::vec3 mn, mx;
            mr.Geometry->GetLocalBounds(mn, mx);
            eh = HashFloats(eh, &mn.x, 3);
            eh = HashFloats(eh, &mx.x, 3);
            for (const MaterialSlot& s : mr.Materials) eh = HashString(eh, s.Path);
            const float look[4] = { mr.Opacity, mr.UseModelMaterials ? 1.0f : 0.0f, mr.Hidden ? 1.0f : 0.0f, (float)mr.Alpha };
            eh = HashFloats(eh, look, 4);
            if (mr.Overrides.Color) eh = HashFloats(eh, &mr.Overrides.Color->x, 3);
            if (mr.Overrides.Emissive) eh = HashFloats(eh, &mr.Overrides.Emissive->x, 3);
            sum += eh;
        }
        for (auto [e, l] : reg.view<PointLightComponent>().each()) {
            uint64_t eh = 7;
            const glm::mat4 w = scene.GetWorldMatrix(e);
            eh = HashFloats(eh, &w[0][0], 16);
            const float v[10] = { l.Color.r, l.Color.g, l.Color.b, l.Intensity, l.Range, l.SpotAngle, l.SpotBlend,
                                  (float)l.Shape, l.CastShadows ? 1.0f : 0.0f, l.Radius };
            eh = HashFloats(eh, v, 10);
            sum += eh;
        }
        for (auto [e, l] : reg.view<DirectionalLightComponent>().each()) {
            uint64_t eh = 11;
            const glm::mat4 w = scene.GetWorldMatrix(e);
            eh = HashFloats(eh, &w[0][0], 16);
            const float v[5] = { l.Color.r, l.Color.g, l.Color.b, l.Intensity, l.CastShadows ? 1.0f : 0.0f };
            eh = HashFloats(eh, v, 5);
            sum += eh;
        }
        for (auto [e, t] : reg.view<TerrainComponent>().each()) {
            uint64_t eh = 13;
            const glm::mat4 w = scene.GetWorldMatrix(e);
            eh = HashFloats(eh, &w[0][0], 16);
            eh = HashFloats(eh, &t.Size.x, 2);
            if (t.Data) { const uint64_t d = t.Data->Hash(); eh = HashBytes(eh, &d, sizeof(d)); }
            sum += eh;
        }
        h = HashBytes(h, &sum, sizeof(sum));
        const float sky[3] = { env ? env->RotationDegrees : 0.0f, scene.AmbientIntensity, (env && env->Show) ? 1.0f : 0.0f };
        h = HashFloats(h, sky, 3);
        h = HashString(h, env ? env->Name : std::string());
        return h;
    }

    bool ReflectionProbes::LoadCached(uint64_t id, uint64_t key, uint32_t layer) {
        if (m_CacheDir.empty()) return false;
        std::ifstream f(m_CacheDir + IdName(id) + ".mdbprobe", std::ios::binary);
        if (!f) return false;
        char magic[8];
        uint64_t k = 0;
        uint32_t size = 0, levels = 0;
        f.read(magic, 8);
        f.read((char*)&k, 8);
        f.read((char*)&size, 4);
        f.read((char*)&levels, 4);
        if (!f || std::memcmp(magic, kProbeMagic, 8) != 0 || k != key || size != Size || levels != Levels) return false;
        std::vector<std::vector<char>> all(Levels);
        for (uint32_t l = 0; l < Levels; l++) {
            all[l].resize(LevelBytes(l));
            f.read(all[l].data(), (std::streamsize)all[l].size());
            if (!f) return false;
        }
        for (uint32_t l = 0; l < Levels; l++) {
            const GLsizei s = (GLsizei)std::max(Size >> l, 1u);
            glTextureSubImage3D(m_Array, (GLint)l, 0, 0, (GLint)(layer * 6), s, s, 6, GL_RGBA, GL_HALF_FLOAT, all[l].data());
        }
        return true;
    }

    void ReflectionProbes::SaveCached(uint64_t id, uint64_t key, uint32_t layer) {
#ifndef __EMSCRIPTEN__
        if (m_CacheDir.empty()) return;
        std::error_code ec;
        std::filesystem::create_directories(m_CacheDir, ec);
        const std::string path = m_CacheDir + IdName(id) + ".mdbprobe", tmp = path + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return;
            const uint32_t size = Size, levels = Levels;
            f.write(kProbeMagic, 8);
            f.write((const char*)&key, 8);
            f.write((const char*)&size, 4);
            f.write((const char*)&levels, 4);
            std::vector<char> buf;
            for (uint32_t l = 0; l < Levels; l++) {
                const GLsizei s = (GLsizei)std::max(Size >> l, 1u);
                buf.resize(LevelBytes(l));
                glGetTextureSubImage(m_Array, (GLint)l, 0, 0, (GLint)(layer * 6), s, s, 6, GL_RGBA, GL_HALF_FLOAT, (GLsizei)buf.size(), buf.data());
                f.write(buf.data(), (std::streamsize)buf.size());
            }
            if (!f) { f.close(); std::filesystem::remove(tmp, ec); return; }
        }
        std::filesystem::rename(tmp, path, ec);
        if (ec) std::filesystem::remove(tmp, ec);
        // At most kMaxSaved files (probes spawned by scripts get new ids every run): the oldest go
        std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
        for (const auto& f : std::filesystem::directory_iterator(m_CacheDir, ec))
            if (f.path().extension() == ".mdbprobe") files.push_back({ f.last_write_time(ec), f.path() });
        constexpr size_t kMaxSaved = 64;
        if (files.size() > kMaxSaved) {
            std::sort(files.begin(), files.end());
            for (size_t i = 0; i + kMaxSaved < files.size(); i++) std::filesystem::remove(files[i].second, ec);
        }
#else
        (void)id; (void)key; (void)layer;
#endif
    }

    ReflectionProbes::ReflectionProbes(const std::string& shaderDir) : m_ShaderDir(shaderDir) {
        m_Draws = std::make_unique<DrawList>();
    }

    ReflectionProbes::~ReflectionProbes() {
        if (m_Array) glDeleteTextures(1, &m_Array);
        if (m_Capture) glDeleteTextures(1, &m_Capture);
        if (m_Depth) glDeleteTextures(1, &m_Depth);
        if (m_FBO) glDeleteFramebuffers(1, &m_FBO);
        if (m_VAO) glDeleteVertexArrays(1, &m_VAO);
    }

    void ReflectionProbes::ReloadShaders() {
        if (m_Prefilter) m_Prefilter->Reload();
        if (m_Irradiance) m_Irradiance->Reload();
        m_BakeAll = true;                        // lit.frag may have changed too
    }

    void ReflectionProbes::AllocateCapture() {
        if (m_FBO) return;
        glCreateFramebuffers(1, &m_FBO);
        glNamedFramebufferDrawBuffer(m_FBO, GL_COLOR_ATTACHMENT0);
        glCreateVertexArrays(1, &m_VAO);
        // The captures' own shadows: a small atlas (made on first use) and sun map
        m_Atlas = std::make_unique<ShadowAtlas>(2048);
        m_Sun = std::make_unique<DirectionalShadowMap>(1024);
        m_Shadows.Atlas = m_Atlas.get();
        m_Shadows.Sun = m_Sun.get();
    }

    void ReflectionProbes::PrepareCapture(const Shaders& shaders, const ShadowSettings& settings) {
        AllocateCapture();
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
    }

    void ReflectionProbes::Allocate() {
        AllocateCapture();
        if (m_Array) return;
#ifdef __EMSCRIPTEN__
        glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &m_Array);      // no cube arrays in WebGL2: six layers per probe
#else
        glCreateTextures(GL_TEXTURE_CUBE_MAP_ARRAY, 1, &m_Array);
#endif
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
        glCreateTextures(GL_TEXTURE_2D, 1, &m_Depth);       // (a texture: the web build has no renderbuffers)
        glTextureStorage2D(m_Depth, 1, GL_DEPTH_COMPONENT32F, (GLsizei)CaptureSize, (GLsizei)CaptureSize);

        const std::string vs = m_ShaderDir + "cubebake.vert";
        m_Prefilter = std::make_unique<Shader>(vs, m_ShaderDir + "prefilter.frag");
        m_Irradiance = std::make_unique<Shader>(vs, m_ShaderDir + "irradiance.frag");
    }

    void ReflectionProbes::Update(Scene& scene, const Shaders& shaders, const Environment* env, const ShadowSettings& settings) {
        auto& reg = scene.Registry();
        auto view = reg.view<ReflectionProbeComponent>();
        if (view.begin() == view.end() && m_Slots.empty()) { m_RtId = 0; return; }

        for (auto& [id, s] : m_Slots) s.Seen = false;
        // The sky's part of what a capture shows: a change re-bakes every probe (a new sky comes through RequestBakeAll).
        // The sun is left out on purpose: a script turning it every frame would re-bake every probe every frame
        {
            const float sky[3] = { env ? env->RotationDegrees : 0.0f, scene.AmbientIntensity, (env && env->Show) ? 1.0f : 0.0f };
            const uint64_t h = HashFloats(1469598103934665603ull, sky, 3);
            if (h != m_SkyHash) { m_SkyHash = h; m_BakeAll = true; }
        }
        struct Pending { glm::vec3 Pos; uint32_t Layer; Slot* S; uint64_t Hash; uint64_t Id; bool Asked; };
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
            // Bake asked for (BakeRequest changed on a captured probe): always a new capture, never the saved one
            const bool asked = s.Baked && s.Request != p.BakeRequest;
            s.Request = p.BakeRequest;
            s.Realtime = p.Realtime;
            s.Faces = std::clamp(p.FacesPerFrame, 1, 6);
            s.Interval = std::max(p.Interval, 0.0f);
            s.Pos = pos;
            s.Entity = (uint32_t)entt::to_integral(e);
            // realtime: a full bake only the first time or when asked (moves and the sky are caught by the next cycle)
            const bool due = p.Realtime ? (!s.Baked || asked) : (!s.Baked || s.Hash != h || m_BakeAll || asked);
            if (due) pending.push_back({ pos, s.Layer, &s, h, idc->ID, asked });
        }
        for (auto it = m_Slots.begin(); it != m_Slots.end();) {
            if (!it->second.Seen) it = m_Slots.erase(it);
            else ++it;
        }
        m_BakeAll = false;
        if (!pending.empty()) m_RtFace = 0;    // the capture cube is used by the bakes: a realtime cycle starts over
        auto bakePending = [&]() {
        if (pending.empty()) return;

        PROFILE_SCOPE("Reflection probe bakes");
        const auto bakeStart = std::chrono::steady_clock::now();
        Allocate();
        // Saved captures first: a probe whose key (position + the still world) matches its file needs no capture
        uint64_t world = 0;
        bool worldDone = false;
        auto keyOf = [&](const Pending& p) {
            if (!worldDone) { world = WorldHash(scene, env); worldDone = true; }
            return HashFloats(world, &p.Pos.x, 3);
        };
        size_t loaded = 0;
        for (auto it = pending.begin(); it != pending.end();) {
            if (!it->Asked && LoadCached(it->Id, keyOf(*it), it->Layer)) {
                it->S->Hash = it->Hash;
                it->S->Baked = true;
                loaded++;
                m_CacheLoads++;
                RenderStats::ProbeCacheLoads++;
                it = pending.erase(it);
            }
            else ++it;
        }
        if (loaded) ENGINE_INFO("Reflection probes: {} from saved captures", loaded);
        if (pending.empty()) return;
        PrepareCapture(shaders, settings);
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
        for (const Pending& p : pending) SaveCached(p.Id, keyOf(p), p.Layer);
        if (Profiler::Enabled()) {          // MDB_PROFILE=1: how long the captures took (glFinish: the GPU work counts too)
            glFinish();
            ENGINE_INFO("Reflection probes: {} captured in {:.1f} ms", pending.size(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bakeStart).count());
        }
        };
        bakePending();
        UpdateRealtime(scene, shaders, env, settings);
    }

    void ReflectionProbes::UpdateRealtime(Scene& scene, const Shaders& shaders, const Environment* env, const ShadowSettings& settings) {
        // the probe being captured, else the realtime probe that has waited longest past its interval
        const double now = scene.WindTime;
        Slot* cur = nullptr;
        auto it = m_RtId ? m_Slots.find(m_RtId) : m_Slots.end();
        if (it != m_Slots.end() && it->second.Realtime && it->second.Baked) cur = &it->second;
        else {
            m_RtId = 0; m_RtFace = 0;
            for (auto& [id, s] : m_Slots) {
                if (!s.Realtime || !s.Baked || now - s.LastDone < s.Interval) continue;
                if (!cur || s.LastDone < cur->LastDone) { cur = &s; m_RtId = id; }
            }
        }
        if (!cur) return;
        PROFILE_SCOPE("Realtime reflection probe");
        Allocate();
        PrepareCapture(shaders, settings);
        const int count = std::min(cur->Faces, 6 - m_RtFace);
        DrawCube(scene, shaders, env, cur->Pos, m_Capture, m_Depth, CaptureSize, 0, nullptr, m_RtFace, count);
        RenderStats::ProbeFaces += (uint32_t)count;
        m_RtFace += count;
        if (m_RtFace < 6) return;
        glGenerateTextureMipmap(m_Capture);
        Filter(cur->Layer);
        cur->LastDone = now;
        m_RealtimeUpdates++;
        const entt::entity e = (entt::entity)cur->Entity;
        if (scene.Registry().valid(e))
            if (auto* pc = scene.Registry().try_get<ReflectionProbeComponent>(e)) pc->Updates++;
        m_RtId = 0; m_RtFace = 0;                 // the next one (or this one again) next frame
    }

    void ReflectionProbes::DrawCube(Scene& scene, const Shaders& shaders, const Environment* env, const glm::vec3& pos,
                                    uint32_t cube, uint32_t depth, uint32_t size, uint32_t backCube, Shader* backShader,
                                    int firstFace, int faceCount) {
        const bool shadowsOn = m_Shadows.Settings.Enabled;
        for (Shader* s : { shaders.Lit, shaders.LitArea }) s->SetInt("u_ViewMode", 0);
        for (int face = std::max(firstFace, 0); face < std::min(firstFace + faceCount, 6); face++) {
            Camera cam(90.0f, 1.0f, 0.05f, 300.0f);
            const glm::mat4 v = glm::lookAt(glm::vec3(0.0f), kFaceDir[face], kFaceUp[face]);
            cam.SetPose(pos, glm::quat_cast(glm::transpose(glm::mat3(v))));
            scene.BuildDrawList(*m_Draws, cam, shadowsOn ? &m_Shadows : nullptr);
            // Lit by the probes as they stand (this one's last pass too: the bounces). They are read from the array while
            // this capture is drawn into its own cube, so there is no feedback loop; the array is written afterwards
            const uint32_t inView = RenderStats::Probes;
            Fill(scene, cam, *m_Draws);
            if (FillExtra) FillExtra(scene, cam, *m_Draws);
            RenderStats::Probes = inView;            // the stat is the main view's
            if (shadowsOn) scene.RenderShadows(m_Shadows, *m_Draws);

            glNamedFramebufferTextureLayer(m_FBO, GL_COLOR_ATTACHMENT0, cube, 0, face);
            glNamedFramebufferTexture(m_FBO, GL_DEPTH_ATTACHMENT, depth, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, m_FBO);
            glViewport(0, 0, (GLsizei)size, (GLsizei)size);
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
            if (backCube && backShader) {            // what is seen from here, front or back faces (inside geometry?)
                glNamedFramebufferTextureLayer(m_FBO, GL_COLOR_ATTACHMENT0, backCube, 0, face);
                glBindFramebuffer(GL_FRAMEBUFFER, m_FBO);
                const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                glClearNamedFramebufferfv(m_FBO, GL_COLOR, 0, none);
                glClearNamedFramebufferfv(m_FBO, GL_DEPTH, 0, &one);
                glEnable(GL_DEPTH_TEST);
                glDepthMask(GL_TRUE);
                glDisable(GL_BLEND);
                glDisable(GL_CULL_FACE);
                scene.Render(cam, *backShader, *m_Draws, nullptr, nullptr, Scene::RenderPass::Opaque);
                glEnable(GL_CULL_FACE);
            }
        }
        glNamedFramebufferTexture(m_FBO, GL_DEPTH_ATTACHMENT, 0, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void ReflectionProbes::Bake(Scene& scene, const Shaders& shaders, const Environment* env, const glm::vec3& pos, uint32_t layer) {
        // 1) The scene into each face of the capture
        DrawCube(scene, shaders, env, pos, m_Capture, m_Depth, CaptureSize);
        glGenerateTextureMipmap(m_Capture);
        Filter(layer);
    }

    void ReflectionProbes::Filter(uint32_t layer) {
        // 2) Prefiltered reflections (mips 0..4) and the diffuse irradiance (mip 5) into the probe's layer
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glNamedFramebufferTexture(m_FBO, GL_DEPTH_ATTACHMENT, 0, 0);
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
