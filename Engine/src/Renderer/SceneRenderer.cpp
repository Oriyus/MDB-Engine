#include "Renderer/SceneRenderer.h"
#include "RHI/Gfx.h"
#include "Core/Mounts.h"
#include "Core/SplashScreen.h"
#include "Renderer/Shader.h"
#include "Renderer/DrawList.h"
#include "Renderer/OcclusionCulling.h"
#include "Renderer/GpuScene.h"
#include "Renderer/RenderStats.h"
#include "Renderer/Renderable.h"
#include "Renderer/ShaderGraph.h"
#include "Renderer/Impostor.h"
#include "Renderer/ParticleRenderer.h"
#include "Renderer/GpuParticles.h"
#include "Renderer/DecalRenderer.h"
#include "Renderer/FoliageRenderer.h"
#include "Renderer/VolumetricFog.h"
#include "Renderer/VolumetricClouds.h"
#include "Renderer/CameraEffects.h"
#include "Renderer/PostShaders.h"
#include "Renderer/GpuTimer.h"
#include "Renderer/Camera.h"
#include "Renderer/Framebuffer.h"
#include "Renderer/Environment.h"
#include "Renderer/SSAO.h"
#include "Renderer/Bloom.h"
#include "Renderer/ReflectionProbes.h"
#include "Renderer/LightProbeVolumes.h"
#include "Scene/Sky.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scene/SceneSerializer.h"
#include "Core/Log.h"
#include "Core/Profiler.h"

#include <glad/glad.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include "Renderer/LightmapBake.h"
#include <cstdlib>
#include <string>

namespace Engine {

    namespace {
        // Measurement only (MDB_OCCLUSION_ORACLE=1): perfect occlusion culling of the lit opaque pass, to see what a real
        // one could save. After the depth pre-pass, the depth is read back (a stall), a max-depth pyramid built on the
        // CPU, and every opaque part whose world box lies wholly behind it is left out of the Opaque batches (compacted
        // in place, indices uploaded again). Logs every 120 frames how many parts and triangles were hidden.
        struct OcclusionOracle {
            std::vector<std::vector<float>> Pyramid;
            std::vector<glm::ivec2> Sizes;
            uint64_t Frames = 0, Parts = 0, Hidden = 0, Tris = 0, HiddenTris = 0;

            void Run(DrawList& list, const Camera& view, uint32_t depthTex, uint32_t w, uint32_t h) {
                if (list.Opaque.empty() || w == 0 || h == 0) return;
                Pyramid.resize(1);
                Sizes.assign(1, glm::ivec2((int)w, (int)h));
                Pyramid[0].resize(size_t(w) * h);
                glGetTextureImage(depthTex, 0, GL_DEPTH_COMPONENT, GL_FLOAT, (GLsizei)(Pyramid[0].size() * 4), Pyramid[0].data());
                while (Sizes.back().x > 1 || Sizes.back().y > 1) {             // max of each 2 x 2 (odd edges: the rest)
                    const glm::ivec2 s = Sizes.back(), n((s.x + 1) / 2, (s.y + 1) / 2);
                    const std::vector<float>& src = Pyramid.back();
                    std::vector<float> dst(size_t(n.x) * n.y);
                    for (int y = 0; y < n.y; y++)
                        for (int x = 0; x < n.x; x++) {
                            float m = 0.0f;
                            for (int k = 0; k < 4; k++) {
                                const int sx = std::min(x * 2 + (k & 1), s.x - 1), sy = std::min(y * 2 + (k >> 1), s.y - 1);
                                m = std::max(m, src[size_t(sy) * s.x + sx]);
                            }
                            dst[size_t(y) * n.x + x] = m;
                        }
                    Pyramid.push_back(std::move(dst));
                    Sizes.push_back(n);
                }
                const glm::mat4 vp = view.GetViewProjection();       // the jittered camera the depth was drawn with
                auto hidden = [&](const glm::vec4& c, const glm::vec4& e) {
                    if (e.x < 0.0f) return false;
                    glm::vec2 mn(1e30f), mx(-1e30f);
                    float zNear = 1.0f;
                    for (int k = 0; k < 8; k++) {
                        const glm::vec3 p = glm::vec3(c) + glm::vec3(k & 1 ? e.x : -e.x, k & 2 ? e.y : -e.y, k & 4 ? e.z : -e.z);
                        const glm::vec4 q = vp * glm::vec4(p, 1.0f);
                        if (q.w <= 1e-4f) return false;                    // reaches behind the camera
                        const glm::vec3 ndc = glm::vec3(q) / q.w;
                        mn = glm::min(mn, glm::vec2(ndc)); mx = glm::max(mx, glm::vec2(ndc));
                        zNear = std::min(zNear, ndc.z * 0.5f + 0.5f);
                    }
                    const glm::vec2 a = glm::clamp((mn * 0.5f + 0.5f) * glm::vec2(w, h), glm::vec2(0.0f), glm::vec2(w - 1, h - 1));
                    const glm::vec2 b = glm::clamp((mx * 0.5f + 0.5f) * glm::vec2(w, h), glm::vec2(0.0f), glm::vec2(w - 1, h - 1));
                    const float span = std::max(b.x - a.x, b.y - a.y);
                    int level = span <= 1.0f ? 0 : (int)std::ceil(std::log2(span));   // the rect covers at most 2 x 2 texels there
                    level = std::clamp(level, 0, (int)Sizes.size() - 1);
                    const glm::ivec2 s = Sizes[(size_t)level];
                    const int x0 = (int)a.x >> level, x1 = std::min((int)b.x >> level, s.x - 1);
                    const int y0 = (int)a.y >> level, y1 = std::min((int)b.y >> level, s.y - 1);
                    float far = 0.0f;
                    for (int y = y0; y <= y1; y++)
                        for (int x = x0; x <= x1; x++) far = std::max(far, Pyramid[(size_t)level][size_t(y) * s.x + x]);
                    return zNear > far + 1e-6f;                          // in front of nothing it covers: hidden
                };
                uint32_t lo = UINT32_MAX, hi = 0;
                for (DrawBatch& bt : list.Opaque) {
                    const uint32_t tris = bt.Geometry ? bt.Geometry->TriangleCount() / std::max(1u, bt.Part >= 0 ? bt.Geometry->SubmeshCount() : 1u) : 0;
                    uint32_t keep = 0;
                    for (uint32_t i = 0; i < bt.Count; i++) {
                        const uint32_t at = bt.First + i, local = at - list.OpaqueFirst;
                        const bool h = (size_t(local) * 2 + 1 < list.OpaqueBoxes.size()) &&
                            hidden(list.OpaqueBoxes[size_t(local) * 2], list.OpaqueBoxes[size_t(local) * 2 + 1]);
                        Parts++; Tris += tris;
                        if (h) { Hidden++; HiddenTris += tris; list.OcclusionCulled++; continue; }
                        list.Indices[bt.First + keep++] = list.Indices[at];
                    }
                    if (keep != bt.Count) { lo = std::min(lo, bt.First); hi = std::max(hi, bt.First + bt.Count); }
                    bt.Count = keep;
                }
                if (lo < hi) list.UploadIndices(lo, hi - lo);
                if (++Frames % 120 == 0) {
                    ENGINE_INFO("Occlusion oracle ({} frames): {:.1f}% of opaque parts hidden ({:.0f} of {:.0f} a frame), {:.1f}% of their triangles ({:.0f}k of {:.0f}k)",
                        Frames, 100.0 * Hidden / std::max<uint64_t>(Parts, 1), double(Hidden) / Frames, double(Parts) / Frames,
                        100.0 * HiddenTris / std::max<uint64_t>(Tris, 1), HiddenTris / 1000.0 / Frames, Tris / 1000.0 / Frames);
                }
            }
        };
    }

    struct SceneRenderer::Impl {
        std::unique_ptr<OcclusionOracle> Oracle = [] {
            const char* e = std::getenv("MDB_OCCLUSION_ORACLE");
            return e && std::string(e) == "1" ? std::make_unique<OcclusionOracle>() : nullptr;
        }();
        std::unique_ptr<OcclusionCulling> Occlusion;   // GPU occlusion culling of the opaque passes (made on first use)
        std::unique_ptr<GpuScene> Still;               // the GPU scene: still parts drawn from the GPU (made on first use)
        uint32_t ShadowCullLog = 0;
        uint64_t OcclusionLog = 0;
        std::string AssetDir;                    // the project's Assets (Environments)
        std::string EngineDir;                   // the engine's files (Shaders)
        std::unique_ptr<Shader> Lit, LitArea, PointDepth, SunDepth, Post, SSAOShader, SSAOBlur, BloomDown, BloomUp, FXAA, ParticleShader, DecalShader;
        std::unique_ptr<Shader> AOApply;                  // ao_apply.frag: AO multiplied into the opaque scene
        std::unique_ptr<DecalRenderer> Decals;
        std::vector<Decal> DecalList;                      // reused each frame (Scene::GatherDecals)
        uint32_t SceneColor = 0;                           // the Scene Color node's copy of the picture (RGBA16F, mips)
        std::vector<glm::vec4> LightSpheres;               // OcclusionCulling::TestLights' input (reused)
        std::vector<uint32_t> LightKeys;
        uint64_t FrameNumber = 0;
        int SceneColorW = 0, SceneColorH = 0;
        std::unique_ptr<Shader> FoliageShader, FoliageArea;   // foliage.vert + lit.frag: grass lit like everything else (and with area lights)
        std::unique_ptr<FoliageRenderer> Foliage;
        std::unique_ptr<Shader> VolFogMarch, VolFogComposite;   // volfog.frag (half resolution), volfog_composite.frag
        std::unique_ptr<VolumetricFog> FogPass;
        std::unique_ptr<VolumetricClouds> Clouds;            // volumetric clouds and their shadow map (Scene::Sky)
        std::unique_ptr<CameraEffects> CamFx;                // depth of field and motion blur (Scene::CameraFx)
        std::unique_ptr<Shader> Sharpen;                     // contrast-adaptive sharpening after the tone map
        std::unique_ptr<PostShaders> UserPost;               // the project's post shaders and the captured frame (Scene::PostShaders)
        Environment::PhysicalSky CloudSky;                   // this frame's physical sky (the clouds' light)
        VolumetricClouds::Frame CloudFrame;
        std::chrono::steady_clock::time_point WindClock = std::chrono::steady_clock::now();   // advances Scene::WindTime
        uint32_t DepthCopy = 0, DepthCopyW = 0, DepthCopyH = 0;   // the scene depth, for decals to sample
        // Order-independent transparency (PostSettings::OIT): weighted sums (RGBA32F), what shows through (R16F), their
        // framebuffer (+ the HDR's entity IDs and depth), the composite (oit_composite.frag)
        uint32_t OitAccum = 0, OitReveal = 0, OitFB = 0, OitW = 0, OitH = 0;
        uint32_t OitIDs = 0, OitDepth = 0;                // the HDR target's attachments last attached to OitFB
        std::unique_ptr<Shader> OitComposite;
        uint32_t GlassDepth = 0, GlassDepthW = 0, GlassDepthH = 0, GlassFB = 0, GlassFBTex = 0;   // decals on glass: the see-through surfaces' depth
        std::vector<Decal> GlassDecals;
        uint32_t SelDepth = 0, SelDepthW = 0, SelDepthH = 0;      // the depth of the solid scene, for the selection outline
        uint32_t ContactDepth = 0, ContactDepthW = 0, ContactDepthH = 0;   // the pre-pass depth, for contact shadows

        // Fog of war: the map as an RG8 texture (re-uploaded when its revision changes) and a fullscreen pass
        std::unique_ptr<Shader> FogShader;
        uint32_t FogTex = 0, FogVAO = 0, FogRevision = 0;
        int FogW = 0, FogD = 0;

        // Editor views: wireframe (lit.vert + wire.frag), the selection mask (lit.vert + select_mask.frag, an RG8
        // target) and its outline (a fullscreen pass over the final image)
        std::unique_ptr<Shader> Wire, SelectMask, Outline, Grid;
        uint32_t MaskTex = 0, MaskFBO = 0, MaskW = 0, MaskH = 0;
        std::vector<uint32_t> HighlightSorted;

        // Temporal anti-aliasing: two RGBA16F history targets used in turn (read last frame's, write this frame's)
        GpuTimer Gpu;                            // MDB_PROFILE=1: GPU time per stage
        std::unique_ptr<Shader> TAAResolve;
        std::unique_ptr<Shader> Prepass, FoliagePrepass;   // depth pre-pass: lit.vert / foliage.vert + depth_prepass.frag
        uint32_t HistoryTex[2] = { 0, 0 }, HistoryFBO[2] = { 0, 0 }, HistoryW = 0, HistoryH = 0;
        int HistoryIndex = 0;                    // the one written last frame
        bool HistoryValid = false;
        uint32_t FrameIndex = 0;                 // picks the jitter
        glm::mat4 PrevViewProj{ 1.0f };          // last frame's, without jitter
        bool HasPrevViewProj = false;

        // ---- render scale (SceneRenderer::RenderScale / Dynamic): the scene at RenderW x RenderH, the rest at OutW x OutH
        uint32_t OutW = 1, OutH = 1, RenderW = 1, RenderH = 1;
        float Scale = 1.0f;                      // what this frame uses
        glm::vec2 DepthScale{ 1.0f };            // render size / output size (passes after the upscale read scene buffers by it)
        std::unique_ptr<Shader> Upscale;         // spatial upscale (no TAA): Lanczos 2 with clamping
        uint32_t UpTex = 0, UpFBO = 0, UpW = 0, UpH = 0;
        // GPU time of a whole Render: GL_TIME_ELAPSED queries in a ring, read when available (no waiting)
        uint32_t TimeQ[4] = { 0, 0, 0, 0 };
        bool TimeAsked[4] = { false, false, false, false };
        int TimeHead = 0;
        float GpuMs = 0.0f;                      // the newest result
        std::chrono::steady_clock::time_point LastFrame{}, LastChange{};
        double SumMs = 0.0;                      // measurements since the last change
        int SumN = 0;
        bool TimerUsable = true;

        void BeginTimer() {
#ifndef __EMSCRIPTEN__
            if (Gfx::IsVulkan()) return;           // (no timer queries in the RHI yet: PickScale uses the frame interval)
            if (!TimeQ[0]) glCreateQueries(GL_TIME_ELAPSED, 4, TimeQ);
            // read every finished query (oldest first), then start this frame's
            for (int k = 1; k <= 4; k++) {
                const int q = (TimeHead + k) % 4;
                if (!TimeAsked[q]) continue;
                GLint ready = 0;
                glGetQueryObjectiv(TimeQ[q], GL_QUERY_RESULT_AVAILABLE, &ready);
                if (!ready) continue;
                GLuint64 ns = 0;
                glGetQueryObjectui64v(TimeQ[q], GL_QUERY_RESULT, &ns);
                TimeAsked[q] = false;
                GpuMs = (float)(ns / 1.0e6);
                SumMs += GpuMs;
                SumN++;
            }
            if (TimeAsked[TimeHead]) { TimerUsable = true; return; }     // still running four frames on: skip this one
            glBeginQuery(GL_TIME_ELAPSED, TimeQ[TimeHead]);
            TimeAsked[TimeHead] = true;
#endif
        }
        void EndTimer() {
#ifndef __EMSCRIPTEN__
            if (Gfx::IsVulkan()) return;
            GLint active = 0;
            glGetQueryiv(GL_TIME_ELAPSED, GL_CURRENT_QUERY, &active);
            if (active) glEndQuery(GL_TIME_ELAPSED);
            TimeHead = (TimeHead + 1) % 4;
#endif
        }

        // The scale for this frame: fixed, or moved towards the GPU time budget (cost goes with the pixel count, so
        // the scale by the square root of budget / time), at most every half second, in steps of 0.05
        float PickScale(float fixedScale, const DynamicResolution& d, bool dynamic) {
            const auto now = std::chrono::steady_clock::now();
#ifdef __EMSCRIPTEN__
            const bool noQueries = true;
#else
            const bool noQueries = Gfx::IsVulkan();
#endif
            if (noQueries && LastFrame.time_since_epoch().count() != 0) {   // no timer queries: the time between frames
                GpuMs = std::chrono::duration<float, std::milli>(now - LastFrame).count();
                SumMs += GpuMs;
                SumN++;
            }
            LastFrame = now;
            auto snap = [](float s) { return std::round(s * 20.0f) / 20.0f; };
            if (!dynamic) { SumMs = 0.0; SumN = 0; return std::clamp(snap(fixedScale), 0.5f, 1.0f); }
            const float lo = std::clamp(snap(std::min(d.MinScale, d.MaxScale)), 0.5f, 1.0f);
            const float hi = std::clamp(snap(std::max(d.MinScale, d.MaxScale)), lo, 1.0f);
            float s = std::clamp(Scale, lo, hi);
            if (std::chrono::duration<float>(now - LastChange).count() >= 0.5f && SumN >= 6) {
                const float avg = (float)(SumMs / SumN);
                const float target = std::max(d.TargetMs, 0.1f);
                float want = s;
                if (avg > target * 0.95f || avg < target * 0.75f)
                    want = s * std::sqrt(target * 0.85f / std::max(avg, 0.1f));
                want = std::clamp(snap(std::clamp(want, s - 0.15f, s + 0.05f)), lo, hi);   // down fast, up slowly
                if (want != s) { s = want; LastChange = now; }
                SumMs = 0.0;
                SumN = 0;
            }
            return s;
        }

        // Spatial upscale of the HDR scene colour to the output size (TAA off)
        uint32_t UpscaleSpatial(uint32_t source, uint32_t srcW, uint32_t srcH, uint32_t w, uint32_t h) {
            if (!UpTex || UpW != w || UpH != h) {
                if (UpFBO) Gfx::DeleteFramebuffer(UpFBO);
                if (UpTex) Gfx::DeleteTexture(UpTex);
                UpTex = Gfx::CreateRenderTexture(Gfx::Format::RGBA16F, w, h);
                UpFBO = Gfx::CreateFramebufferWith(UpTex);
                UpW = w; UpH = h;
            }
            if (!FogVAO) FogVAO = Gfx::CreateVertexArray();
            Gfx::BindFramebuffer(UpFBO);
            Gfx::Viewport(0, 0, (int)w, (int)h);
            Shader& s = *Upscale;
            s.Bind();
            s.SetInt("u_Source", 0);
            s.SetVec2("u_SourceSize", glm::vec2((float)srcW, (float)srcH));
            Gfx::BindTexture(0, source);
            DrawFullscreen(FogVAO);
            return UpTex;
        }

        // Particles casting shadows (last frame's draws: this frame's are gathered after the shadow passes) go into the sun
        // cascades through Scene::SunShadowExtra while the shadow passes run; none = no hook (cached cascades stay cached)
        void ArmParticleShadows(Scene& scene, const Camera& camera) {
            scene.SunShadowExtra = nullptr;
            bool any = false;
            for (const ParticleDraw& d : ParticleDraws) any = any || (d.CastShadows && d.Ribbon.empty() && !d.Empty());
            glm::vec3 dir, color;
            if (!any || !ParticleShadow || !scene.SunLight(dir, color)) return;
            Scene::SetLightingSamplerUnits(*ParticleShadow);
            const glm::vec3 center = camera.Position;
            scene.SunShadowExtra = [this, dir, center](int, const glm::mat4& vp) {
                Gfx::SetDepthWrite(true);
                RenderStats::ParticleShadows += Particles->RenderShadows(ParticleDraws, vp, dir, center, *ParticleShadow, Shadows.Frame);
            };
        }

        ~Impl() {
            if (DepthCopy) glDeleteTextures(1, &DepthCopy);
            if (GlassDepth) glDeleteTextures(1, &GlassDepth);
            if (GlassFB) Gfx::DeleteFramebuffer(GlassFB);
            if (OitFB) Gfx::DeleteFramebuffer(OitFB);
            if (OitAccum) Gfx::DeleteTexture(OitAccum);
            if (OitReveal) Gfx::DeleteTexture(OitReveal);
            if (SceneColor) Gfx::DeleteTexture(SceneColor);
            if (SelDepth) glDeleteTextures(1, &SelDepth);
            if (ContactDepth) glDeleteTextures(1, &ContactDepth);
            if (FogTex) Gfx::DeleteTexture(FogTex);
            if (FogVAO) Gfx::DeleteVertexArray(FogVAO);
            if (MaskFBO) Gfx::DeleteFramebuffer(MaskFBO);
            if (MaskTex) Gfx::DeleteTexture(MaskTex);
            if (UpFBO) Gfx::DeleteFramebuffer(UpFBO);
            if (UpTex) Gfx::DeleteTexture(UpTex);
#ifndef __EMSCRIPTEN__
            if (TimeQ[0]) glDeleteQueries(4, TimeQ);
#endif
            DestroyHistory();
        }

        // A fullscreen triangle (tonemap.vert) into the bound framebuffer, no depth / cull / blend; the defaults after
        static void DrawFullscreen(uint32_t vao) {
            Gfx::SetDepthTest(false);
            Gfx::SetCull(Gfx::Cull::None);
            Gfx::SetBlend(-1, {});
            Gfx::BindVertexArray(vao);
            Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
            Gfx::BindVertexArray(0);
            Gfx::SetCull(Gfx::Cull::Back);
            Gfx::SetDepthTest(true);
            Gfx::BindFramebuffer(0);
        }

        void DestroyHistory() {
            for (int i = 0; i < 2; i++) {
                if (HistoryFBO[i]) Gfx::DeleteFramebuffer(HistoryFBO[i]);
                if (HistoryTex[i]) Gfx::DeleteTexture(HistoryTex[i]);
                HistoryFBO[i] = HistoryTex[i] = 0;
            }
            HistoryValid = false;
        }

        // Sub-pixel offsets: the first 8 points of the Halton (2, 3) sequence, centred on the pixel
        static float Halton(uint32_t i, uint32_t base) {
            float f = 1.0f, r = 0.0f;
            for (; i > 0; i /= base) { f /= (float)base; r += f * (float)(i % base); }
            return r;
        }

        // Blend this frame (the HDR target) into the history; returns the resolved texture, which replaces the HDR
        // colour for bloom and the tone map. camera = the jittered one the frame was drawn with.
        uint32_t ResolveTAA(const Camera& jittered, const glm::mat4& curViewProj, uint32_t width, uint32_t height,
                            float feedback, bool showVelocity, glm::vec2 jitterPx = glm::vec2(0.0f)) {
            if (!HistoryTex[0] || HistoryW != width || HistoryH != height) {
                DestroyHistory();
                for (int i = 0; i < 2; i++) {
                    HistoryTex[i] = Gfx::CreateRenderTexture(Gfx::Format::RGBA16F, width, height);
                    HistoryFBO[i] = Gfx::CreateFramebufferWith(HistoryTex[i]);
                }
                HistoryW = width;
                HistoryH = height;
            }
            const int read = HistoryIndex, write = 1 - HistoryIndex;
            if (!FogVAO) FogVAO = Gfx::CreateVertexArray();
            Gfx::BindFramebuffer(HistoryFBO[write]);
            Gfx::Viewport(0, 0, (int)width, (int)height);
            Shader& s = *TAAResolve;
            s.Bind();
            s.SetInt("u_Current", 0);
            s.SetInt("u_History", 1);
            s.SetInt("u_Velocity", 2);
            s.SetInt("u_Depth", 3);
            s.SetMat4("u_InvViewProj", glm::inverse(jittered.GetViewProjection()));
            s.SetMat4("u_CurViewProj", curViewProj);
            s.SetMat4("u_PrevViewProj", PrevViewProj);
            s.SetInt("u_HistoryValid", HistoryValid ? 1 : 0);
            s.SetFloat("u_Feedback", feedback);
            s.SetInt("u_ShowVelocity", showVelocity ? 1 : 0);
            // upscaling: this frame is smaller than the history; its samples sit at texel centres - jitter (render px)
            s.SetInt("u_Upscale", (HDR->GetWidth() != width || HDR->GetHeight() != height) ? 1 : 0);
            s.SetVec2("u_JitterPx", jitterPx);
            Gfx::BindTexture(0, HDR->GetColorAttachment());
            Gfx::BindTexture(1, HistoryTex[read]);
            Gfx::BindTexture(2, HDR->GetVelocityAttachment());
            Gfx::BindTexture(3, HDR->GetDepthAttachment());
            DrawFullscreen(FogVAO);
            HistoryIndex = write;
            HistoryValid = !showVelocity;        // the debug view writes no colour history
            return HistoryTex[write];
        }

        // Wireframe: fill once for depth and entity IDs (colour off), then the edges as lines on top
        void DrawWireframe(Scene& scene, const Camera& camera, bool xray) {
            Shader& s = *Wire;
            s.Bind();
            s.SetVec3("u_WireColor", glm::vec3(0.55f, 0.58f, 0.62f));
            s.SetInt("u_WirePass", 0);
            Gfx::SetColorMask(0, false, false, false, false);
            scene.Render(camera, s, *Draws, nullptr, nullptr, Scene::RenderPass::Opaque);
            scene.Render(camera, s, *Draws, nullptr, nullptr, Scene::RenderPass::Transparent);
            Gfx::SetColorMask(0, true, true, true, true);

            s.SetInt("u_WirePass", 1);
            Gfx::SetColorMask(1, false, false, false, false);    // the IDs come from the fill
            Gfx::SetWireframe(true);
            if (xray) { Gfx::SetDepthTest(false); Gfx::SetCull(Gfx::Cull::None); }
            else {
                Gfx::SetDepthFunc(Gfx::Compare::LessEqual);
                Gfx::SetPolygonOffset(true, -1.0f, -1.0f);        // lines win over their own filled faces
            }
            Gfx::SetDepthWrite(false);
            scene.Render(camera, s, *Draws, nullptr, nullptr, Scene::RenderPass::Opaque);
            scene.Render(camera, s, *Draws, nullptr, nullptr, Scene::RenderPass::Transparent);
            Gfx::SetDepthWrite(true);
            Gfx::SetPolygonOffset(false);
            Gfx::SetDepthFunc(Gfx::Compare::Less);
            Gfx::SetDepthTest(true);
            Gfx::SetCull(Gfx::Cull::Back);
            Gfx::SetWireframe(false);
            Gfx::SetColorMask(1, true, true, true, true);
        }

        // The selected parts into the mask: R where they are in front of the scene depth, G where hidden
        void DrawSelectionMask(Scene& scene, const Camera& camera, uint32_t depthTex, uint32_t width, uint32_t height) {
            if (!MaskTex || MaskW != width || MaskH != height) {
                if (MaskFBO) Gfx::DeleteFramebuffer(MaskFBO);
                if (MaskTex) Gfx::DeleteTexture(MaskTex);
                MaskTex = Gfx::CreateRenderTexture(Gfx::Format::RG8, width, height, false);
                MaskFBO = Gfx::CreateFramebufferWith(MaskTex);
                MaskW = width;
                MaskH = height;
            }
            Gfx::BindFramebuffer(MaskFBO);
            Gfx::Viewport(0, 0, (int)width, (int)height);
            Gfx::ClearColor(0, glm::vec4(0.0f));
            Shader& s = *SelectMask;
            s.Bind();
            s.SetInt("u_SceneDepth", 8);
            s.SetVec2("u_DepthScale", DepthScale);
            Gfx::BindTexture(8, depthTex);
            Gfx::SetDepthTest(false);
            Gfx::BlendState max;
            max.On = true;
            max.Src = max.Dst = max.SrcA = max.DstA = Gfx::BlendFactor::One;
            max.Op = max.OpA = Gfx::BlendOp::Max;
            Gfx::SetBlend(-1, max);
            scene.Render(camera, s, *Draws, nullptr, nullptr, Scene::RenderPass::Selected);
            Gfx::SetBlend(-1, {});
            Gfx::SetDepthTest(true);
            Gfx::BindTexture(8, 0);
        }

        // AO multiplied into the bound HDR target's colour (ao_apply.frag: depth-aware upsample), entity IDs kept
        void MultiplyAO(const Camera& view, uint32_t aoDepth, float strength) {
            Gfx::SetDepthTest(false);
            Gfx::SetDepthWrite(false);
            Gfx::BlendState mul;
            mul.On = true;
            mul.Src = mul.SrcA = Gfx::BlendFactor::DstColor;      // colour x AO
            mul.Dst = mul.DstA = Gfx::BlendFactor::Zero;
            Gfx::SetBlend(0, mul);
            Gfx::SetColorMask(1, false, false, false, false);     // keep the entity IDs
            AOApply->Bind();
            AOApply->SetInt("u_AO", 0);
            AOApply->SetFloat("u_AOStrength", strength);
            AOApply->SetInt("u_Depth", 1);
            AOApply->SetMat4("u_InvProj", glm::inverse(view.GetProjection()));
            Gfx::BindTexture(1, aoDepth);
            Gfx::BindTexture(0, AO->GetOutput());
            if (!FogVAO) FogVAO = Gfx::CreateVertexArray();   // the empty VAO the fullscreen passes share
            Gfx::BindVertexArray(FogVAO);
            Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
            Gfx::BindVertexArray(0);
            Gfx::SetColorMask(1, true, true, true, true);
            Gfx::SetBlend(0, {});
            Gfx::SetDepthWrite(true);
            Gfx::SetDepthTest(true);
        }

        // Scene Color node: the picture so far (opaque, sky, decals) copied with mips, for graphs in the see-through pass
        uint32_t CopySceneColor() {
            const uint32_t w = HDR->GetWidth(), h = HDR->GetHeight();
            if (!SceneColor || SceneColorW != (int)w || SceneColorH != (int)h) {
                if (SceneColor) Gfx::DeleteTexture(SceneColor);
                const uint32_t levels = std::min(8u, 1u + (uint32_t)std::floor(std::log2((float)std::max(w, h))));
                SceneColor = Gfx::CreateRenderTexture(Gfx::Format::RGBA16F, w, h, true, levels);
                Gfx::SamplerDesc s;
                s.Mip = Gfx::Filter::Linear;              // (blur: a level between two)
                s.U = s.V = Gfx::Wrap::Clamp;
                Gfx::SetSampler(SceneColor, s);
                SceneColorW = (int)w; SceneColorH = (int)h;
            }
            Gfx::CopyTexture(HDR->GetColorAttachment(), 0, 0, SceneColor, 0, 0, w, h, 1);
            Gfx::GenerateMipmaps(SceneColor);
            RenderStats::SceneColorCopies++;
            HDR->Bind();
            return SceneColor;
        }

        // Weighted blended OIT: the see-through parts summed into the OIT targets in any order (depth tested against the
        // scene, not written; entity IDs still written, so clicks pick glass), then one pass lays them over the picture
        void DrawOIT(Scene& scene, const Camera& view, Shader& lit, auto shadows, auto env) {
            const uint32_t w = HDR->GetWidth(), h = HDR->GetHeight();
            if (!OitFB || OitW != w || OitH != h) {
                if (OitAccum) Gfx::DeleteTexture(OitAccum);
                if (OitReveal) Gfx::DeleteTexture(OitReveal);
                if (OitFB) Gfx::DeleteFramebuffer(OitFB);
                OitAccum = Gfx::CreateRenderTexture(Gfx::Format::RGBA32F, w, h, false);
                OitReveal = Gfx::CreateRenderTexture(Gfx::Format::R16F, w, h, false);
                OitFB = Gfx::CreateFramebuffer();
                Gfx::FramebufferTexture(OitFB, 0, OitAccum);
                Gfx::FramebufferTexture(OitFB, 2, OitReveal);
                Gfx::FramebufferDrawBuffers(OitFB, 0b111);
                OitW = w; OitH = h;
                OitIDs = OitDepth = 0;
            }
            // the HDR target's entity IDs and depth (remade on a resize: attached again when they change)
            if (OitIDs != HDR->GetEntityIDAttachment() || OitDepth != HDR->GetDepthAttachment()) {
                OitIDs = HDR->GetEntityIDAttachment();
                OitDepth = HDR->GetDepthAttachment();
                Gfx::FramebufferTexture(OitFB, 1, OitIDs);
                Gfx::FramebufferTexture(OitFB, Gfx::DepthAttachment, OitDepth);
            }
            Gfx::BindFramebuffer(OitFB);
            Gfx::Viewport(0, 0, (int)w, (int)h);
            Gfx::ClearColor(0, glm::vec4(0.0f));
            Gfx::ClearColor(2, glm::vec4(1.0f));
            Gfx::BlendState sum;                          // sums
            sum.On = true;
            sum.Src = sum.Dst = sum.SrcA = sum.DstA = Gfx::BlendFactor::One;
            Gfx::BlendState reveal;                       // product of 1 - coverage
            reveal.On = true;
            reveal.Src = reveal.SrcA = Gfx::BlendFactor::Zero;
            reveal.Dst = reveal.DstA = Gfx::BlendFactor::OneMinusSrcColor;
            Gfx::SetBlend(0, sum);
            Gfx::SetBlend(2, reveal);
            scene.OITPass = true;
            scene.Render(view, lit, *Draws, shadows, env, Scene::RenderPass::Transparent);
            scene.OITPass = false;
            Gfx::SetBlend(-1, {});
            RenderStats::OITLayers += (uint32_t)Draws->Transparent.size();
            // lay them over the scene: colour only, no depth test
            HDR->Bind();
            OitComposite->Bind();
            OitComposite->SetInt("u_Accum", 0);
            OitComposite->SetInt("u_Reveal", 1);
            Gfx::BindTexture(0, OitAccum);
            Gfx::BindTexture(1, OitReveal);
            Gfx::SetDepthTest(false);
            Gfx::SetDepthWrite(false);
            Gfx::BlendState over;
            over.On = true;
            over.Src = over.SrcA = Gfx::BlendFactor::SrcAlpha;
            over.Dst = over.DstA = Gfx::BlendFactor::OneMinusSrcAlpha;
            Gfx::SetBlend(0, over);
            Gfx::SetColorMask(1, false, false, false, false);
            if (!FogVAO) FogVAO = Gfx::CreateVertexArray();
            Gfx::BindVertexArray(FogVAO);
            Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
            Gfx::BindVertexArray(0);
            Gfx::SetColorMask(1, true, true, true, true);
            Gfx::SetBlend(0, {});
            Gfx::SetDepthWrite(true);
            Gfx::SetDepthTest(true);
        }

        // Lamp squares drawn with casters left out (shadow caster culling) hold what this camera needs only: their cache
        // is redrawn when it moves (GatherShadowViews). Called once the views' GpuCull is known, whether culled or not
        void NoteCulledLamps(const Camera& view, ShadowContext* shadows) {
            if (!shadows) return;
            const glm::mat4 cameraView = view.GetView();
            auto entryOf = [&](const ShadowView& sv) -> ShadowContext::PointCache* {
                if (sv.Light < 0 || sv.AtlasTile == 0 || sv.Light >= (int)Draws->Lights.size()) return nullptr;
                const int k = Draws->Lights[(size_t)sv.Light].AtlasEntry;
                return k >= 0 && k < (int)shadows->AtlasEntries.size() ? &shadows->AtlasEntries[(size_t)k].Cache : nullptr;
            };
            for (const ShadowView& sv : Draws->Views) if (auto* c = entryOf(sv)) c->Culled = false;   // drawn this frame
            for (const ShadowView& sv : Draws->Views)
                if (auto* c = entryOf(sv)) { c->Culled = c->Culled || sv.GpuCull; c->CullView = cameraView; }
        }

        // A fullscreen pass blended over the finished picture (SRC_ALPHA, ONE_MINUS_SRC_ALPHA), states put back after
        void DrawOver(uint32_t targetFBO, uint32_t width, uint32_t height) {
            Gfx::BindFramebuffer(targetFBO);
            Gfx::Viewport(0, 0, (int)width, (int)height);
            Gfx::BlendState over;
            over.On = true;
            over.Src = over.SrcA = Gfx::BlendFactor::SrcAlpha;
            over.Dst = over.DstA = Gfx::BlendFactor::OneMinusSrcAlpha;
            Gfx::SetDepthTest(false);
            Gfx::SetCull(Gfx::Cull::None);
            Gfx::SetBlend(-1, over);
            Gfx::BindVertexArray(FogVAO);
            Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
            Gfx::BindVertexArray(0);
            Gfx::SetBlend(-1, {});
            Gfx::SetCull(Gfx::Cull::Back);
            Gfx::SetDepthTest(true);
            Gfx::BindFramebuffer(0);
        }

        void DrawOutline(uint32_t targetFBO, uint32_t width, uint32_t height, const glm::vec3& color, float lineWidth) {
            if (!FogVAO) FogVAO = Gfx::CreateVertexArray();
            Shader& s = *Outline;
            s.Bind();
            s.SetInt("u_Mask", 0);
            s.SetVec3("u_Color", color);
            s.SetFloat("u_Width", std::clamp(lineWidth, 0.5f, 8.0f));
            Gfx::BindTexture(0, MaskTex);
            s.SetInt("u_IDs", 1);
            s.SetVec2("u_DepthScale", DepthScale);
            Gfx::BindTexture(1, HDR->GetEntityIDAttachment());   // lines between selected objects that touch
            DrawOver(targetFBO, width, height);
        }

        // The editor's ground grid over the finished picture, tested against the scene's depth (grid.frag)
        void DrawGrid(uint32_t targetFBO, uint32_t width, uint32_t height, const Camera& camera) {
            if (!FogVAO) FogVAO = Gfx::CreateVertexArray();
            Shader& s = *Grid;
            s.Bind();
            const glm::mat4 vp = camera.GetUnjitteredViewProjection();
            s.SetMat4("u_ViewProj", vp);
            s.SetMat4("u_InvViewProj", glm::inverse(vp));
            s.SetVec3("u_CamPos", camera.Position);
            s.SetFloat("u_Near", camera.GetNear());
            s.SetFloat("u_Far", camera.GetFar());
            s.SetFloat("u_Opacity", 1.0f);
            s.SetVec2("u_DepthScale", DepthScale);
            s.SetInt("u_Depth", 0);
            Gfx::BindTexture(0, HDR->GetDepthAttachment());
            DrawOver(targetFBO, width, height);
            Gfx::BindTexture(0, 0);
        }

        void DrawFog(const FogOfWarState& fog, const Camera& camera, uint32_t depthTex) {
            if (!FogTex || FogW != fog.Width || FogD != fog.Depth) {
                if (FogTex) Gfx::DeleteTexture(FogTex);
                Gfx::TextureDesc d;
                d.Fmt = Gfx::Format::RG8;
                d.Width = (uint32_t)fog.Width;
                d.Height = (uint32_t)fog.Depth;
                FogTex = Gfx::CreateTexture(d);
                Gfx::SamplerDesc s;                                               // linear: soft edges between cells
                s.Mipmaps = false;
                s.U = s.V = Gfx::Wrap::Border;                                    // outside the map: never seen (0)
                Gfx::SetSampler(FogTex, s);
                FogW = fog.Width;
                FogD = fog.Depth;
                FogRevision = fog.Revision - 1;
            }
            if (FogRevision != fog.Revision && fog.Texels.size() >= size_t(FogW) * FogD * 2) {
                Gfx::UploadTexture(FogTex, 0, 0, 0, 0, (uint32_t)FogW, (uint32_t)FogD, 1, Gfx::Format::RG8, fog.Texels.data(), size_t(FogW) * FogD * 2);
                FogRevision = fog.Revision;
            }
            if (!FogVAO) FogVAO = Gfx::CreateVertexArray();
            auto lin = [](const glm::vec3& c) { return glm::pow(glm::clamp(c, glm::vec3(0.0f), glm::vec3(1.0f)), glm::vec3(2.2f)); };
            Shader& s = *FogShader;
            s.Bind();
            s.SetInt("u_Depth", 0);
            s.SetInt("u_Fog", 1);
            s.SetMat4("u_InvViewProjection", glm::inverse(camera.GetViewProjection()));
            s.SetVec2("u_FogOrigin", fog.Origin);
            s.SetVec2("u_FogSize", glm::vec2(fog.Width, fog.Depth) * fog.CellSize);
            s.SetVec3("u_HiddenColor", lin(fog.HiddenColor));
            s.SetVec3("u_ExploredColor", lin(fog.ExploredColor));
            s.SetFloat("u_ExploredAlpha", fog.ExploredAlpha);
            Gfx::BindTexture(0, depthTex);
            Gfx::BindTexture(1, FogTex);
            Gfx::BlendState over;
            over.On = true;
            over.Src = over.SrcA = Gfx::BlendFactor::SrcAlpha;
            over.Dst = over.DstA = Gfx::BlendFactor::OneMinusSrcAlpha;
            Gfx::SetBlend(0, over);
            Gfx::SetColorMask(1, false, false, false, false);   // keep the entity IDs (clicks still pick)
            Gfx::SetDepthTest(false);
            Gfx::SetDepthWrite(false);
            DrawFullscreen(FogVAO);
            Gfx::SetDepthWrite(true);
            Gfx::SetDepthTest(true);
            Gfx::SetColorMask(1, true, true, true, true);
            Gfx::SetBlend(-1, Gfx::BlendState{});
        }

        // Copy the HDR target's depth (decals read it while it is still attached for drawing)
        uint32_t CopyDepth(uint32_t width, uint32_t height) { return CopyDepthInto(DepthCopy, DepthCopyW, DepthCopyH, width, height); }
        uint32_t CopyDepthInto(uint32_t& tex, uint32_t& texW, uint32_t& texH, uint32_t width, uint32_t height) {
            if (!tex || texW != width || texH != height) {
                if (tex) Gfx::DeleteTexture(tex);
                Gfx::TextureDesc d;
                d.Fmt = Gfx::DescribeTexture(HDR->GetDepthAttachment()).Fmt;   // the same format (a copy needs it)
                d.Width = width;
                d.Height = height;
                tex = Gfx::CreateTexture(d);
                Gfx::SamplerDesc s;
                s.Min = s.Mag = Gfx::Filter::Nearest;
                s.Mipmaps = false;
                s.U = s.V = Gfx::Wrap::Clamp;
                Gfx::SetSampler(tex, s);
                texW = width;
                texH = height;
            }
            Gfx::CopyTexture(HDR->GetDepthAttachment(), 0, 0, tex, 0, 0, width, height);
            return tex;
        }
        std::unique_ptr<ParticleRenderer> Particles;
        std::shared_ptr<GpuParticles> GpuSim;              // GPU emitters (compute; desktop; shared with a second view)
        std::unique_ptr<Shader> RibbonShader;              // trails: ribbon.vert + particle.frag
        std::vector<ParticleDraw> ParticleDraws;           // reused each frame (last frame's cast the shadows: before Gather)
        std::unique_ptr<Shader> ParticlePixel;             // particle.vert / .frag lit per pixel (MDB_PARTICLE_PIXEL; desktop)
        std::unique_ptr<Shader> ParticleShadow;            // particle.vert + particle_shadow.frag (sun cascades)
        std::unique_ptr<DrawList> Draws = std::make_unique<DrawList>();   // this frame's batches and instances
        std::unique_ptr<Environment> Env;
        // Lightmap bakes (Scene::LightmapBake)
        std::function<std::string(const std::shared_ptr<Renderable>&)> GeometryNamer;
        struct BakeJob {                   // (shared with a second view: whichever draws first follows the bake)
            std::unique_ptr<LightmapBaker> Baker;
            int RequestSeen = 0, CancelSeen = 0;
            Scene* S = nullptr;
            std::string Out;
        };
        std::shared_ptr<BakeJob> Bake = std::make_shared<BakeJob>();
        void UpdateLightmapBake(Scene& scene);
        std::shared_ptr<ReflectionProbes> Probes;   // reflection probes: captured scene cubemaps (ReflectionProbeComponent)
        std::shared_ptr<LightProbeVolumes> Volumes; // light probe volumes: grids of baked light (LightProbeVolumeComponent)
        bool SSRVariant = false;
        bool CausticsVariant = false;            // Lit / LitArea are compiled with MDB_CAUSTICS (water with caustics seen lately)
        uint64_t CausticsLastSeen = 0;
        bool ParallaxVariant = false;            // Lit / LitArea are compiled with MDB_PARALLAX (parts with parallax occlusion drawn lately)
        uint64_t ParallaxLastSeen = 0;           // the frame a parallax part was last in the draw list
        uint64_t FrameNo = 0;
        // Lit / LitArea with the variants on now (each is code that costs registers even unused: only while needed)
        void ApplyLitInjections() {
            std::string d;
            if (SSRVariant) d += "#define MDB_SSR 1\n";
            if (ParallaxVariant) d += "#define MDB_PARALLAX 1\n";
            if (CausticsVariant) d += "#define MDB_CAUSTICS 1\n";
            if (WebProbes) d += "#define MDB_WEB_PROBES 1\n";
            if (WebLightmaps) d += "#define MDB_WEB_LIGHTMAPS 1\n";
            Lit->SetInjection(Shader::Injection{ d, "", "", "" });
            LitArea->SetInjection(Shader::Injection{ "#define MDB_AREA_LIGHTS 1\n" + d, "", "", "" });
            Lit->Reload();
            LitArea->Reload();
        }                 // Lit / LitArea are compiled with MDB_SSR (screen-space reflections on)
        bool WebProbes = false;                  // the web build: Lit / LitArea are lit.frag's MDB_WEB_PROBES variant (the level has probes)
        bool WebLightmaps = false;               // the web build: lit.frag's MDB_WEB_LIGHTMAPS variant (lightmaps loaded; wins over probes)
        std::unique_ptr<ShadowAtlas> Atlas;
        std::unique_ptr<DirectionalShadowMap> SunShadow;
        ShadowContext Shadows;
        std::unique_ptr<Framebuffer> HDR;
        std::unique_ptr<SSAO> AO;
        std::unique_ptr<Bloom> Glow;
        std::unique_ptr<PostProcess> Final;

        bool EnvPending = false;
        // The physical sky (Scene::Sky): on, the settings it was baked with (sun aside), the sun it was baked for, when
        bool PhysOn = false;
        uint64_t PhysHash = 0;
        glm::vec3 PhysSun{ 0.0f };
        std::chrono::steady_clock::time_point PhysClock{};
        std::string EnvRequested;                // "" = procedural

        std::string ShaderPath(const char* name) const { return EngineDir + "Shaders/" + name; }

        void BakePendingEnvironment() {
            if (!EnvPending) return;
            EnvPending = false;
            Splash::Status(EnvRequested.empty() ? std::string("Preparing the sky") : "Baking the sky (" + EnvRequested + ")");
            if (Probes) Probes->RequestBakeAll();    // the captures show the sky
            if (Volumes) Volumes->RequestBakeAll();
            if (EnvRequested.empty()) Env->UseProcedural();
            else if (!Env->LoadHDR(Mounts::File(AssetDir, "Environments/" + EnvRequested))) {
                ENGINE_WARN("Environment '{}' could not be loaded, using the procedural sky", EnvRequested);
                Env->UseProcedural();
            }
            Splash::Status("Drawing the first frame");   // the rest of it (grass scatter, leaf mipmaps), apart from the bake
        }
    };

    SceneRenderer::SceneRenderer(const std::string& engineDir, const std::string& assetDir, uint32_t width, uint32_t height)
        : m_Impl(std::make_unique<Impl>()) {
        Impl& I = *m_Impl;
        I.AssetDir = assetDir;
        I.EngineDir = engineDir;
        // The web build compiles what a game may never use on first use (a browser compiles shaders slowly: each of these
        // took 0.3 to 1.3 s of start-up): area-light variants, the editor's wireframe / selection / grid, fog, decals
        auto rarely = [](const std::string& vs, const std::string& fs, Shader::Injection inj = {}) {
#ifdef __EMSCRIPTEN__
            return Shader::CreateLazy(vs, fs, std::move(inj));
#else
            return std::make_unique<Shader>(vs, fs, std::move(inj));
#endif
        };
        I.Lit = std::make_unique<Shader>(I.ShaderPath("lit.vert"), I.ShaderPath("lit.frag"));
        // The variants with area lights (tubes, rects: MDB_AREA_LIGHTS), used only for frames that have one: their code made
        // the plain shader about 0.3 ms slower on the village even when it never ran
        I.LitArea = rarely(I.ShaderPath("lit.vert"), I.ShaderPath("lit.frag"), Shader::Injection{ "#define MDB_AREA_LIGHTS 1\n", "", "", "" });
        I.PointDepth = std::make_unique<Shader>(I.ShaderPath("shadow.vert"), I.ShaderPath("shadow.frag"));
        I.SunDepth = std::make_unique<Shader>(I.ShaderPath("shadow.vert"), I.ShaderPath("sun_shadow.frag"));
        I.ParticleShader = std::make_unique<Shader>(I.ShaderPath("particle.vert"), I.ShaderPath("particle.frag"));
        I.ParticleShader->QuietMissing = true;   // given the lighting uniforms (lit emitters)
        I.Particles = std::make_unique<ParticleRenderer>();
#ifndef __EMSCRIPTEN__
        I.ParticlePixel = std::make_unique<Shader>(I.ShaderPath("particle.vert"), I.ShaderPath("particle.frag"),
            Shader::Injection{ "#define MDB_PARTICLE_PIXEL 1\n", "", "#define MDB_PARTICLE_PIXEL 1\n", "" });
        I.ParticlePixel->QuietMissing = true;
#endif
        I.GpuSim = std::make_shared<GpuParticles>(I.EngineDir + "Shaders");
        I.RibbonShader = std::make_unique<Shader>(I.ShaderPath("ribbon.vert"), I.ShaderPath("particle.frag"));
        I.DecalShader = rarely(I.ShaderPath("decal.vert"), I.ShaderPath("decal.frag"));
        I.Decals = std::make_unique<DecalRenderer>();
        I.FoliageShader = std::make_unique<Shader>(I.ShaderPath("foliage.vert"), I.ShaderPath("lit.frag"));
        I.FoliageArea = rarely(I.ShaderPath("foliage.vert"), I.ShaderPath("lit.frag"), Shader::Injection{ "#define MDB_AREA_LIGHTS 1\n", "", "", "" });
        I.Foliage = std::make_unique<FoliageRenderer>();
        I.VolFogMarch = rarely(I.ShaderPath("tonemap.vert"), I.ShaderPath("volfog.frag"));
        I.VolFogComposite = rarely(I.ShaderPath("tonemap.vert"), I.ShaderPath("volfog_composite.frag"));
        I.OitComposite = rarely(I.ShaderPath("tonemap.vert"), I.ShaderPath("oit_composite.frag"));
        I.ParticleShadow = rarely(I.ShaderPath("particle.vert"), I.ShaderPath("particle_shadow.frag"));
        I.ParticleShadow->QuietMissing = true;
        I.FogPass = std::make_unique<VolumetricFog>();
        I.Clouds = std::make_unique<VolumetricClouds>(I.EngineDir + "Shaders/");
        I.CamFx = std::make_unique<CameraEffects>(I.EngineDir + "Shaders/");
        I.FogShader = rarely(I.ShaderPath("tonemap.vert"), I.ShaderPath("fog.frag"));
        I.Post = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("tonemap.frag"));
        I.SSAOShader = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("ssao.frag"));
        I.SSAOBlur = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("ssao_blur.frag"));
        I.AOApply = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("ao_apply.frag"));
        I.BloomDown = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("bloom_down.frag"));
        I.BloomUp = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("bloom_up.frag"));
        I.FXAA = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("fxaa.frag"));
        I.Sharpen = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("sharpen.frag"));
        I.UserPost = std::make_unique<PostShaders>(I.EngineDir, I.AssetDir);
        I.Wire = rarely(I.ShaderPath("lit.vert"), I.ShaderPath("wire.frag"));
        I.SelectMask = rarely(I.ShaderPath("lit.vert"), I.ShaderPath("select_mask.frag"));
        I.Outline = rarely(I.ShaderPath("tonemap.vert"), I.ShaderPath("outline.frag"));
        I.Grid = rarely(I.ShaderPath("tonemap.vert"), I.ShaderPath("grid.frag"));
        I.TAAResolve = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("taa.frag"));
        I.Upscale = std::make_unique<Shader>(I.ShaderPath("tonemap.vert"), I.ShaderPath("upscale.frag"));
        I.Prepass = std::make_unique<Shader>(I.ShaderPath("lit.vert"), I.ShaderPath("depth_prepass.frag"));
        I.FoliagePrepass = std::make_unique<Shader>(I.ShaderPath("foliage.vert"), I.ShaderPath("depth_prepass.frag"));
        I.Prepass->QuietMissing = true;       // given the lighting uniforms like the lit shaders
        // Shader graph materials draw with copies of these four that carry the graph (Renderer/ShaderGraph.h): they
        // record what they are given, which is replayed onto the copy when a batch switches to it
        { int v = 0; for (Shader* s : { I.Lit.get(), I.Prepass.get(), I.PointDepth.get(), I.SunDepth.get() }) { s->Record = true; s->GraphVariant = v++; } }
        I.LitArea->Record = true;             // shader graphs replay its uniforms too (their programs have no area lights)
        I.LitArea->GraphVariant = 0;
        SGProgram::SetShaderDir(I.ShaderPath(""));
        Impostors::SetShaderDir(I.ShaderPath(""));
        LightClusters::SetShaderDir(I.EngineDir + "Shaders");   // light_clusters.comp: point lights binned on the GPU
        I.FoliagePrepass->QuietMissing = true;
        I.Wire->QuietMissing = true;          // given the lit.frag lighting uniforms (Scene::Render)
        I.SelectMask->QuietMissing = true;

        I.Env = std::make_unique<Environment>(engineDir + "Shaders/");
        I.Probes = std::make_shared<ReflectionProbes>(engineDir + "Shaders/");
        I.Probes->SetCacheDir(assetDir.empty() ? std::string() : assetDir + "../Library/ProbeCache/");   // saved captures (Library is git-ignored)
        I.Volumes = std::make_shared<LightProbeVolumes>(engineDir + "Shaders/");
        I.Volumes->SetCacheDir(assetDir.empty() ? std::string() : assetDir + "../Library/ProbeCache/");
        I.Probes->FillExtra = [v = I.Volumes.get()](Scene& s, const Camera& c, DrawList& l) { v->Fill(s, c, l); };   // captures see the volumes too
        I.EnvPending = true;      // the procedural sky, baked by the first Render, unless a scene asks for another first
                                  // (baking it here was thrown away by every scene with a sky map: about 35 ms at start)

        I.Atlas = std::make_unique<ShadowAtlas>(8192);           // the texture is made on first use (ShadowSettings::AtlasSize)
        I.SunShadow = std::make_unique<DirectionalShadowMap>(2048);
        I.Shadows.Atlas = I.Atlas.get();
        I.Shadows.Sun = I.SunShadow.get();
        I.Shadows.PointDepth = I.PointDepth.get();
        I.Shadows.SunDepth = I.SunDepth.get();

        I.HDR = std::make_unique<Framebuffer>(width, height);
        I.OutW = I.RenderW = std::max(width, 1u);
        I.OutH = I.RenderH = std::max(height, 1u);
        I.AO = std::make_unique<SSAO>(width, height);
        I.Glow = std::make_unique<Bloom>(width, height);
        I.Final = std::make_unique<PostProcess>(width, height);
    }

    SceneRenderer::~SceneRenderer() = default;

    void SceneRenderer::ShareWorldFrom(SceneRenderer& owner) {
        Impl& I = *m_Impl;
        const Impl& O = *owner.m_Impl;
        I.GpuSim = O.GpuSim;
        I.Probes = O.Probes;
        I.Volumes = O.Volumes;
        I.Bake = O.Bake;
    }

    void SceneRenderer::Render(Scene& scene, const Camera& camera, uint32_t width, uint32_t height) {
        // A secondary view: what it counts is put back afterwards, and the scene knows (Scene::SecondaryView)
        struct SecondaryGuard {
            Scene& S; bool On; RenderStats::Saved Kept;
            SecondaryGuard(Scene& s, bool on) : S(s), On(on) { S.SecondaryView = on; if (on) Kept = RenderStats::Save(); }
            ~SecondaryGuard() { S.SecondaryView = false; if (On) RenderStats::Restore(Kept); }
        } secondaryGuard(scene, Secondary);
        Impl& I = *m_Impl;
        I.Gpu.BeginFrame();
        if (!Secondary) Impostors::NewFrame();           // one new impostor bake a frame
        if (!scene.Sky.Physical) I.BakePendingEnvironment();   // (a physical sky leaves the panorama asked for until it is off)
        if (!Secondary) I.UpdateLightmapBake(scene);   // (shared: the first view this frame follows it)
        scene.EnsureLightmaps(I.AssetDir);               // the scene's baked lighting file, when it changed
        width = std::max(width, 1u);
        height = std::max(height, 1u);
        // Render scale: the scene passes at RenderW x RenderH (`width` / `height` until the upscale), then the output size
        I.OutW = width;
        I.OutH = height;
        {
            const Scene::ResolutionOverrideSettings& ro = scene.ResolutionOverride;
            DynamicResolution dyn = Dynamic;
            if (ro.Dynamic >= 0) dyn.Enabled = ro.Dynamic == 1;
            if (ro.TargetMs > 0.0f) dyn.TargetMs = ro.TargetMs;
            if (ro.MinScale > 0.0f) dyn.MinScale = ro.MinScale;
            if (ro.MaxScale > 0.0f) dyn.MaxScale = ro.MaxScale;
            const float fixedScale = ro.Scale > 0.0f ? ro.Scale : RenderScale;
            const float scale = Mode == ViewMode::Rendered ? (I.Scale = I.PickScale(fixedScale, dyn, dyn.Enabled)) : 1.0f;
            I.RenderW = std::max(1u, (uint32_t)std::lround(width * scale));
            I.RenderH = std::max(1u, (uint32_t)std::lround(height * scale));
            if (scale >= 1.0f) { I.RenderW = width; I.RenderH = height; }
            if (Mode == ViewMode::Rendered) {
                RenderStats::RenderScale = scale;
                RenderStats::RenderWidth = I.RenderW; RenderStats::RenderHeight = I.RenderH;
                RenderStats::OutputWidth = width; RenderStats::OutputHeight = height;
                RenderStats::GpuFrameMs = I.GpuMs;
            }
        }
        I.BeginTimer();
        width = I.RenderW;
        height = I.RenderH;
        const bool scaled = width != I.OutW || height != I.OutH;
        scene.MipBias = 0.0f;                            // (probe / volume captures draw at their own size: set after them)
        I.HDR->Resize(width, height);

        // The wind keeps blowing in Edit mode and while paused (trees sway; see Scene::Wind)
        const auto now = std::chrono::steady_clock::now();
        if (!Secondary) {                                // (a second view draws the same moment)
            scene.WindTimePrev = scene.WindTime;
            scene.WindTime += std::clamp(std::chrono::duration<float>(now - I.WindClock).count(), 0.0f, 0.1f);
        }
        I.WindClock = now;

        // The time of day places the sun; the physical sky follows the sun light (drawn live, its ambient light baked
        // again when the sun has moved 1.5 degrees, at most 4 times a second, or at once when a setting changed)
        if (scene.Sky.TimeOfDay) ApplyTimeOfDay(scene, scene.Sky);
        if (scene.Sky.Physical) {
            const SkySettings& s = scene.Sky;
            Environment::PhysicalSky p;
            glm::vec3 dir, color;
            if (scene.SunLight(dir, color)) p.SunDir = -dir;
            else p.SunDir = s.TimeOfDay ? SkySunDirection(s) : glm::normalize(glm::vec3(0.5f, 0.6f, 0.4f));
            // at night the light is the moon: the sky stays the sun's (below the horizon)
            if (s.TimeOfDay) p.SunDir = SkySunDirection(s);
            p.Haze = s.Haze; p.Exposure = s.Exposure; p.SunSize = s.SunSize;
            p.Clouds = s.Clouds; p.CloudDensity = s.CloudDensity; p.Stars = s.Stars;
            const float wa = glm::radians(scene.Wind.Direction);
            p.CloudWind = glm::vec2(std::cos(wa), std::sin(wa)) * scene.Wind.Speed * s.CloudSpeed * 12.0f;   // faster up there
            p.Time = scene.WindTime;
            // Volumetric clouds replace the flat layer in the live sky (the ambient bake keeps it: overcast is dimmer)
            Environment::PhysicalSky live = p;
            if (VolumetricClouds::Active(s)) live.Clouds = 0.0f;
            I.Env->SetPhysical(&live);
            I.CloudSky = live;
            I.CloudFrame.SunDir = p.SunDir;
            I.CloudFrame.Wind = p.CloudWind;
            I.CloudFrame.Time = p.Time;
            I.CloudFrame.Intensity = scene.AmbientIntensity;
            const float key[8] = { s.Haze, s.Exposure, s.SunSize, s.Clouds, s.CloudDensity, s.Stars ? 1.0f : 0.0f,
                                   I.Env->RotationDegrees, 1.0f };
            uint64_t h = 1469598103934665603ull;
            for (float f : key) { uint32_t b; std::memcpy(&b, &f, 4); h = (h ^ b) * 1099511628211ull; }
            const bool changed = !I.PhysOn || h != I.PhysHash;
            const bool moved = glm::dot(p.SunDir, I.PhysSun) < std::cos(glm::radians(1.5f)) &&
                               std::chrono::duration<float>(now - I.PhysClock).count() > 0.25f;
            if (changed || moved) {
                I.Env->BakePhysical(p);
                RenderStats::SkyBakes++;
                I.PhysSun = p.SunDir;
                I.PhysClock = now;
                if (changed && !Secondary) { I.Probes->RequestBakeAll(); I.Volumes->RequestBakeAll(); }   // a new sky, not the sun moving
                I.PhysHash = h;
                I.PhysOn = true;
            }
        }
        else if (I.PhysOn) {
            I.PhysOn = false;
            I.Env->SetPhysical(nullptr);
            I.EnvPending = true;                     // the panorama (or procedural sky) asked for, again
            I.BakePendingEnvironment();
        }

        const bool rendered = Mode == ViewMode::Rendered;
        const bool wireframe = Mode == ViewMode::Wireframe;
        // Volumetric clouds' shadow map, before anything is lit (lit.frag and the fog read it through the scene)
        scene.CloudShadowMap = 0;
        if (rendered && I.Env->Physical() && VolumetricClouds::Active(scene.Sky)) {
            I.Clouds->UpdateShadow(scene, scene.Sky, I.CloudFrame, camera.Position);
            if (scene.CloudShadowMap) RenderStats::CloudShadows = 1;
        }
        ShadowContext* shadows = rendered ? &I.Shadows : nullptr;     // the editor's simple views have no shadows
        const Environment* env = rendered ? I.Env.get() : nullptr;

        // Temporal anti-aliasing (Rendered only: the editor's simple views stay crisp and steady). Everything is
        // drawn through `view`, the camera shifted by this frame's sub-pixel jitter; the motion vectors use the
        // unjittered matrices, this frame's and last frame's.
        const bool taa = rendered && (scene.ResolutionOverride.Taa >= 0 ? scene.ResolutionOverride.Taa == 1 : Post.TAA);
        Camera view = camera;
        glm::vec2 jitterPx(0.0f);                             // render pixels
        if (taa) {
            // upscaling needs more phases so every output pixel gets nearby samples: 8 / scale^2 (FSR 2's rule), 8..32
            const float s = (float)width / (float)I.OutW;
            const uint32_t phases = scaled ? std::clamp((uint32_t)std::lround(8.0f / (s * s)), 8u, 32u) : 8u;
            const uint32_t i = (I.FrameIndex++ % phases) + 1;  // Halton from index 1 (index 0 is the corner)
            jitterPx = glm::vec2(Impl::Halton(i, 2) - 0.5f, Impl::Halton(i, 3) - 0.5f);
            view.SetJitter(jitterPx * 2.0f / glm::vec2((float)width, (float)height));
        }
        else I.HistoryValid = false;                          // starts fresh when TAA comes back
        const glm::mat4 curViewProj = camera.GetUnjitteredViewProjection();
        // Camera effects (depth of field, motion blur) on the Rendered view; motion blur wants the motion vectors
        // written even without TAA
        const bool camFx = rendered && CameraEffectsOn && !(taa && ShowMotionVectors);
        const bool writeVelocity = taa || (camFx && scene.CameraFx.MotionBlur && !ReduceMotion);
        // AO on the opaque scene (not in wireframe, nor the plain motion-vector debug view)
        const bool aoOn = Post.AOEnabled && !wireframe && !(taa && ShowMotionVectors);
        const bool aoDebug = aoOn && Post.AODebug && rendered;   // Debug > Ambient Occlusion Only: the tone map shows the buffer
        if (!I.HasPrevViewProj) { I.PrevViewProj = curViewProj; I.HasPrevViewProj = true; }
        for (Shader* s : { I.Lit.get(), I.LitArea.get(), I.FoliageShader.get(), I.FoliageArea.get(), I.Wire.get(), I.SelectMask.get() }) {
            s->SetMat4("u_CurViewProjection", curViewProj);
            s->SetMat4("u_PrevViewProjection", I.PrevViewProj);
        }
        for (Shader* s : { I.Lit.get(), I.LitArea.get(), I.Wire.get(), I.SelectMask.get() }) s->SetFloat("u_SceneWindTimePrev", scene.WindTimePrev);

        // Vulkan (roadmap Phase 3 item 2, in stages): the passes ported to the RHI so far, in the same order as below:
        // shadow maps, the depth pre-pass (opaque + grass), contact shadows, SSAO on the ambient light, the lit opaque
        // scene, grass, the sky, volumetric clouds, see-through parts, volumetric fog, the TAA resolve or the spatial
        // upscale (render scale), bloom, the tone map, FXAA and sharpening. The rest (particles, decals, probes, the editor's overlays) are left out
        // until they are ported. Drawn through `view` (jittered with TAA), like the OpenGL path below.
        if (Gfx::IsVulkan()) {
            const uint32_t w = I.RenderW, h = I.RenderH;
            scene.MipBias = scaled ? std::log2((float)w / (float)I.OutW) : 0.0f;
            I.FoliagePrepass->SetMat4("u_CurViewProjection", curViewProj);
            I.FoliagePrepass->SetMat4("u_PrevViewProjection", I.PrevViewProj);
            const int viewMode = Mode == ViewMode::Solid ? 1 : Mode == ViewMode::Textured ? 2 : 0;   // the editor's views
            for (Shader* s : { I.Lit.get(), I.LitArea.get(), I.FoliageShader.get(), I.FoliageArea.get() }) s->SetInt("u_ViewMode", viewMode);
            I.HighlightSorted = Highlight;            // the selection to outline (sorted for BuildDrawList's lookups)
            std::sort(I.HighlightSorted.begin(), I.HighlightSorted.end());
            I.Draws->Highlight = &I.HighlightSorted;
            // Occlusion culling and the GPU scene as on GL (sun shadow caster culling, off by default, is GL only)
            I.FrameNumber++;
            const bool occlusion = rendered && DepthPrepass && scene.OcclusionCulling && !I.Oracle && OcclusionCulling::Supported();
            if (!occlusion && I.Occlusion) I.Occlusion->Reset();
            I.Draws->WantBoxes = occlusion;
            // Shadow caster culling (off by default): the shadow maps are then drawn after the pre-pass, their casters
            // tested against its depth (OcclusionCulling::CullShadows)
            const bool shadowCull = shadows && rendered && DepthPrepass && !wireframe && scene.ShadowCasterCulling &&
                OcclusionCulling::Supported() && !(I.Occlusion && I.Occlusion->ShadowResting());
            I.Draws->WantShadowBoxes = shadowCull;
            if (!scene.ShadowCasterCulling && I.Occlusion) I.Occlusion->WakeShadows();
            if (occlusion && I.Occlusion) I.Shadows.HiddenLights = I.Occlusion->HiddenLights();
            else I.Shadows.HiddenLights.clear();
            if (!I.Still && GpuScene::Supported()) {
                I.Still = std::make_unique<GpuScene>();
                I.Still->SetShaderDir(I.EngineDir + "Shaders");
            }
            I.Draws->Gpu = Secondary ? nullptr : I.Still.get();   // (a second view draws every part itself)
            if (scene.Reflections.Enabled != I.SSRVariant) {   // screen-space reflections: the lit shaders' variant
                I.SSRVariant = scene.Reflections.Enabled;
                I.ApplyLitInjections();
            }
            if (rendered) {                           // reflection probes and light volumes: captured / baked before the view
                const ReflectionProbes::Shaders capture{ I.Lit.get(), I.LitArea.get(), I.PointDepth.get(), I.SunDepth.get() };
                if (!Secondary) I.Probes->Update(scene, capture, I.Env.get(), I.Shadows.Settings);
                I.Volumes->SetAutoRebake(LightVolumeAutoRebake);
                if (!Secondary) I.Volumes->Update(scene, *I.Probes, capture, I.Env.get(), I.Shadows.Settings);
            }
            scene.MipBias = scaled ? std::log2((float)w / (float)I.OutW) : 0.0f;   // (the captures reset it)
            { PROFILE_SCOPE("Build draw list"); scene.BuildDrawList(*I.Draws, view, shadows); }
            if (rendered) { I.Probes->Fill(scene, camera, *I.Draws); I.Volumes->Fill(scene, camera, *I.Draws); }
            else { I.Draws->Probes.clear(); I.Draws->ProbeTexture = 0; I.Draws->Volumes.clear(); I.Draws->VolumeTexture = 0; }
            if (shadows && !shadowCull) {
                I.NoteCulledLamps(view, shadows);
                PROFILE_SCOPE("Shadow passes"); I.ArmParticleShadows(scene, camera); scene.RenderShadows(I.Shadows, *I.Draws); scene.SunShadowExtra = nullptr;
            }
            I.HDR->Bind();
            // Rendered: near black under the sky. The editor views: a flat grey (linear; about 0.2 on screen)
            if (rendered) I.HDR->Clear(0.005f, 0.005f, 0.01f, 1.0f);
            else if (wireframe) I.HDR->Clear(0.018f, 0.019f, 0.022f, 1.0f);
            else I.HDR->Clear(0.045f, 0.047f, 0.052f, 1.0f);
            I.Shadows.ContactDepth = 0; I.Shadows.AOMap = 0; I.Shadows.SSRColor = 0;
            uint32_t selDepth = 0;                    // the solid scene's depth, for the selection outline
            auto copySelDepth = [&]() {
                if (!I.Draws->Selected.empty())
                    selDepth = I.CopyDepthInto(I.SelDepth, I.SelDepthW, I.SelDepthH, I.HDR->GetWidth(), I.HDR->GetHeight());
                I.HDR->Bind();
            };
            if (wireframe) {
                PROFILE_SCOPE("Wireframe pass");
                I.DrawWireframe(scene, view, XRay);
                copySelDepth();
            }
            else {
                const bool prepass = DepthPrepass;
                if (prepass) {
                    PROFILE_SCOPE("Depth pre-pass");
                    Gfx::SetColorMask(0, false, false, false, false);
                    Gfx::SetColorMask(1, false, false, false, false);
                    bool culling = false;
                    if (occlusion) {
                        PROFILE_SCOPE("Occlusion culling");
                        if (!I.Occlusion) {
                            I.Occlusion = std::make_unique<OcclusionCulling>();
                            I.Occlusion->SetShaderDir(I.EngineDir + "Shaders");
                        }
                        culling = I.Occlusion->Begin(*I.Draws, view.GetViewProjection(), I.HDR->GetWidth(), I.HDR->GetHeight());
                        I.HDR->Bind();
                    }
                    scene.Render(view, *I.Prepass, *I.Draws, nullptr, nullptr, Scene::RenderPass::Opaque);
                    if (culling) {
                        { PROFILE_SCOPE("Occlusion culling"); I.Occlusion->Phase1(*I.Draws, I.HDR->GetDepthAttachment()); }
                        I.HDR->Bind();
                        scene.Render(view, *I.Prepass, *I.Draws, nullptr, nullptr, Scene::RenderPass::Opaque);
                    }
                    copySelDepth();                       // grass, decals and glass don't hide the selection
                    if (shadows && I.Shadows.Settings.Enabled && I.Shadows.Settings.ContactLength > 0.0f)
                        I.Shadows.ContactDepth = I.CopyDepthInto(I.ContactDepth, I.ContactDepthW, I.ContactDepthH, I.HDR->GetWidth(), I.HDR->GetHeight());
                    I.Foliage->Render(scene, view, *I.FoliagePrepass, *I.Draws, nullptr, nullptr, true);   // advances wind, trampling
                    if (culling) { PROFILE_SCOPE("Occlusion culling"); I.Occlusion->Phase2(*I.Draws, I.HDR->GetDepthAttachment()); }
                    if (occlusion && I.Occlusion && I.Still && I.Still->Ready()) {   // the GPU scene's lit pass against this pyramid
                        PROFILE_SCOPE("GPU scene");
                        uint32_t tex = 0;
                        int levels = 0;
                        glm::uvec2 screen(0);
                        glm::mat4 vp(1.0f);
                        if (I.Occlusion->Pyramid(I.HDR->GetDepthAttachment(), view.GetViewProjection(), I.HDR->GetWidth(), I.HDR->GetHeight(),
                                                 tex, levels, screen, vp)) {
                            I.Still->CullLit(tex, levels, screen, vp);
                            I.Still->CameraSection = 0;
                        }
                    }
                    if (occlusion && I.Occlusion) {          // lamps whose reach nothing seen is in (read a few frames later)
                        PROFILE_SCOPE("Occlusion culling");
                        I.LightSpheres.clear();
                        I.LightKeys.clear();
                        for (const PointLightData& l : I.Draws->Lights) {
                            if (l.AtlasEntry < 0 || l.AtlasEntry >= (int)I.Shadows.AtlasEntries.size()) continue;
                            const auto& ae = I.Shadows.AtlasEntries[(size_t)l.AtlasEntry];
                            if (ae.Tile == 0) continue;
                            I.LightSpheres.push_back(glm::vec4(l.Pos, ae.Far + l.Extent));
                            I.LightKeys.push_back(ae.Entity);
                        }
                        I.Occlusion->TestLights(I.LightSpheres, I.LightKeys, I.FrameNumber, I.HDR->GetDepthAttachment(),
                                                view.GetViewProjection(), I.HDR->GetWidth(), I.HDR->GetHeight());
                    }
                    if (shadowCull) {
                        {
                            PROFILE_SCOPE("Shadow culling");
                            if (!I.Occlusion) {
                                I.Occlusion = std::make_unique<OcclusionCulling>();
                                I.Occlusion->SetShaderDir(I.EngineDir + "Shaders");
                            }
                            I.Occlusion->CullShadows(*I.Draws, I.HDR->GetDepthAttachment(), view.GetViewProjection(),
                                I.HDR->GetWidth(), I.HDR->GetHeight(), culling);   // Phase2 built this frame's pyramid
                            const OcclusionCulling::Stats& st = I.Occlusion->LastShadowStats();
                            RenderStats::ShadowCastersTested = st.Tested;
                            RenderStats::ShadowCastersCulled = st.Culled;
                        }
                        I.NoteCulledLamps(view, shadows);
                        Gfx::SetDepthWrite(true);             // the maps' clears and depth writes
                        Gfx::SetDepthFunc(Gfx::Compare::Less);
                        { PROFILE_SCOPE("Shadow passes"); I.ArmParticleShadows(scene, camera); scene.RenderShadows(I.Shadows, *I.Draws); scene.SunShadowExtra = nullptr; }
                    }
                    I.HDR->Bind();
                    Gfx::SetColorMask(0, true, true, true, true);
                    Gfx::SetColorMask(1, true, true, true, true);
                    Gfx::SetDepthFunc(Gfx::Compare::LessEqual);
                    Gfx::SetDepthWrite(false);
                }
                I.Foliage->BindGroundShade(view);
                const bool aoInLighting = aoOn && prepass && shadows;
                if (aoInLighting) {                       // AO on the ambient light only (lit.frag), from the pre-pass depth
                    PROFILE_SCOPE("SSAO");
                    I.AO->Resize(std::max(w / 2, 1u), std::max(h / 2, 1u));
                    I.SSAOShader->SetFloat("u_NoiseOffset", taa ? std::fmod(I.FrameIndex * 0.618034f, 1.0f) : 0.0f);
                    I.AO->Compute(I.HDR->GetDepthAttachment(), view.GetProjection(), *I.SSAOShader, *I.SSAOBlur);
                    I.HDR->Bind();
                    Gfx::SetDepthFunc(Gfx::Compare::LessEqual);
                    Gfx::SetDepthWrite(false);
                    I.Shadows.AOMap = I.AO->GetOutput();
                    I.Shadows.AOStrength = Post.AOStrength;
                    I.Shadows.ScreenSize = glm::vec2((float)I.HDR->GetWidth(), (float)I.HDR->GetHeight());
                }
                Shader& lit = I.Draws->AreaLights ? *I.LitArea : *I.Lit;
                // Screen-space reflections: last frame's resolved picture, marched along this frame's opaque depth
                const bool ssr = I.SSRVariant && rendered && taa && prepass && shadows && I.HistoryValid && I.HistoryTex[I.HistoryIndex] &&
                    I.HistoryW == I.OutW && I.HistoryH == I.OutH;
                if (ssr) {
                    if (!I.Shadows.ContactDepth)
                        I.Shadows.ContactDepth = I.CopyDepthInto(I.ContactDepth, I.ContactDepthW, I.ContactDepthH, I.HDR->GetWidth(), I.HDR->GetHeight());
                    I.HDR->Bind();
                    Gfx::SetDepthFunc(Gfx::Compare::LessEqual);
                    Gfx::SetDepthWrite(false);
                    const auto& r = scene.Reflections;
                    I.Shadows.SSRColor = I.HistoryTex[I.HistoryIndex];
                    I.Shadows.SSRPrevVP = I.PrevViewProj;
                    I.Shadows.SSRParams = glm::vec4(std::clamp(r.Intensity, 0.0f, 1.0f), std::max(r.MaxDistance, 0.5f),
                                                    std::clamp(r.MaxRoughness, 0.05f, 1.0f), std::max(r.Thickness, 0.01f));
                    RenderStats::ScreenReflections = 1;
                }
                if (writeVelocity) I.HDR->SetVelocityWrites(true);    // motion vectors from the opaque scene and the grass
                { PROFILE_SCOPE("Opaque pass"); scene.Render(view, lit, *I.Draws, shadows, env); }
                if (I.Occlusion && I.Draws->Cull.Section >= 0) {   // the other passes draw the whole list again
                    I.Occlusion->End(*I.Draws);
                    const OcclusionCulling::Stats& st = I.Occlusion->LastStats();
                    RenderStats::OcclusionTested = st.Tested;
                    RenderStats::OcclusionCulled = st.Culled;
                    RenderStats::OcclusionPhase0 = st.Phase0;
                    RenderStats::OcclusionPhase1 = st.Phase1;
                }
                I.Shadows.ContactDepth = 0;
                I.Shadows.SSRColor = 0;
                if (!prepass) copySelDepth();
                { PROFILE_SCOPE("Foliage"); I.Foliage->Render(scene, view, I.Draws->AreaLights ? *I.FoliageArea : *I.FoliageShader, *I.Draws, shadows, env, !prepass); }
                I.Shadows.AOMap = 0;
                if (writeVelocity) I.HDR->SetVelocityWrites(false);
                if (prepass) {
                    Gfx::SetDepthFunc(Gfx::Compare::Less);
                    Gfx::SetDepthWrite(true);
                }
                if (aoOn && !aoInLighting) {              // the editor's views (no shadows): AO multiplied into the opaque scene
                    PROFILE_SCOPE("SSAO");
                    I.AO->Resize(std::max(w / 2, 1u), std::max(h / 2, 1u));
                    I.SSAOShader->SetFloat("u_NoiseOffset", taa ? std::fmod(I.FrameIndex * 0.618034f, 1.0f) : 0.0f);
                    I.AO->Compute(I.HDR->GetDepthAttachment(), view.GetProjection(), *I.SSAOShader, *I.SSAOBlur);
                    const uint32_t aoDepth = I.CopyDepthInto(I.ContactDepth, I.ContactDepthW, I.ContactDepthH, I.HDR->GetWidth(), I.HDR->GetHeight());
                    I.HDR->Bind();
                    if (!aoDebug) I.MultiplyAO(view, aoDepth, Post.AOStrength);
                }
                if (env && rendered) I.Env->DrawSkybox(view, scene.AmbientIntensity);
                if (rendered && I.Env->Show && VolumetricClouds::Active(scene.Sky) && I.Env->Physical()) {   // over the sky, behind the level
                    PROFILE_SCOPE("Volumetric clouds");
                    I.Clouds->Render(scene.Sky, I.CloudFrame, camera, view, I.Env->EnvCube(), I.HDR->GetWidth(), I.HDR->GetHeight(), I.CloudSky);
                    RenderStats::Clouds = 1;
                }
                uint32_t opaqueDepth = 0;                                // the opaque scene's depth, copied once (decals, fog, particles)
                auto depthCopy = [&]() { if (!opaqueDepth) opaqueDepth = I.CopyDepth(I.HDR->GetWidth(), I.HDR->GetHeight()); return opaqueDepth; };
                scene.GatherDecals(I.DecalList);                         // projected onto the opaque scene, under glass
                DecalRenderer::Light decalLight;
                {
                    glm::vec3 sunColor(0.0f);
                    if (scene.SunLight(decalLight.SunDir, sunColor) && rendered) {
                        const float lum = glm::dot(sunColor, glm::vec3(0.2126f, 0.7152f, 0.0722f));
                        decalLight.Sun = std::min(lum / std::max(scene.AmbientIntensity, 0.05f), 20.0f);
                    }
                }
                if (!I.DecalList.empty() && Mode != ViewMode::Solid) {
                    PROFILE_SCOPE("Decals");
                    const uint32_t d = depthCopy();
                    I.HDR->Bind();
                    I.Decals->Render(I.DecalList, view, d, I.HDR->GetWidth(), I.HDR->GetHeight(), *I.DecalShader, decalLight);
                }
                if (!I.Draws->Transparent.empty()) { scene.SeeThroughDepth = depthCopy(); scene.SeeThroughProjection = view.GetProjection(); I.HDR->Bind(); }
                {
                    PROFILE_SCOPE("See-through pass");
                    // Scene Color node: the picture so far copied with mips, only if a graph reads it
                    for (const DrawBatch& b : I.Draws->Transparent)
                        if (b.Graph && b.Graph->UsesSceneColor) { scene.SeeThroughColor = I.CopySceneColor(); break; }
                    const bool oit = (scene.OITOverride >= 0 ? scene.OITOverride == 1 : Post.OIT) && !I.Draws->Transparent.empty();
                    if (oit) I.DrawOIT(scene, view, lit, shadows, env);
                    else scene.Render(view, lit, *I.Draws, shadows, env, Scene::RenderPass::Transparent);
                }
                scene.SeeThroughDepth = 0;
                scene.SeeThroughColor = 0;
                I.GlassDecals.clear();                                   // decals on glass: projected onto the see-through parts' depth
                if (!I.Draws->Transparent.empty() && Mode != ViewMode::Solid)
                    for (const Decal& d : I.DecalList) if (d.OnGlass) I.GlassDecals.push_back(d);
                if (!I.GlassDecals.empty()) {
                    PROFILE_SCOPE("Decals on glass");
                    const uint32_t gw = I.HDR->GetWidth(), gh = I.HDR->GetHeight();
                    const uint32_t opaque = depthCopy();
                    const uint32_t glass = I.CopyDepthInto(I.GlassDepth, I.GlassDepthW, I.GlassDepthH, gw, gh);
                    if (I.GlassFBTex != glass) {
                        if (I.GlassFB) Gfx::DeleteFramebuffer(I.GlassFB);
                        I.GlassFB = Gfx::CreateFramebufferWith(0, glass);
                        I.GlassFBTex = glass;
                    }
                    Gfx::BindFramebuffer(I.GlassFB);
                    Gfx::SetDepthTest(true);
                    Gfx::SetDepthFunc(Gfx::Compare::Less);
                    Gfx::SetDepthWrite(true);
                    Gfx::SetBlend(-1, Gfx::BlendState{});
                    scene.Render(view, *I.Prepass, *I.Draws, nullptr, nullptr, Scene::RenderPass::TransparentDepth);
                    I.HDR->Bind();
                    I.Decals->Render(I.GlassDecals, view, glass, gw, gh, *I.DecalShader, decalLight, opaque);
                }
                if (VolFog.Enabled && rendered) {                        // fog over the scene and the sky (glass as what is behind it)
                    PROFILE_SCOPE("Volumetric fog");
                    I.FogPass->Render(scene, view, *I.VolFogMarch, *I.VolFogComposite, *I.Draws, &I.Shadows, I.Env.get(), depthCopy(),
                                      I.HDR->GetWidth(), I.HDR->GetHeight(), VolFog);
                }
                {   // particles last: over glass, sky and fog
                    PROFILE_SCOPE("Particles");
                    scene.GatherParticles(view, I.ParticleDraws);
                    auto lighting = [&](Shader& s) {
                        s.QuietMissing = true;
                        scene.SetLightingUniforms(view, s, *I.Draws, &I.Shadows, I.Env.get());
                    };
                    // GPU emitters: simulated here (collisions read this frame's depth), drawn with the rest
                    if (Secondary) I.GpuSim->AddDraws(scene, view, I.ParticleDraws);   // (simulated by the first view)
                    else I.GpuSim->Update(scene, view, GpuParticles::WantsDepth(scene) ? depthCopy() : 0, I.HDR->GetWidth(), I.HDR->GetHeight(),
                                          I.ParticleDraws, lighting);
                    bool lit = false, pixel = false, soft = false;
                    for (const ParticleDraw& d : I.ParticleDraws) {
                        if (d.Empty()) continue;
                        lit = lit || (d.Lit > 0.0f && !d.GpuIndirect);
                        pixel = pixel || d.PerPixel;
                        soft = soft || d.Softness > 0.0f;
                    }
                    if (lit) lighting(*I.ParticleShader);
                    else Scene::SetLightingSamplerUnits(*I.ParticleShader);
                    if (I.ParticlePixel) {
                        if (pixel) lighting(*I.ParticlePixel);
                        else Scene::SetLightingSamplerUnits(*I.ParticlePixel);
                    }
                    const uint32_t softDepth = soft && rendered ? depthCopy() : 0;
                    I.HDR->Bind();
                    if (taa) I.HDR->SetVelocityWrites(true);             // fast sparks follow their own motion in TAA
                    I.Particles->Render(I.ParticleDraws, view, *I.ParticleShader, *I.RibbonShader, softDepth, taa, I.PrevViewProj,
                                        I.ParticlePixel.get());
                    if (taa) I.HDR->SetVelocityWrites(false);
                }
                if (scene.Fog.Enabled && ShowFog && scene.Fog.Width > 0 && rendered) {   // fog of war over everything but the sky
                    const uint32_t d = depthCopy();
                    I.HDR->Bind();
                    I.DrawFog(scene.Fog, view, d);
                }
            }
            Framebuffer::Unbind();
            // the temporal resolve (at the output size: it upscales too), else a spatial upscale of a scaled frame
            uint32_t sceneColor = I.HDR->GetColorAttachment();
            if (taa) { PROFILE_SCOPE("TAA resolve"); sceneColor = I.ResolveTAA(view, curViewProj, I.OutW, I.OutH, 0.1f, ShowMotionVectors, jitterPx); }
            else if (scaled) { PROFILE_SCOPE("Upscale"); sceneColor = I.UpscaleSpatial(sceneColor, w, h, I.OutW, I.OutH); }
            if (!Secondary) scene.CameraFxFocus = scene.CameraFx.FocusDistance;   // (the Game view's, when there are two)
            if (camFx) {                              // depth of field, motion blur: on the resolved picture, before bloom
                PROFILE_SCOPE("Camera effects");
                CameraEffects::Frame f;
                f.Color = sceneColor;
                f.Depth = I.HDR->GetDepthAttachment();
                f.Velocity = writeVelocity ? I.HDR->GetVelocityAttachment() : 0;
                f.DepthScale = glm::vec2((float)w / (float)I.OutW, (float)h / (float)I.OutH);
                f.Width = I.OutW;
                f.Height = I.OutH;
                f.InvViewProj = glm::inverse(view.GetViewProjection());
                f.CurViewProj = curViewProj;
                f.PrevViewProj = I.PrevViewProj;
                f.Near = camera.GetNear();
                f.Far = camera.GetFar();
                f.Dt = std::max(scene.WindTime - scene.WindTimePrev, 0.0f);
                Scene::CameraEffectSettings fx = scene.CameraFx;
                if (ReduceMotion) fx.MotionBlur = false;     // accessibility
                sceneColor = I.CamFx->Apply(fx, f);
                if (!Secondary) scene.CameraFxFocus = I.CamFx->FocusNow();
                if (I.CamFx->RanDepthOfField()) RenderStats::DepthOfField = 1;
                if (I.CamFx->RanMotionBlur()) RenderStats::MotionBlur = 1;
            }
            I.PrevViewProj = curViewProj;
            I.DepthScale = glm::vec2((float)w / (float)I.OutW, (float)h / (float)I.OutH);
            // The outline mask is drawn without jitter (unlike the scene), so the outline itself doesn't wobble
            const bool outline = !I.Draws->Selected.empty();
            if (outline) { PROFILE_SCOPE("Selection mask"); I.DrawSelectionMask(scene, camera, selDepth, I.OutW, I.OutH); }
            PostSettings post = Post;
            if (!rendered) {                          // the editor views show the picture as it is
                PostSettings plain;
                plain.ToneMap = 0;
                plain.BloomEnabled = false;
                plain.FXAA = Post.FXAA;
                post = plain;
            }
            post.AOEnabled = false;                   // (in the lighting or multiplied in above)
            const uint32_t aoTex = aoDebug ? I.AO->GetOutput() : 0;   // Debug > Ambient Occlusion Only
            if (aoDebug) { post.AOEnabled = true; post.AODebug = true; }
            if (taa && ShowMotionVectors) { post.ToneMap = 0; post.Gamma = false; post.BloomEnabled = false; }
            uint32_t bloomTex = 0;
            if (post.BloomEnabled) {
                PROFILE_SCOPE("Bloom");
                I.Glow->Resize(I.OutW, I.OutH);
                I.Glow->Compute(sceneColor, *I.BloomDown, *I.BloomUp);
                bloomTex = I.Glow->GetOutput();
            }
            const bool lens = rendered && !(taa && ShowMotionVectors);   // lens and finish: the Rendered view only
            post.Chromatic = lens && !ReduceMotion ? scene.CameraFx.ChromaticAberration : 0.0f;
            post.Sharpen = lens ? scene.CameraFx.Sharpen : 0.0f;
            if (scaled && lens) post.Sharpen = std::max(post.Sharpen, UpscaleSharpen);   // the upscaled picture, a little crisper
            if (ReduceMotion) post.Grain = 0.0f;
            post.ColorVision = ColorVision;
            post.ColorVisionStrength = ColorVisionStrength;
            post.ColorVisionSimulate = ColorVisionSimulate;
            I.Final->Resize(I.OutW, I.OutH);
            I.Final->Apply(sceneColor, aoTex, bloomTex, *I.Post, post);
            I.Final->ApplyFinal(*I.FXAA, *I.Sharpen, post.FXAA && !taa, post.Sharpen);
            if (lens) {                               // the project's post shaders, then a capture if asked for (Scene::PostShaders)
                I.UserPost->Apply(*I.Final, scene.PostShaders, scene.CaptureRequest, I.OutW, I.OutH);
                if (!Secondary) scene.CaptureDone = scene.CaptureRequest;
            }
            // the editor's grid and the selection outline over the finished picture (the outline on top)
            if (ShowGrid) I.DrawGrid(I.Final->GetOutputFramebuffer(), I.OutW, I.OutH, camera);
            if (outline) I.DrawOutline(I.Final->GetOutputFramebuffer(), I.OutW, I.OutH, OutlineColor, OutlineWidth);
            I.EndTimer();
            return;
        }

        // The selection to outline (sorted for BuildDrawList's lookups)
        I.HighlightSorted = Highlight;
        std::sort(I.HighlightSorted.begin(), I.HighlightSorted.end());
        I.Draws->Highlight = &I.HighlightSorted;

        // 1) Depth passes (all point lights + sun)
        // GPU occlusion culling needs the depth pre-pass and the boxes; the oracle (a measurement) replaces it
        I.FrameNumber++;
        const bool occlusion = rendered && DepthPrepass && scene.OcclusionCulling && !I.Oracle && OcclusionCulling::Supported();
        if (!occlusion && I.Occlusion) I.Occlusion->Reset();
        I.Draws->WantBoxes = I.Oracle != nullptr || occlusion;   // the boxes only occlusion culling reads
        // Sun shadow caster culling (OcclusionCulling::CullShadows) tests casters against this frame's pre-pass depth, so
        // the shadow maps are drawn after the pre-pass then (it needs no shadows; the lit passes come after both)
        const bool shadowCull = shadows && rendered && DepthPrepass && !wireframe && scene.ShadowCasterCulling &&
            !I.Oracle && OcclusionCulling::Supported() && !(I.Occlusion && I.Occlusion->ShadowResting());
        I.Draws->WantShadowBoxes = shadowCull;
        if (!scene.ShadowCasterCulling && I.Occlusion) I.Occlusion->WakeShadows();
        // Reflection probes first: a capture draws the scene with the same shaders and its own draw list (Rendered only)
#ifdef __EMSCRIPTEN__
        {   // WebGL2: probes need the lit shaders' MDB_WEB_PROBES variant (no texture unit to spare otherwise): switch while the
            // level has probes (a recompile, about a second in a browser)
            // Lightmaps take the same texture unit (the grass shade's): a level with both gets the lightmaps, not the probes
            auto pv = scene.Registry().view<ReflectionProbeComponent>();
            const bool lightmaps = scene.Lightmaps && scene.Lightmap.Enabled && scene.Lightmaps->PageCount > 0;
            const bool want = pv.begin() != pv.end() && !lightmaps;
            if (want != I.WebProbes || lightmaps != I.WebLightmaps) {
                I.WebProbes = want;
                I.WebLightmaps = lightmaps;
                ENGINE_INFO("Web lit shaders: probes {}, lightmaps {}", want, lightmaps);
                I.ApplyLitInjections();
            }
        }
#endif
#ifndef __EMSCRIPTEN__
        // Screen-space reflections: the ray march is compiled into the lit shaders only while they are on (unused code
        // still costs registers: the area-light loop did, about 0.35 ms on the village)
        if (scene.Reflections.Enabled != I.SSRVariant) {
            I.SSRVariant = scene.Reflections.Enabled;
            I.ApplyLitInjections();
        }
#endif
        if (rendered) {
            const ReflectionProbes::Shaders capture{ I.Lit.get(), I.LitArea.get(), I.PointDepth.get(), I.SunDepth.get() };
            if (!Secondary) I.Probes->Update(scene, capture, I.Env.get(), I.Shadows.Settings);
            I.Volumes->SetAutoRebake(LightVolumeAutoRebake);
            if (!Secondary) I.Volumes->Update(scene, *I.Probes, capture, I.Env.get(), I.Shadows.Settings);
        }
        scene.MipBias = scaled ? std::log2((float)width / (float)I.OutW) : 0.0f;   // every lit / pre-pass draw (SetLightingUniforms)
        // lamp shadows behind walls (OcclusionCulling::TestLights, a few frames old): only while occlusion culling runs
        if (occlusion && I.Occlusion) I.Shadows.HiddenLights = I.Occlusion->HiddenLights();
        else I.Shadows.HiddenLights.clear();
        // The GPU scene (Renderer/GpuScene): still parts during Play, handed over by BuildDrawList, which also culls them for
        // the pre-pass and the shadow views; the lit pass's cull follows the pre-pass (against its Hi-Z pyramid)
        if (!I.Still && GpuScene::Supported()) {
            I.Still = std::make_unique<GpuScene>();
            I.Still->SetShaderDir(I.EngineDir + "Shaders");
        }
        I.Draws->Gpu = Secondary ? nullptr : I.Still.get();   // (a second view draws every part itself)
        { PROFILE_SCOPE("Build draw list"); scene.BuildDrawList(*I.Draws, view, shadows); }
        {   // Parallax occlusion: compiled into the lit shaders while parts with it are drawn (on at once, off after 600 frames
            // without: the unused march cost the village 0.33 ms of opaque pass in registers alone)
            I.FrameNo++;
            if (I.Draws->Parallax) I.ParallaxLastSeen = I.FrameNo;
            const bool want = I.Draws->Parallax || (I.ParallaxVariant && I.FrameNo - I.ParallaxLastSeen < 600);
            // Caustics under water: the same way (water with caustics in view)
            if (!I.Draws->Waters.empty()) I.CausticsLastSeen = I.FrameNo;
            const bool wantCaustics = !I.Draws->Waters.empty() || (I.CausticsVariant && I.FrameNo - I.CausticsLastSeen < 600);
            if (want != I.ParallaxVariant || wantCaustics != I.CausticsVariant) {
                I.ParallaxVariant = want;
                I.CausticsVariant = wantCaustics;
                I.ApplyLitInjections();
            }
        }
        // Lamp squares drawn with casters left out (shadow caster culling) hold what this camera needs only: their cache
        // is redrawn when it moves (GatherShadowViews). Called once the views' GpuCull is known, whether culled or not
        auto noteCulledLamps = [&]() { I.NoteCulledLamps(view, shadows); };
        if (rendered) { I.Probes->Fill(scene, camera, *I.Draws); I.Volumes->Fill(scene, camera, *I.Draws); }
        else { I.Draws->Probes.clear(); I.Draws->ProbeTexture = 0; I.Draws->Volumes.clear(); I.Draws->VolumeTexture = 0; }
        I.Gpu.Mark("uploads");
        if (shadows && !shadowCull) {
            noteCulledLamps();
            { PROFILE_SCOPE("Shadow passes"); I.ArmParticleShadows(scene, camera); scene.RenderShadows(I.Shadows, *I.Draws); scene.SunShadowExtra = nullptr; }
            I.Gpu.Mark("shadows");
        }

        // 2) Scene into the HDR framebuffer, then the sky behind it
        I.HDR->Bind();
        // Rendered: near black under the sky. The editor views: a flat grey (linear; about 0.2 on screen)
        if (rendered) I.HDR->Clear(0.005f, 0.005f, 0.01f, 1.0f);
        else if (wireframe) I.HDR->Clear(0.018f, 0.019f, 0.022f, 1.0f);
        else I.HDR->Clear(0.045f, 0.047f, 0.052f, 1.0f);
        const int viewMode = Mode == ViewMode::Solid ? 1 : Mode == ViewMode::Textured ? 2 : 0;
        for (Shader* s : { I.Lit.get(), I.LitArea.get(), I.FoliageShader.get(), I.FoliageArea.get() }) s->SetInt("u_ViewMode", viewMode);

        uint32_t depthCopy = 0;
        auto depth = [&]() { if (!depthCopy) depthCopy = I.CopyDepth(I.HDR->GetWidth(), I.HDR->GetHeight()); return depthCopy; };
        uint32_t selDepth = 0;                       // depth for the selection outline (copied below when needed)
        if (wireframe) {
            PROFILE_SCOPE("Wireframe pass");
            I.DrawWireframe(scene, view, XRay);
            if (!I.Draws->Selected.empty()) selDepth = I.CopyDepthInto(I.SelDepth, I.SelDepthW, I.SelDepthH, I.HDR->GetWidth(), I.HDR->GetHeight());
        }
        else {
            // Motion vectors come from the opaque scene and the grass (lit.frag location 2); everything drawn after
            // (sky, glass, particles, fog) leaves them, and the resolve works the camera's motion out from depth
            // Depth pre-pass: the opaque scene and the grass, depth only, so the lit passes below shade each pixel
            // once instead of once per overlapping leaf card or blade (they test LEQUAL against it, writing nothing)
            const bool prepass = DepthPrepass;
            // Screen-space reflections read last frame's resolved picture (the TAA history) and march this frame's
            // opaque depth (the contact-shadow copy, made for them if contact shadows are off)
            const bool ssr = I.SSRVariant && rendered && taa && prepass && shadows && I.HistoryValid && I.HistoryTex[I.HistoryIndex] &&
                I.HistoryW == I.OutW && I.HistoryH == I.OutH;   // (read by UV: any size)
            bool contactCopied = false;                // the depth copy for contact shadows (and AO's upsample) is made
            if (prepass) {
                PROFILE_SCOPE("Depth pre-pass");
                glColorMaski(0, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                glColorMaski(1, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                // Occlusion culling (Renderer/OcclusionCulling): what last frame's depth says may be visible first, then
                // what this depth shows of the rest
                bool culling = false;
                if (occlusion) {
                    PROFILE_SCOPE("Occlusion culling");
                    if (!I.Occlusion) {
                        I.Occlusion = std::make_unique<OcclusionCulling>();
                        I.Occlusion->SetShaderDir(I.EngineDir + "Shaders");
                    }
                    culling = I.Occlusion->Begin(*I.Draws, view.GetViewProjection(), I.HDR->GetWidth(), I.HDR->GetHeight());
                }
                scene.Render(view, *I.Prepass, *I.Draws, nullptr, nullptr, Scene::RenderPass::Opaque);
                if (culling) {
                    { PROFILE_SCOPE("Occlusion culling"); I.Occlusion->Phase1(*I.Draws, I.HDR->GetDepthAttachment()); }
                    scene.Render(view, *I.Prepass, *I.Draws, nullptr, nullptr, Scene::RenderPass::Opaque);
                }
                // The selection outline tests against the depth of solid objects only: grass, decals and glass do not hide it
                if (!I.Draws->Selected.empty()) selDepth = I.CopyDepthInto(I.SelDepth, I.SelDepthW, I.SelDepthH, I.HDR->GetWidth(), I.HDR->GetHeight());
                // Contact shadows march through the opaque scene's depth, taken before the grass: with the blades in it,
                // the ground between them flickered (each frame's jittered rays hit or missed thin blades; measured on
                // the terrain demo: 9.9% of pixels changing by more than 3/255 a frame against 4.5% without contact
                // shadows), and grass casts no shadows of its own anyway
                if ((rendered && shadows && I.Shadows.Settings.Enabled && I.Shadows.Settings.ContactLength > 0.0f) || ssr)
                {
                    I.Shadows.ContactDepth = I.CopyDepthInto(I.ContactDepth, I.ContactDepthW, I.ContactDepthH, I.HDR->GetWidth(), I.HDR->GetHeight());
                    contactCopied = true;
                }
                I.Foliage->Render(scene, view, *I.FoliagePrepass, *I.Draws, nullptr, nullptr, true);   // advances wind, trampling
                glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                glDepthFunc(GL_LEQUAL);
                glDepthMask(GL_FALSE);
                if (culling) {
                    PROFILE_SCOPE("Occlusion culling");
                    I.Occlusion->Phase2(*I.Draws, I.HDR->GetDepthAttachment());
                }
                if (occlusion && I.Occlusion && I.Still && I.Still->Ready()) {
                    // the GPU scene's lit pass: its parts against this frame's pyramid (Phase2's, or built for it)
                    PROFILE_SCOPE("GPU scene");
                    uint32_t tex = 0;
                    int levels = 0;
                    glm::uvec2 screen(0);
                    glm::mat4 vp(1.0f);
                    if (I.Occlusion->Pyramid(I.HDR->GetDepthAttachment(), view.GetViewProjection(), I.HDR->GetWidth(), I.HDR->GetHeight(),
                                             tex, levels, screen, vp)) {
                        I.Still->CullLit(tex, levels, screen, vp);
                        I.Still->CameraSection = 0;
                    }
                }
                if (occlusion && I.Occlusion) {
                    // each atlas light's reach against this frame's depth (read back a few frames later): its shadow
                    // squares aren't redrawn while nothing seen is within it (Scene's GatherShadowViews)
                    PROFILE_SCOPE("Occlusion culling");
                    I.LightSpheres.clear();
                    I.LightKeys.clear();
                    for (const PointLightData& l : I.Draws->Lights) {
                        if (l.AtlasEntry < 0 || l.AtlasEntry >= (int)I.Shadows.AtlasEntries.size()) continue;
                        const auto& ae = I.Shadows.AtlasEntries[(size_t)l.AtlasEntry];
                        if (ae.Tile == 0) continue;
                        I.LightSpheres.push_back(glm::vec4(l.Pos, ae.Far + l.Extent));
                        I.LightKeys.push_back(ae.Entity);
                    }
                    I.Occlusion->TestLights(I.LightSpheres, I.LightKeys, I.FrameNumber, I.HDR->GetDepthAttachment(),
                                            view.GetViewProjection(), I.HDR->GetWidth(), I.HDR->GetHeight());
                }
                I.Gpu.Mark("depth pre-pass");
                if (shadowCull) {
                    {
                        PROFILE_SCOPE("Shadow culling");
                        if (!I.Occlusion) {
                            I.Occlusion = std::make_unique<OcclusionCulling>();
                            I.Occlusion->SetShaderDir(I.EngineDir + "Shaders");
                        }
                        I.Occlusion->CullShadows(*I.Draws, I.HDR->GetDepthAttachment(), view.GetViewProjection(),
                            I.HDR->GetWidth(), I.HDR->GetHeight(), culling);   // Phase2 built this frame's pyramid
                        const OcclusionCulling::Stats& st = I.Occlusion->LastShadowStats();
                        RenderStats::ShadowCastersTested = st.Tested;
                        RenderStats::ShadowCastersCulled = st.Culled;
                        if (Profiler::Enabled() && ++I.ShadowCullLog % 300 == 0)
                            ENGINE_INFO("profile: shadow caster culling: {} of {} casters left out", st.Culled, st.Tested);
                    }
                    noteCulledLamps();
                    glDepthMask(GL_TRUE);                  // the maps' clears and depth writes
                    glDepthFunc(GL_LESS);
                    { PROFILE_SCOPE("Shadow passes"); I.ArmParticleShadows(scene, camera); scene.RenderShadows(I.Shadows, *I.Draws); scene.SunShadowExtra = nullptr; }
                    I.Gpu.Mark("shadows");
                    I.HDR->Bind();
                    glDepthFunc(GL_LEQUAL);
                    glDepthMask(GL_FALSE);
                }
                if (I.Oracle && rendered) { PROFILE_SCOPE("Occlusion oracle"); I.Oracle->Run(*I.Draws, view, I.HDR->GetDepthAttachment(), I.HDR->GetWidth(), I.HDR->GetHeight()); }
            }
            // Grass shading the ground under it (lit.frag GroundGrassShade): the fields' maps, for every lit pass below
            I.Foliage->BindGroundShade(view);
            // Ambient occlusion from the pre-pass depth, before any lighting: lit.frag applies it to the ambient light
            // only (sky and environment), so the sun and lamps aren't darkened in creases. Without a pre-pass (or in the
            // editor's Solid / Textured views) it is computed after the opaque scene and multiplied in, as before (below)
#ifdef __EMSCRIPTEN__
            const bool aoInLighting = false;   // the web's lit.frag has no AO sampler (16 textures a shader): applied afterwards
#else
            const bool aoInLighting = aoOn && prepass && shadows;
#endif
            if (aoInLighting) {
                PROFILE_SCOPE("SSAO");
                Framebuffer::Unbind();
                I.AO->Resize(std::max(width / 2, 1u), std::max(height / 2, 1u));
                I.SSAOShader->SetFloat("u_NoiseOffset", taa ? std::fmod(I.FrameIndex * 0.618034f, 1.0f) : 0.0f);
                I.AO->Compute(I.HDR->GetDepthAttachment(), view.GetProjection(), *I.SSAOShader, *I.SSAOBlur);
                I.HDR->Bind();
                glDepthFunc(GL_LEQUAL);
                glDepthMask(GL_FALSE);
                I.Shadows.AOMap = I.AO->GetOutput();
                I.Shadows.AOStrength = Post.AOStrength;
                I.Shadows.ScreenSize = glm::vec2((float)I.HDR->GetWidth(), (float)I.HDR->GetHeight());
                I.Gpu.Mark("SSAO");
            }
            if (writeVelocity) I.HDR->SetVelocityWrites(true);
            if (ssr) {
                const auto& r = scene.Reflections;
                I.Shadows.SSRColor = I.HistoryTex[I.HistoryIndex];
                I.Shadows.SSRPrevVP = I.PrevViewProj;
                I.Shadows.SSRParams = glm::vec4(std::clamp(r.Intensity, 0.0f, 1.0f), std::max(r.MaxDistance, 0.5f),
                                                std::clamp(r.MaxRoughness, 0.05f, 1.0f), std::max(r.Thickness, 0.01f));
                RenderStats::ScreenReflections = 1;
            }
            { PROFILE_SCOPE("Opaque pass"); scene.Render(view, I.Draws->AreaLights ? *I.LitArea : *I.Lit, *I.Draws, shadows, env); }
            if (I.Occlusion && I.Draws->Cull.Section >= 0) {   // the other passes draw the whole list again
                I.Occlusion->End(*I.Draws);
                const OcclusionCulling::Stats& st = I.Occlusion->LastStats();
                RenderStats::OcclusionTested = st.Tested;
                RenderStats::OcclusionCulled = st.Culled;
                RenderStats::OcclusionPhase0 = st.Phase0;
                RenderStats::OcclusionPhase1 = st.Phase1;
                if (Profiler::Enabled() && ++I.OcclusionLog % 300 == 0)
                    ENGINE_INFO("profile: occlusion culling: {} of {} opaque parts hidden, pre-pass drew {} + {}", st.Culled, st.Tested, st.Phase0, st.Phase1);
            }
            I.Gpu.Mark("opaque scene");
            I.Shadows.ContactDepth = 0;                    // no contact shadows on grass (thin blades: not worth the rays)
            I.Shadows.SSRColor = 0;                        // nor reflections (grass, glass, decals, fog)
            if (!prepass && !I.Draws->Selected.empty())
                selDepth = I.CopyDepthInto(I.SelDepth, I.SelDepthW, I.SelDepthH, I.HDR->GetWidth(), I.HDR->GetHeight());
            { PROFILE_SCOPE("Foliage"); I.Foliage->Render(scene, view, I.Draws->AreaLights ? *I.FoliageArea : *I.FoliageShader, *I.Draws, shadows, env, !prepass); }   // grass: opaque, before the sky
            I.Gpu.Mark("grass");
            I.Shadows.ContactDepth = 0;                    // not for glass, decals or fog
            I.Shadows.AOMap = 0;
            if (writeVelocity) I.HDR->SetVelocityWrites(false);
            if (prepass) {
                glDepthFunc(GL_LESS);
                Gfx::SetDepthWrite(true);
            }
            // Ambient occlusion, on the opaque scene only: computed from its depth and multiplied into the HDR colour
            // now, before the sky, glass, volumetric fog and particles (which it must not darken: fog in front of a
            // crevice hides it) and before the TAA resolve (which averages AO's noise away). It used to multiply the
            // finished picture in the tone map, so it darkened the fog and flickered with the TAA jitter.
            if (aoOn && !aoInLighting) {
                PROFILE_SCOPE("SSAO");
                Framebuffer::Unbind();
                // Half resolution: a quarter of the cost (1.0 -> 0.3 ms at 1080p on an RTX 2060); AO is soft
                I.AO->Resize(std::max(width / 2, 1u), std::max(height / 2, 1u));
                I.SSAOShader->SetFloat("u_NoiseOffset", taa ? std::fmod(I.FrameIndex * 0.618034f, 1.0f) : 0.0f);
                I.AO->Compute(I.HDR->GetDepthAttachment(), view.GetProjection(), *I.SSAOShader, *I.SSAOBlur);
                // The depth-aware upsample reads the depth: a copy (sampling the attached one would be a feedback
                // loop), taken now, with the grass in it (the contact-shadow copy is taken before the grass; it is
                // finished with by now)
                const uint32_t aoDepth = I.CopyDepthInto(I.ContactDepth, I.ContactDepthW, I.ContactDepthH, I.HDR->GetWidth(), I.HDR->GetHeight());
                I.HDR->Bind();
                if (!aoDebug) I.MultiplyAO(view, aoDepth, Post.AOStrength);
                I.Gpu.Mark("SSAO");
            }
            if (rendered) I.Env->DrawSkybox(view, scene.AmbientIntensity);
            I.Gpu.Mark("sky");
            if (rendered && I.Env->Show && VolumetricClouds::Active(scene.Sky) && I.Env->Physical()) {   // over the sky, behind the level
                PROFILE_SCOPE("Volumetric clouds");
                I.Clouds->Render(scene.Sky, I.CloudFrame, camera, view, I.Env->EnvCube(), I.HDR->GetWidth(), I.HDR->GetHeight(), I.CloudSky);
                RenderStats::Clouds = 1;
            }
            I.Gpu.Mark("clouds");
            // Decals and fog both read the depth; it is copied once (after the opaque scene, the only depth writer)
            scene.GatherDecals(I.DecalList);                          // the scripts' and the placed ones
            DecalRenderer::Light decalLight;                          // normal-mapped decals' relief: the sun against the sky
            {
                glm::vec3 sunColor(0.0f);
                if (scene.SunLight(decalLight.SunDir, sunColor) && rendered) {
                    const float lum = glm::dot(sunColor, glm::vec3(0.2126f, 0.7152f, 0.0722f));
                    decalLight.Sun = std::min(lum / std::max(scene.AmbientIntensity, 0.05f), 20.0f);
                }
            }
            if (!I.DecalList.empty() && Mode != ViewMode::Solid)       // projected onto the opaque scene, under glass
                I.Decals->Render(I.DecalList, view, depth(), I.HDR->GetWidth(), I.HDR->GetHeight(), *I.DecalShader, decalLight);
            I.Gpu.Mark("decals");
            {   // glass etc. over the sky; shader graphs there can read the opaque scene's depth (Scene Depth node)
                PROFILE_SCOPE("Transparent pass");
                if (!I.Draws->Transparent.empty()) { scene.SeeThroughDepth = depth(); scene.SeeThroughProjection = view.GetProjection(); }
#ifndef __EMSCRIPTEN__
                // Scene Color node: the picture so far (opaque, sky, decals) copied with mips, only if a graph reads it
                bool wantColor = false;
                for (const DrawBatch& b : I.Draws->Transparent) if (b.Graph && b.Graph->UsesSceneColor) { wantColor = true; break; }
                if (wantColor) scene.SeeThroughColor = I.CopySceneColor();
#endif
#ifndef __EMSCRIPTEN__
                const bool oit = (scene.OITOverride >= 0 ? scene.OITOverride == 1 : Post.OIT) && !I.Draws->Transparent.empty() && !wireframe;
#else
                const bool oit = false;                              // (the web build sorts: lit.frag has no OIT output there)
#endif
                if (oit) I.DrawOIT(scene, view, I.Draws->AreaLights ? *I.LitArea : *I.Lit, shadows, env);
                else scene.Render(view, I.Draws->AreaLights ? *I.LitArea : *I.Lit, *I.Draws, shadows, env, Scene::RenderPass::Transparent);
                scene.SeeThroughDepth = 0;
                scene.SeeThroughColor = 0;
            }
            I.Gpu.Mark("see-through");
            // Decals on glass: only those that ask, and only with see-through parts in view. The see-through parts' depth
            // (nearest, over the opaque depth) is drawn into a copy, and those decals are projected onto it where a
            // see-through surface is in front of the opaque scene.
            I.GlassDecals.clear();
            if (!I.Draws->Transparent.empty() && Mode != ViewMode::Solid && !wireframe)
                for (const Decal& d : I.DecalList) if (d.OnGlass) I.GlassDecals.push_back(d);
            if (!I.GlassDecals.empty()) {
                PROFILE_SCOPE("Decals on glass");
                const uint32_t w = I.HDR->GetWidth(), h = I.HDR->GetHeight();
                const uint32_t opaque = depth();
                const uint32_t glass = I.CopyDepthInto(I.GlassDepth, I.GlassDepthW, I.GlassDepthH, w, h);
                if (I.GlassFBTex != glass) {                       // (a new framebuffer when the copy is remade)
                    if (I.GlassFB) Gfx::DeleteFramebuffer(I.GlassFB);
                    I.GlassFB = Gfx::CreateFramebufferWith(0, glass);
                    I.GlassFBTex = glass;
                }
                Gfx::BindFramebuffer(I.GlassFB);
                Gfx::SetDepthTest(true);
                Gfx::SetDepthFunc(Gfx::Compare::Less);
                Gfx::SetDepthWrite(true);
                Gfx::SetBlend(-1, Gfx::BlendState{});
                scene.Render(view, *I.Prepass, *I.Draws, nullptr, nullptr, Scene::RenderPass::TransparentDepth);
                I.HDR->Bind();
                I.Decals->Render(I.GlassDecals, view, glass, w, h, *I.DecalShader, decalLight, opaque);
                I.Gpu.Mark("decals on glass");
            }
            if (VolFog.Enabled && rendered)                          // fog over the scene and the sky, under particles
                I.FogPass->Render(scene, view, *I.VolFogMarch, *I.VolFogComposite, *I.Draws, &I.Shadows, I.Env.get(), depth(),
                                 I.HDR->GetWidth(), I.HDR->GetHeight(), VolFog);
            I.Gpu.Mark("volumetric fog");
            scene.GatherParticles(view, I.ParticleDraws);               // particles last: over glass and sky
            {   // GPU emitters: simulated here (collisions read this frame's depth), drawn with the rest
                const uint32_t simDepth = GpuParticles::WantsDepth(scene) ? depth() : 0;
                // lit emitters: the same lights as the scene (sky, sun cascades, clouds, lamps and their atlas)
                auto lighting = [&](Shader& s) {
                    s.QuietMissing = true;
                    scene.SetLightingUniforms(view, s, *I.Draws, &I.Shadows, I.Env.get());
                };
                if (Secondary) I.GpuSim->AddDraws(scene, view, I.ParticleDraws);   // (simulated by the first view)
                else I.GpuSim->Update(scene, view, simDepth, I.HDR->GetWidth(), I.HDR->GetHeight(), I.ParticleDraws, lighting);
                bool litCpu = false;
                for (const ParticleDraw& d : I.ParticleDraws) litCpu = litCpu || (d.Lit > 0.0f && !d.GpuIndirect && !d.Empty());
                if (litCpu) lighting(*I.ParticleShader);
                else Scene::SetLightingSamplerUnits(*I.ParticleShader);
                if (I.ParticlePixel) {                                 // lit per pixel: the same lights, in the fragment shader
                    bool pixel = false;
                    for (const ParticleDraw& d : I.ParticleDraws) pixel = pixel || (d.PerPixel && !d.Empty());
                    if (pixel) lighting(*I.ParticlePixel);
                    else Scene::SetLightingSamplerUnits(*I.ParticlePixel);
                }
            }
            {   // soft particles read the opaque scene's depth (copied once a frame, shared with decals and fog)
                bool soft = false;
                for (const ParticleDraw& d : I.ParticleDraws) soft = soft || (d.Softness > 0.0f && !d.Empty());
#ifdef __EMSCRIPTEN__
                const bool motion = false;                             // no blend state per draw buffer to count on
#else
                const bool motion = taa;                               // fast sparks follow their own motion in TAA
#endif
                if (motion) I.HDR->SetVelocityWrites(true);
                I.Particles->Render(I.ParticleDraws, view, *I.ParticleShader, *I.RibbonShader, soft ? depth() : 0, motion, I.PrevViewProj,
                                    I.ParticlePixel.get());
                if (motion) I.HDR->SetVelocityWrites(false);
            }
            I.Gpu.Mark("particles");
            if (scene.Fog.Enabled && ShowFog && scene.Fog.Width > 0 && rendered)   // fog of war over everything but the sky
                I.DrawFog(scene.Fog, view, depth());
        }
        I.Gpu.Mark("fog of war");
        Framebuffer::Unbind();

        // Temporal resolve: this frame blended into the history (at the output size: it upscales too). Without TAA a
        // scaled frame is upscaled spatially. From here on everything runs at the output size; passes that read the
        // scene's depth, motion or IDs by pixel scale their reads by depthScale.
        uint32_t sceneColor = I.HDR->GetColorAttachment();
        const uint32_t renderW = width, renderH = height;
        if (taa) { PROFILE_SCOPE("TAA resolve"); sceneColor = I.ResolveTAA(view, curViewProj, I.OutW, I.OutH, 0.1f, ShowMotionVectors, jitterPx); }
        else if (scaled) { PROFILE_SCOPE("Upscale"); sceneColor = I.UpscaleSpatial(sceneColor, renderW, renderH, I.OutW, I.OutH); }
        width = I.OutW;
        height = I.OutH;
        const glm::vec2 depthScale((float)renderW / (float)width, (float)renderH / (float)height);
        I.DepthScale = depthScale;
        I.Gpu.Mark("TAA resolve");
        const glm::mat4 prevViewProj = I.PrevViewProj;
        I.PrevViewProj = curViewProj;

        // Depth of field and motion blur on the resolved HDR picture (before bloom, so blurred lights still glow)
        if (!Secondary) scene.CameraFxFocus = scene.CameraFx.FocusDistance;   // (the Game view's, when there are two)
        if (camFx) {
            PROFILE_SCOPE("Camera effects");
            CameraEffects::Frame f;
            f.Color = sceneColor;
            f.Depth = I.HDR->GetDepthAttachment();
            f.Velocity = writeVelocity ? I.HDR->GetVelocityAttachment() : 0;
            f.DepthScale = depthScale;
            f.Width = width;
            f.Height = height;
            f.InvViewProj = glm::inverse(view.GetViewProjection());
            f.CurViewProj = curViewProj;
            f.PrevViewProj = prevViewProj;
            f.Near = camera.GetNear();
            f.Far = camera.GetFar();
            f.Dt = std::max(scene.WindTime - scene.WindTimePrev, 0.0f);
            Scene::CameraEffectSettings fx = scene.CameraFx;
            if (ReduceMotion) fx.MotionBlur = false;     // accessibility
            sceneColor = I.CamFx->Apply(fx, f);
            if (!Secondary) scene.CameraFxFocus = I.CamFx->FocusNow();
            if (I.CamFx->RanDepthOfField()) RenderStats::DepthOfField = 1;
            if (I.CamFx->RanMotionBlur()) RenderStats::MotionBlur = 1;
            I.Gpu.Mark("camera effects");
        }

        // The outline mask is drawn without jitter (unlike the scene), so the outline itself doesn't wobble
        const bool outline = !I.Draws->Selected.empty();
        if (outline) { PROFILE_SCOPE("Selection mask"); I.DrawSelectionMask(scene, camera, selDepth, width, height); }   // (output size)
        I.Gpu.Mark("selection mask");
        PROFILE_SCOPE("Post (SSAO, bloom, tone map, FXAA)");
        // The editor views show the picture as it is: no bloom, exposure, tone curve or grading
        PostSettings post = Post;
        if (!rendered) {
            PostSettings plain;
            plain.ToneMap = 0;
            plain.AOEnabled = Post.AOEnabled && !wireframe;          // AO helps read shapes in solid views
            plain.AOStrength = Post.AOStrength;
            plain.AODebug = false;
            plain.BloomEnabled = false;
            plain.FXAA = Post.FXAA;
            post = plain;
        }
        if (taa && ShowMotionVectors) {          // the debug view as written: no exposure, bloom, AO or grading
            PostSettings plain;
            plain.ToneMap = 0;
            plain.Gamma = false;
            plain.AOEnabled = false;
            plain.BloomEnabled = false;
            post = plain;
        }

        // 3) Screen-space effects
        // (AO is already in the scene colour, applied after the opaque passes; the tone map only shows the AO buffer
        // itself for Viewport > Debug > Ambient Occlusion Only)
        uint32_t aoTex = 0, bloomTex = 0;
        if (aoDebug) aoTex = I.AO->GetOutput();
        else post.AOEnabled = false;
        if (post.BloomEnabled) {
            I.Glow->Resize(width, height);
            I.Glow->Compute(sceneColor, *I.BloomDown, *I.BloomUp);
            bloomTex = I.Glow->GetOutput();
            I.Gpu.Mark("bloom");
        }

        // 4) AO + bloom + exposure + tone map + gamma into an 8-bit texture, then FXAA (when TAA is off)
        // (chromatic aberration in the tone map, sharpening after it: lens and finish, so the Rendered view only)
        const bool lens = rendered && !(taa && ShowMotionVectors);
        post.Chromatic = lens ? scene.CameraFx.ChromaticAberration : 0.0f;
        post.Sharpen = lens ? scene.CameraFx.Sharpen : 0.0f;
        if (scaled && lens) post.Sharpen = std::max(post.Sharpen, UpscaleSharpen);   // the upscaled picture, a little crisper
        if (ReduceMotion) { post.Chromatic = 0.0f; post.Grain = 0.0f; }
        post.ColorVision = ColorVision;
        post.ColorVisionStrength = ColorVisionStrength;
        post.ColorVisionSimulate = ColorVisionSimulate;
        I.Final->Resize(width, height);
        I.Final->Apply(sceneColor, aoTex, bloomTex, *I.Post, post);
        I.Final->ApplyFinal(*I.FXAA, *I.Sharpen, post.FXAA && !taa, post.Sharpen);
        if (lens) {                                   // the project's post shaders, then a capture if asked for (Scene::PostShaders)
            I.UserPost->Apply(*I.Final, scene.PostShaders, scene.CaptureRequest, width, height);
            if (!Secondary) scene.CaptureDone = scene.CaptureRequest;
        }
        I.Gpu.Mark("tone map, grading, FXAA, sharpen");

        // 5) The editor's grid and the selection outline over the finished picture (exact colours: after the tone map
        // and grading; the outline goes on top of the grid)
        if (ShowGrid) { I.DrawGrid(I.Final->GetOutputFramebuffer(), width, height, camera); I.Gpu.Mark("grid"); }
        if (outline) I.DrawOutline(I.Final->GetOutputFramebuffer(), width, height, OutlineColor, OutlineWidth);
        I.Gpu.Mark("outline");
        I.EndTimer();
    }

    void SceneRenderer::ResetTemporalHistory() {
        if (m_Impl->Occlusion) m_Impl->Occlusion->Reset();   // a camera cut: last frame's depth says nothing
        m_Impl->Clouds->ResetHistory();
        m_Impl->CamFx->ResetFocus();
        m_Impl->HistoryValid = false;
        m_Impl->HasPrevViewProj = false;     // and no camera motion is read into the first frame
    }

    uint32_t SceneRenderer::GetOutput() const { return m_Impl->Final->GetOutput(); }
    float SceneRenderer::CurrentRenderScale() const { return m_Impl->Scale; }
    float SceneRenderer::GpuFrameMs() const { return m_Impl->GpuMs; }
    uint32_t SceneRenderer::GetRenderWidth() const { return m_Impl->HDR->GetWidth(); }
    uint32_t SceneRenderer::GetRenderHeight() const { return m_Impl->HDR->GetHeight(); }
    uint32_t SceneRenderer::GetWidth() const { return m_Impl->OutW; }
    uint32_t SceneRenderer::GetHeight() const { return m_Impl->OutH; }
    Framebuffer& SceneRenderer::GetFramebuffer() { return *m_Impl->HDR; }
    ShadowSettings& SceneRenderer::Shadows() { return m_Impl->Shadows.Settings; }
    const ShadowContext& SceneRenderer::ShadowState() const { return m_Impl->Shadows; }
    uint32_t SceneRenderer::ShadowAtlasView() const { return m_Impl->Atlas ? m_Impl->Atlas->DebugView() : 0; }
    SSAO& SceneRenderer::GetSSAO() { return *m_Impl->AO; }
    Bloom& SceneRenderer::GetBloom() { return *m_Impl->Glow; }
    Environment& SceneRenderer::GetEnvironment() { return *m_Impl->Env; }
    void SceneRenderer::SetGeometryNamer(std::function<std::string(const std::shared_ptr<Renderable>&)> namer) { m_Impl->GeometryNamer = std::move(namer); }

    // Starts a bake the scene asked for, follows a running one and, when it is done, saves it and puts it to use
    void SceneRenderer::Impl::UpdateLightmapBake(Scene& scene) {
        auto& st = scene.LightmapBake;
        auto& Baker = Bake->Baker;
        int& BakeRequestSeen = Bake->RequestSeen;
        int& BakeCancelSeen = Bake->CancelSeen;
        Scene*& BakeScene = Bake->S;
        std::string& BakeOut = Bake->Out;
        if (st.Cancel != BakeCancelSeen) {
            BakeCancelSeen = st.Cancel;
            if (Baker && BakeScene == &scene) Baker->Cancel();
        }
        if (st.Request != BakeRequestSeen) {
            BakeRequestSeen = st.Request;
            st.Error.clear();
            if (Baker && Baker->Running()) { Baker->Cancel(); std::string e; Baker->Finish(&e); }
            Baker = std::make_unique<LightmapBaker>();
            BakeScene = &scene;
            BakeOut = st.Out.empty() ? std::string("Lightmaps/scene.lightmap") : st.Out;
            if (!GeometryNamer) st.Error = "this renderer can't name geometry (SetGeometryNamer)";
            else if (!Baker->Start(scene, Env.get(), GeometryNamer, &st.Error)) {}
            if (!st.Error.empty()) {
                ENGINE_WARN("Lightmaps: {}", st.Error);
                Baker.reset();
                st.Running = false;
                st.Finished++;
                return;
            }
            st.Running = true;
            st.Progress = 0.0f;
        }
        if (!Baker || BakeScene != &scene) return;
        st.Progress = Baker->Progress();
        if (!Baker->Done()) return;
        std::string err;
        auto set = Baker->Finish(&err);
        const LightmapBakeStats stats = Baker->Stats();
        Baker.reset();
        st.Running = false;
        st.Progress = 1.0f;
        if (set) {
            std::error_code ec;
            const std::filesystem::path full = std::filesystem::path(AssetDir) / BakeOut;
            std::filesystem::create_directories(full.parent_path(), ec);
            if (!set->Save(full.string(), &err)) set.reset();
        }
        if (!set) {
            st.Error = err;
            ENGINE_WARN("Lightmaps: {}", err);
        } else {
            scene.Lightmap.File = BakeOut;
            scene.Lightmaps = set;
            scene.LightmapsLoaded = BakeOut;
            scene.LightmapError.clear();
            scene.MarkStaticDirty();                 // (in Play: lightmapped parts leave the merged batches)
            st.Seconds = stats.PrepareSeconds + stats.TraceSeconds;
            st.Texels = stats.Texels;
            st.Objects = stats.Receivers;
            st.Pages = stats.Pages;
            char buf[256];
            snprintf(buf, sizeof buf, "%d objects, %zu texels on %d page(s) in %.1f s", stats.Receivers, stats.Texels, stats.Pages, st.Seconds);
            st.Status = buf;
            ENGINE_INFO("Lightmaps: saved {} ({})", BakeOut, st.Status);
        }
        st.Finished++;
    }

    void SceneRenderer::ReloadShaders() {
        Impl& I = *m_Impl;
        for (auto* s : { I.Lit.get(), I.LitArea.get(), I.FoliageArea.get(), I.PointDepth.get(), I.SunDepth.get(), I.Post.get(), I.SSAOShader.get(),
                         I.SSAOBlur.get(), I.AOApply.get(), I.BloomDown.get(), I.BloomUp.get(), I.FXAA.get(), I.ParticleShader.get(), I.ParticlePixel.get(), I.ParticleShadow.get(), I.RibbonShader.get(), I.DecalShader.get(), I.FogShader.get(), I.FoliageShader.get(), I.VolFogMarch.get(), I.VolFogComposite.get(),
                         I.Wire.get(), I.SelectMask.get(), I.Outline.get(), I.Grid.get(), I.TAAResolve.get(), I.Upscale.get(), I.Prepass.get(), I.FoliagePrepass.get() })
            if (s) s->Reload();
        I.Env->ReloadSkyShader();
        SGProgram::ReloadAll();                // shader graph programs are made again from the new files on first use
        LightClusters::ReloadShader();
        I.Probes->ReloadShaders();
        I.Volumes->ReloadShaders();
        if (I.Occlusion) I.Occlusion->Reload();
        if (I.Still) I.Still->Reload();
        I.GpuSim->Reload();
        I.Clouds->Reload();
        I.CamFx->Reload();
        I.Sharpen->Reload();
        I.UserPost->Reload();
    }

    void SceneRenderer::RequestEnvironment(const std::string& hdrFile) {
        m_Impl->EnvRequested = hdrFile;
        m_Impl->EnvPending = true;
    }

    std::string SceneRenderer::CurrentEnvironment() const {
        if (m_Impl->EnvPending) return m_Impl->EnvRequested;
        return m_Impl->Env->Name == "Procedural sky" ? "" : m_Impl->Env->Name;
    }

    std::vector<std::string> SceneRenderer::ListEnvironments() const {
        std::vector<std::string> files;
        std::error_code ec;
        for (const auto& f : std::filesystem::directory_iterator(std::filesystem::path(m_Impl->AssetDir) / "Environments", ec))
            if (f.path().extension() == ".hdr") files.push_back(f.path().filename().string());
        std::sort(files.begin(), files.end());
        return files;
    }

    void SceneRenderer::ApplySettings(const SceneSettings& s) {
        Impl& I = *m_Impl;
        if (s.EnvironmentMap != CurrentEnvironment()) {
            const auto files = ListEnvironments();
            if (s.EnvironmentMap.empty() || std::find(files.begin(), files.end(), s.EnvironmentMap) != files.end())
                RequestEnvironment(s.EnvironmentMap);
            else
                ENGINE_WARN("Scene uses environment '{}', which is not in Assets/Environments", s.EnvironmentMap);
        }
        I.Env->Show = s.ShowSky;
        I.Env->Blur = s.SkyBlur;
        I.Env->RotationDegrees = s.SkyRotation;
        const bool aoDebug = Post.AODebug;       // a debug view (Viewport > Debug), not part of the level: kept
        Post = s.Post;
        Post.AODebug = aoDebug;
        I.Shadows.Settings = s.Shadows;
        I.AO->Radius = s.AORadius;
        I.AO->Bias = s.AOBias;
        I.AO->Samples = s.AOSamples;
        I.Glow->Threshold = s.BloomThreshold;
        I.Glow->Knee = s.BloomKnee;
        I.Glow->Radius = s.BloomRadius;
        I.Glow->MaxBrightness = s.BloomMaxBrightness;
        VolFog = s.VolumetricFog;
    }

    void SceneRenderer::GatherSettings(SceneSettings& s) const {
        const Impl& I = *m_Impl;
        s.EnvironmentMap = CurrentEnvironment();
        s.ShowSky = I.Env->Show;
        s.SkyBlur = I.Env->Blur;
        s.SkyRotation = I.Env->RotationDegrees;
        s.Post = Post;
        s.Post.AODebug = false;                  // a debug view, not part of the level
        s.Shadows.CascadeDebug = false;          // likewise
        s.Shadows = I.Shadows.Settings;
        s.AORadius = I.AO->Radius;
        s.AOBias = I.AO->Bias;
        s.AOSamples = I.AO->Samples;
        s.BloomThreshold = I.Glow->Threshold;
        s.BloomKnee = I.Glow->Knee;
        s.BloomRadius = I.Glow->Radius;
        s.BloomMaxBrightness = I.Glow->MaxBrightness;
        s.VolumetricFog = VolFog;
    }

} // namespace Engine
