#include "Renderer/Impostor.h"
#include "Renderer/Renderable.h"
#include "Renderer/Material.h"
#include "Renderer/Texture.h"
#include "Renderer/Shader.h"
#include "Renderer/Mesh.h"
#include "Renderer/ShaderGraph.h"
#include "Core/Log.h"
#include "Renderer/DiskCache.h"

#include "RHI/Gfx.h"
#include <glad/glad.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <map>

namespace Engine {

    namespace {
        std::string g_ShaderDir;
        int g_Baked = 0;
        std::string g_CacheDir;                      // Library/ImpostorCache ("" = off)
        int g_CacheLoads = 0;
        constexpr uint32_t kImpostorCacheVersion = 2;   // bump when the bake changes

        struct Key {
            const Renderable* Geometry;
            uint64_t Look;                           // every submesh's material pointer + what of it the bake uses
            bool operator<(const Key& o) const { return Geometry != o.Geometry ? Geometry < o.Geometry : Look < o.Look; }
        };
        // A bake under way: drawn and read back on the GL thread, its empty texels filled on a worker thread (the web:
        // at once), its textures made back on the GL thread when that is done
        struct Job {
            std::shared_ptr<ImpostorAtlas> Atlas;
            std::vector<uint8_t> Albedo, Normal;
            std::string CacheFile;                   // where to write it (the worker does, before filling); "" = don't
            bool FromCache = false;
            bool Covered = false;
            float DrawMs = 0.0f, FillMs = 0.0f;
            std::future<void> Fill;
        };
        struct Entry {
            std::weak_ptr<Renderable> Geometry;
            std::shared_ptr<ImpostorAtlas> Atlas;
            std::shared_ptr<Job> Pending;
            bool Failed = false;
        };
        uint64_t g_Frame = 1, g_StartedFrame = 0;     // one bake starts a frame
        std::map<Key, Entry>& Cache() { static std::map<Key, Entry> c; return c; }

        uint64_t LookHash(const Material* m) {
            if (!m) return 0;
            uint64_t h = (uint64_t)(uintptr_t)m;
            auto mix = [&](uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); };
            auto f = [](float x) { uint32_t u; std::memcpy(&u, &x, 4); return (uint64_t)u; };
            mix(f(m->Color.r)); mix(f(m->Color.g)); mix(f(m->Color.b)); mix(f(m->Roughness));
            mix((uint64_t)(uintptr_t)m->Albedo.get()); mix((uint64_t)m->Mode); mix(f(m->AlphaCutoff));
            return h;
        }
    }

    // ---------------------------------------------------------------- the GLSL
    // hemi-octahedral directions over the upper hemisphere: f (0..1 squared) <-> a unit vector with y >= 0
    static const char* kOct = R"(
vec3 ImpOctDecode(vec2 f) {
    f = f * 2.0 - 1.0;
    vec3 n = vec3((f.x + f.y) * 0.5, 0.0, (f.x - f.y) * 0.5);
    n.y = 1.0 - abs(n.x) - abs(n.z);
    return normalize(n);
}
vec2 ImpOctEncode(vec3 d) {
    d.y = max(d.y, 0.0);
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-6);
    return vec2(d.x + d.z, d.x - d.z) * 0.5 + 0.5;
}
)";

    const std::string& Impostors::VertexCode() {
        static const std::string code = ShaderGraphCommonCode() + R"(
#define MDB_IMPOSTOR 1
uniform float u_ImpFrames;      // views per side
uniform vec4 u_ImpBounds;       // the bounding sphere in the geometry's space: centre, radius
vec3 GraphVertexOffset(SGIn IN) { return vec3(0.0); }
)" + kOct + R"(
// The card: corner (-1..1) of the frame nearest the viewer of vp (a camera or a light), in the world; its normal and
// atlas texture coordinate
void ImpostorPlace(mat4 model, mat3 normalMat, vec2 corner, mat4 vp, out vec4 world, out vec3 normalWorld, out vec2 uv) {
    vec3 c = (model * vec4(u_ImpBounds.xyz, 1.0)).xyz;
    vec4 h = inverse(vp) * vec4(0.0, 0.0, 1.0, 0.0);             // the viewer: a point (perspective) or a direction (w = 0)
    vec3 toView = abs(h.w) > 1e-7 ? h.xyz / h.w - c : -h.xyz;
    vec3 d = normalize(transpose(mat3(model)) * toView);          // in the geometry's space
    float n = max(u_ImpFrames, 2.0);
    vec2 cell = clamp(floor(ImpOctEncode(d) * (n - 1.0) + 0.5), 0.0, n - 1.0);
    vec3 fd = ImpOctDecode(cell / (n - 1.0));
    vec3 up0 = abs(fd.y) > 0.999 ? vec3(0.0, 0.0, -1.0) : vec3(0.0, 1.0, 0.0);
    vec3 right = normalize(cross(up0, fd));
    vec3 up = cross(fd, right);
    vec3 local = u_ImpBounds.xyz + (right * corner.x + up * corner.y) * u_ImpBounds.w;
    world = model * vec4(local, 1.0);
    normalWorld = normalMat * fd;
    uv = (cell + corner * 0.5 + 0.5) / n;
}
)";
        return code;
    }

    const std::string& Impostors::SurfaceCode() {
        static const std::string code = ShaderGraphCommonCode() + R"(
layout(binding = 22) uniform sampler2D u_ImpAlbedo;
layout(binding = 23) uniform sampler2D u_ImpNormal;
SGOut GraphSurface(SGIn IN) {
    SGOut o;
    vec4 a = texture(u_ImpAlbedo, IN.UV);
    vec4 nr = texture(u_ImpNormal, IN.UV);
    o.BaseColor = a.rgb;
    o.Alpha = a.a;
    o.Metallic = 0.0;
    o.Roughness = nr.a;
    o.Specular = 0.5;
    o.Normal = normalize(nr.xyz * 2.0 - 1.0);
    o.HasNormal = true;
    o.WorldNormal = vec3(0.0, 1.0, 0.0);
    o.HasWorldNormal = false;
    o.Emission = vec3(0.0);
    return o;
}
)";
        return code;
    }

    glm::vec3 Impostors::FrameDirection(int x, int y, int frames) {
        glm::vec2 f = glm::vec2((float)x, (float)y) / (float)std::max(frames - 1, 1) * 2.0f - 1.0f;
        glm::vec3 n((f.x + f.y) * 0.5f, 0.0f, (f.x - f.y) * 0.5f);
        n.y = 1.0f - std::abs(n.x) - std::abs(n.z);
        return glm::normalize(n);
    }

    void Impostors::SetShaderDir(const std::string& dir) { g_ShaderDir = dir; }
    void Impostors::SetCacheDir(const std::string& dir) { g_CacheDir = dir; }
    int Impostors::CacheLoads() { return g_CacheLoads; }
    size_t Impostors::Count() { return Cache().size(); }
    int Impostors::Baked() { return g_Baked; }
    void Impostors::Clear() {
        for (auto& [k, e] : Cache()) if (e.Pending && e.Pending->Fill.valid()) e.Pending->Fill.wait();
        Cache().clear();
    }
    void Impostors::NewFrame() { g_Frame++; }
    bool Impostors::Baking() {
        for (auto& [k, e] : Cache()) if (e.Pending) return true;
        return false;
    }

    const std::shared_ptr<Renderable>& Impostors::Quad() {
        static std::shared_ptr<Renderable> quad;
        if (!quad) {
            std::vector<Vertex> v(4);
            const glm::vec2 c[4] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
            for (int i = 0; i < 4; i++) {
                v[i].Position = glm::vec3(c[i], 0.0f);
                v[i].Normal = glm::vec3(0, 0, 1);
                v[i].TexCoord = c[i] * 0.5f + 0.5f;
            }
            quad = std::make_shared<Mesh>(v, std::vector<uint32_t>{ 0, 1, 2, 0, 2, 3 });
        }
        return quad;
    }

    // ---------------------------------------------------------------- the bake
    namespace {
        // Empty texels take the mean colour of their filled neighbours, ring by ring, so mipmaps and filtering at the
        // cut-out's edge don't bring in black (alpha stays 0)
        void Dilate(std::vector<uint8_t>& px, int w, int h, int rings, int cell) {
            // Grown outwards ring by ring from the covered texels' edge: each texel is visited once (a pass over the
            // whole image per ring took seconds in a Debug build)
            std::vector<uint8_t> filled((size_t)w * h);
            for (size_t i = 0; i < filled.size(); i++) filled[i] = px[i * 4 + 3] > 0;
            std::vector<int> front, next;
            auto empty = [&](int x, int y) { return x >= 0 && y >= 0 && x < w && y < h && !filled[(size_t)y * w + x]; };
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                if (!filled[(size_t)y * w + x]) continue;
                if (empty(x - 1, y) || empty(x + 1, y) || empty(x, y - 1) || empty(x, y + 1)) front.push_back(y * w + x);
            }
            std::vector<uint8_t> queued((size_t)w * h);
            for (int r = 0; r < rings && !front.empty(); r++) {
                next.clear();
                for (int i : front)                        // empty neighbours of the front
                    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                        const int x = i % w + dx, y = i / w + dy;
                        if (empty(x, y) && !queued[(size_t)y * w + x]) { queued[(size_t)y * w + x] = 1; next.push_back(y * w + x); }
                    }
                for (int i : next) {                       // each: the mean of its filled neighbours
                    const int cx = i % w, cy = i / w;
                    int sum[3] = { 0, 0, 0 }, n = 0;
                    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                        const int x = cx + dx, y = cy + dy;
                        if (x < 0 || y < 0 || x >= w || y >= h || !filled[(size_t)y * w + x]) continue;
                        const uint8_t* q = &px[((size_t)y * w + x) * 4];
                        sum[0] += q[0]; sum[1] += q[1]; sum[2] += q[2]; n++;
                    }
                    for (int k = 0; k < 3; k++) px[(size_t)i * 4 + k] = (uint8_t)(sum[k] / std::max(n, 1));
                }
                for (int i : next) filled[i] = 1;
                front.swap(next);
            }
            // The rest of each frame: its covered texels' mean colour (what the smallest mips blend towards anyway)
            for (int fy = 0; fy < h / cell; fy++) for (int fx = 0; fx < w / cell; fx++) {
                uint64_t sum[3] = { 0, 0, 0 }, n = 0;
                for (int y = fy * cell; y < (fy + 1) * cell; y++) for (int x = fx * cell; x < (fx + 1) * cell; x++)
                    if (px[((size_t)y * w + x) * 4 + 3]) { const uint8_t* q = &px[((size_t)y * w + x) * 4]; sum[0] += q[0]; sum[1] += q[1]; sum[2] += q[2]; n++; }
                if (!n) continue;
                for (int y = fy * cell; y < (fy + 1) * cell; y++) for (int x = fx * cell; x < (fx + 1) * cell; x++)
                    if (!filled[(size_t)y * w + x]) for (int k = 0; k < 3; k++) px[((size_t)y * w + x) * 4 + k] = (uint8_t)(sum[k] / n);
            }
        }

        void StartFill(const std::shared_ptr<Job>& job);

        std::shared_ptr<Job> Bake(Renderable& geometry, const std::vector<const Material*>& materials, const std::string& cacheFile) {
            if (g_ShaderDir.empty()) return nullptr;
            static std::unique_ptr<Shader> shader;
            static bool tried = false;
            if (!tried) {
                tried = true;
                shader = std::make_unique<Shader>(g_ShaderDir + "impostor_bake.vert", g_ShaderDir + "impostor_bake.frag");
                if (!shader->Valid()) { ENGINE_ERROR("Impostors: the bake shader didn't compile"); shader.reset(); }
            }
            if (!shader) return nullptr;
            const auto t0 = std::chrono::steady_clock::now();

            auto atlas = std::make_shared<ImpostorAtlas>();
            glm::vec3 mn, mx;
            geometry.GetLocalBounds(mn, mx);
            if (!(glm::all(glm::lessThanEqual(mn, mx)))) return nullptr;
            atlas->Center = (mn + mx) * 0.5f;
            atlas->Radius = std::max(glm::length(mx - mn) * 0.5f, 1e-3f);
            const int N = atlas->Frames, S = atlas->FrameSize, W = N * S;

            // GL state to put back (Vulkan: the program and viewport; the passes after set the rest themselves)
            const bool vk = Gfx::IsVulkan();
            GLint prevFb = 0, prevProgram = 0, prevViewport[4] = {};
            GLuint tex[2] = {}, depthRb = 0, fb = 0;
            GLboolean depth = GL_TRUE, cull = GL_TRUE, blend = GL_FALSE, scissor = GL_FALSE, depthMask = GL_TRUE;
            if (vk) {
                prevProgram = (GLint)Gfx::CurrentProgram();
                Gfx::GetViewport(prevViewport);
                tex[0] = Gfx::CreateRenderTexture(Gfx::Format::RGBA8, W, W, false);
                tex[1] = Gfx::CreateRenderTexture(Gfx::Format::RGBA8, W, W, false);
                Gfx::TextureDesc dd;
                dd.Fmt = Gfx::Format::Depth32F;
                dd.Width = dd.Height = (uint32_t)W;
                depthRb = Gfx::CreateTexture(dd);
                fb = Gfx::CreateFramebufferWith(tex[0], depthRb);
                Gfx::FramebufferTexture(fb, 1, tex[1]);
                Gfx::FramebufferDrawBuffers(fb, 3);
                Gfx::BindFramebuffer(fb);
                Gfx::Scissor(false);
                Gfx::SetBlend(-1, Gfx::BlendState{});
                Gfx::Viewport(0, 0, W, W);
                Gfx::ClearColor(0, glm::vec4(0.0f));
                Gfx::ClearColor(1, glm::vec4(0.5f, 0.5f, 1.0f, 0.0f));
                Gfx::SetDepthWrite(true);
                Gfx::ClearDepth(1.0f);
                Gfx::SetDepthTest(true);
                Gfx::SetDepthFunc(Gfx::Compare::Less);
                Gfx::SetCull(Gfx::Cull::None);           // cards are thin, both faces show
            }
            if (!vk) {
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFb);
            glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
            glGetIntegerv(GL_VIEWPORT, prevViewport);
            depth = glIsEnabled(GL_DEPTH_TEST); cull = glIsEnabled(GL_CULL_FACE); blend = glIsEnabled(GL_BLEND);
            scissor = glIsEnabled(GL_SCISSOR_TEST);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);

            glCreateTextures(GL_TEXTURE_2D, 2, tex);
            glTextureStorage2D(tex[0], 1, GL_RGBA8, W, W);
            glTextureStorage2D(tex[1], 1, GL_RGBA8, W, W);
            glCreateTextures(GL_TEXTURE_2D, 1, &depthRb);
            glTextureStorage2D(depthRb, 1, GL_DEPTH_COMPONENT24, W, W);
            glCreateFramebuffers(1, &fb);
            glNamedFramebufferTexture(fb, GL_COLOR_ATTACHMENT0, tex[0], 0);
            glNamedFramebufferTexture(fb, GL_COLOR_ATTACHMENT1, tex[1], 0);
            glNamedFramebufferTexture(fb, GL_DEPTH_ATTACHMENT, depthRb, 0);
            const GLenum bufs[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
            glNamedFramebufferDrawBuffers(fb, 2, bufs);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
            glViewport(0, 0, W, W);
            const float clearA[4] = { 0, 0, 0, 0 }, clearN[4] = { 0.5f, 0.5f, 1.0f, 0.0f };
            glClearNamedFramebufferfv(fb, GL_COLOR, 0, clearA);
            glClearNamedFramebufferfv(fb, GL_COLOR, 1, clearN);
            const float one = 1.0f;
            glDepthMask(GL_TRUE);
            glClearNamedFramebufferfv(fb, GL_DEPTH, 0, &one);
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(GL_LESS);
            glDisable(GL_CULL_FACE);                     // cards are thin, both faces show
            }

            shader->Bind();
            const uint32_t parts = std::max(geometry.SubmeshCount(), 1u);
            const float r = atlas->Radius;
            for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
                const glm::vec3 fd = Impostors::FrameDirection(x, y, N);
                const glm::vec3 up0 = std::abs(fd.y) > 0.999f ? glm::vec3(0, 0, -1) : glm::vec3(0, 1, 0);
                const glm::vec3 right = glm::normalize(glm::cross(up0, fd));
                const glm::vec3 up = glm::cross(fd, right);
                const glm::mat4 view = glm::lookAt(atlas->Center + fd * (2.0f * r), atlas->Center, up);
                const glm::mat4 proj = glm::ortho(-r, r, -r, r, 0.01f * r, 4.0f * r);
                Gfx::Viewport(x * S, y * S, S, S);
                shader->SetMat4("u_ViewProjection", proj * view);
                shader->SetVec3("u_Right", right);
                shader->SetVec3("u_Up", up);
                shader->SetVec3("u_Forward", fd);
                for (uint32_t i = 0; i < parts; i++) {
                    const Material* m = i < materials.size() && materials[i] ? materials[i] : geometry.GetSubmeshMaterial(i);
                    glm::vec3 color(1.0f);
                    float rough = 0.8f, cutoff = -1.0f;
                    bool tex = false;
                    if (m) {
                        color = glm::pow(glm::max(m->Color, glm::vec3(0.0f)), glm::vec3(2.2f));
                        rough = m->Roughness;
                        if (m->Albedo) { m->Albedo->Bind(0); tex = true; }
                        if (m->Mode != AlphaMode::Opaque) cutoff = m->Mode == AlphaMode::Cutout ? m->AlphaCutoff : 0.5f;
                    }
                    shader->SetInt("u_Albedo", 0);
                    shader->SetInt("u_HasAlbedo", tex ? 1 : 0);
                    shader->SetVec3("u_Color", color);
                    shader->SetFloat("u_Roughness", std::clamp(rough, 0.04f, 1.0f));
                    shader->SetFloat("u_Cutoff", cutoff);
                    if (geometry.SubmeshCount() > 1) geometry.DrawSubmesh(i);
                    else geometry.Draw();
                }
            }

            // read back, fill the empty texels' colour, make the textures
            std::vector<uint8_t> albedo((size_t)W * W * 4), normal((size_t)W * W * 4);
            if (vk) {
                Gfx::ReadTexture(tex[0], 0, 0, 0, 0, W, W, Gfx::Format::RGBA8, albedo.data(), albedo.size());
                Gfx::ReadTexture(tex[1], 0, 0, 0, 0, W, W, Gfx::Format::RGBA8, normal.data(), normal.size());
                Gfx::BindFramebuffer(0);
                Gfx::DeleteFramebuffer(fb);
                Gfx::DeleteTexture(tex[0]);
                Gfx::DeleteTexture(tex[1]);
                Gfx::DeleteTexture(depthRb);
                Gfx::UseProgram((uint32_t)prevProgram);
                Gfx::Viewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
                Gfx::SetDepthTest(true);
                Gfx::SetCull(Gfx::Cull::Back);
            } else {
            // glReadPixels, not glGetTextureImage: the web build has only the former
            GLint prevRead = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glReadPixels(0, 0, W, W, GL_RGBA, GL_UNSIGNED_BYTE, albedo.data());
            glReadBuffer(GL_COLOR_ATTACHMENT1);
            glReadPixels(0, 0, W, W, GL_RGBA, GL_UNSIGNED_BYTE, normal.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevRead);
            glDeleteFramebuffers(1, &fb);
            glDeleteTextures(2, tex);
            glDeleteTextures(1, &depthRb);

            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevFb);
            glUseProgram((GLuint)prevProgram);
            glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
            if (depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
            if (cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
            if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
            if (scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
            glDepthMask(depthMask);
            }

            auto job = std::make_shared<Job>();
            job->Atlas = atlas;
            job->Albedo = std::move(albedo);
            job->Normal = std::move(normal);
            job->DrawMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
            job->CacheFile = cacheFile;
            StartFill(job);
            return job;
        }

        // Run-length coded texels (runs of one RGBA value: the empty texels round a cut-out are most of an atlas)
        void PutRuns(std::vector<uint8_t>& out, const std::vector<uint8_t>& px) {
            const uint32_t* t = (const uint32_t*)px.data();
            const size_t n = px.size() / 4;
            const size_t countAt = out.size();
            DiskCache::Put(out, (uint32_t)0);
            uint32_t runs = 0;
            for (size_t i = 0; i < n;) {
                size_t j = i + 1;
                while (j < n && t[j] == t[i] && j - i < 0xFFFFFFFFu) j++;
                DiskCache::Put(out, (uint32_t)(j - i));
                DiskCache::Put(out, t[i]);
                runs++;
                i = j;
            }
            std::memcpy(out.data() + countAt, &runs, 4);
        }
        bool GetRuns(DiskCache::Reader& r, std::vector<uint8_t>& px) {
            uint32_t* t = (uint32_t*)px.data();
            const size_t n = px.size() / 4;
            const uint32_t runs = r.Get<uint32_t>();
            size_t at = 0;
            for (uint32_t k = 0; k < runs && r.Ok; k++) {
                const uint32_t len = r.Get<uint32_t>(), v = r.Get<uint32_t>();
                if (!r.Ok || at + len > n) return false;
                std::fill(t + at, t + at + len, v);
                at += len;
            }
            return r.Ok && at == n;
        }

        // Empty texels filled on a worker (the web: at once); a fresh bake is written to the cache first, as drawn
        void StartFill(const std::shared_ptr<Job>& job) {
            Job* j = job.get();
            const int S = job->Atlas->FrameSize, W = job->Atlas->Frames * S;
            auto fill = [j, W, S]() {
                const auto t1 = std::chrono::steady_clock::now();
                std::vector<uint8_t>& albedo = j->Albedo;
                std::vector<uint8_t>& normal = j->Normal;
                for (size_t i = 3; i < albedo.size() && !j->Covered; i += 4) j->Covered = albedo[i] > 0;
                if (!j->Covered || j->FromCache) return;   // (a cached atlas was saved filled)
                // the normal atlas holds roughness in alpha: fill its empty texels by the albedo's coverage, then put it back
                std::vector<uint8_t> rough((size_t)W * W);
                for (size_t i = 0; i < rough.size(); i++) { rough[i] = normal[i * 4 + 3]; normal[i * 4 + 3] = albedo[i * 4 + 3]; }
                Dilate(normal, W, W, 6, S);
                for (size_t i = 0; i < rough.size(); i++) normal[i * 4 + 3] = albedo[i * 4 + 3] ? rough[i] : 204;
                Dilate(albedo, W, W, 6, S);
                j->FillMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t1).count();
                if (!j->CacheFile.empty() && !j->FromCache) {
                    std::vector<uint8_t> out;
                    DiskCache::PutBytes(out, "MDBIMP02", 8);
                    DiskCache::Put(out, (int32_t)j->Atlas->Frames);
                    DiskCache::Put(out, (int32_t)j->Atlas->FrameSize);
                    DiskCache::Put(out, j->Atlas->Center);
                    DiskCache::Put(out, j->Atlas->Radius);
                    PutRuns(out, albedo);
                    PutRuns(out, normal);
                    DiskCache::Write(j->CacheFile, out, 128);
                }
            };
#ifdef __EMSCRIPTEN__
            fill();                                      // no threads on the web
            std::promise<void> done; done.set_value(); job->Fill = done.get_future();
#else
            job->Fill = std::async(std::launch::async, fill);
#endif
        }

        // A bake saved before (Library/ImpostorCache): the atlas as drawn, filled again on the worker
        std::shared_ptr<Job> LoadCached(const std::string& file) {
            std::vector<uint8_t> data;
            if (file.empty() || !DiskCache::Read(file, data)) return nullptr;
            DiskCache::Reader r{ data };
            char magic[8] = {};
            if (!r.GetBytes(magic, 8) || std::memcmp(magic, "MDBIMP02", 8) != 0) return nullptr;
            auto atlas = std::make_shared<ImpostorAtlas>();
            atlas->Frames = r.Get<int32_t>();
            atlas->FrameSize = r.Get<int32_t>();
            atlas->Center = r.Get<glm::vec3>();
            atlas->Radius = r.Get<float>();
            if (!r.Ok || atlas->Frames < 2 || atlas->Frames > 32 || atlas->FrameSize < 8 || atlas->FrameSize > 1024) return nullptr;
            const size_t W = (size_t)atlas->Frames * atlas->FrameSize;
            auto job = std::make_shared<Job>();
            job->Atlas = atlas;
            job->Albedo.resize(W * W * 4);
            job->Normal.resize(W * W * 4);
            if (!GetRuns(r, job->Albedo) || !GetRuns(r, job->Normal)) return nullptr;
            job->FromCache = true;
            atlas->FromCache = true;
            StartFill(job);
            return job;
        }

        // A key of the geometry and how its parts look that holds across runs (0: can't be had: not cached)
        uint64_t DiskKey(const Renderable& geometry, const std::vector<const Material*>& materials) {
            uint64_t h = geometry.CacheKey();
            if (!h) return 0;
            h = DiskCache::Mix(h, (uint64_t)kImpostorCacheVersion);
            const uint32_t parts = std::max(geometry.SubmeshCount(), 1u);
            for (uint32_t i = 0; i < parts; i++) {
                const Material* m = i < materials.size() && materials[i] ? materials[i] : geometry.GetSubmeshMaterial(i);
                if (!m) { h = DiskCache::Mix(h, (uint64_t)0); continue; }
                h = DiskCache::Mix(h, m->Color.r); h = DiskCache::Mix(h, m->Color.g); h = DiskCache::Mix(h, m->Color.b);
                h = DiskCache::Mix(h, m->Roughness); h = DiskCache::Mix(h, (uint64_t)m->Mode); h = DiskCache::Mix(h, m->AlphaCutoff);
                if (m->Albedo) {
                    uint64_t t = m->Albedo->ContentHash();
                    if (!t) {                            // no content key (compression off): its file name and size
                        const std::string& label = m->Albedo->Label();
                        if (label == "embedded" || label == "generated") return 0;
                        t = DiskCache::Mix(DiskCache::Mix(DiskCache::kSeed, label), (uint64_t)m->Albedo->GetWidth() * 65536 + m->Albedo->GetHeight());
                    }
                    h = DiskCache::Mix(h, t);
                }
            }
            return h ? h : 1;
        }

        // The textures and the binding of a filled bake (GL thread). Null if nothing was drawn.
        std::shared_ptr<ImpostorAtlas> Finish(Job& job) {
            const auto t0 = std::chrono::steady_clock::now();
            if (!job.Covered) return nullptr;
            std::shared_ptr<ImpostorAtlas> atlas = job.Atlas;
            const int N = atlas->Frames, S = atlas->FrameSize, W = N * S;
            std::vector<uint8_t>& albedo = job.Albedo;
            std::vector<uint8_t>& normal = job.Normal;
            // BC7 (on the texture worker; Library/TextureCache serves it on later runs): a quarter of the memory
            atlas->Albedo = std::make_shared<Texture2D>((uint32_t)W, (uint32_t)W, albedo.data(), true, true);
            atlas->Albedo->PreserveAlphaCoverage(0.5f);     // the cut-out keeps its share of pixels in the small mips
            atlas->Normal = std::make_shared<Texture2D>((uint32_t)W, (uint32_t)W, normal.data(), false, true);
            atlas->Normal->DropPixels();                    // alpha is roughness (data): plain mips

            auto b = std::make_shared<SGBinding>();
            b->Program = SGProgram::For(Impostors::SurfaceCode(), Impostors::VertexCode());
            b->WritesAlpha = true;
            b->HasVertexOffset = true;                   // every pass (pre-pass, shadows) must use its programs
            SGBinding::Value v;
            v.Uniform = "u_ImpFrames"; v.Kind = 1; v.V = glm::vec4((float)N);
            b->Values.push_back(v);
            v.Uniform = "u_ImpBounds"; v.Kind = 4; v.V = glm::vec4(atlas->Center, atlas->Radius);
            b->Values.push_back(v);
            v = SGBinding::Value{};
            v.Uniform = "u_ImpAlbedo"; v.Kind = 5; v.Tex = atlas->Albedo; v.Unit = 22;
            b->Values.push_back(v);
            v.Uniform = "u_ImpNormal"; v.Kind = 5; v.Tex = atlas->Normal; v.Unit = 23;
            b->Values.push_back(v);
            atlas->Binding = b;
            const float texMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
            atlas->BakeMs = job.DrawMs + texMs;
            if (job.FromCache) {
                g_CacheLoads++;
                ENGINE_INFO("Impostor read from the cache: textures {:.1f} ms (GL thread); filling {:.1f} ms on a worker", texMs, job.FillMs);
                return atlas;
            }
            g_Baked++;
            ENGINE_INFO("Impostor baked: {} x {} views of {} px ({} px): drawing and reading back {:.1f} ms, textures {:.1f} ms "
                        "(GL thread); filling {:.1f} ms on a worker", N, N, S, W, job.DrawMs, texMs, job.FillMs);
            return atlas;
        }
    }

    std::shared_ptr<const ImpostorAtlas> Impostors::Get(const std::shared_ptr<Renderable>& geometry, const std::vector<const Material*>& materials) {
        if (!geometry) return nullptr;
        // (no allocation: this runs for every far object every frame)
        Key key{ geometry.get(), 0x84222325CBF29CE4ull };
        for (const Material* m : materials) key.Look = (key.Look ^ LookHash(m)) * 0x100000001B3ull;
        auto& cache = Cache();
        auto it = cache.find(key);
        if (it != cache.end()) {
            Entry& e = it->second;
            if (e.Geometry.lock() == geometry) {
                if (e.Pending) {                         // a bake under way: drawn whole until its fill is done
                    if (e.Pending->Fill.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
                    e.Atlas = Finish(*e.Pending);
                    e.Failed = !e.Atlas;
                    e.Pending.reset();
                }
                return e.Failed ? nullptr : e.Atlas;
            }
            cache.erase(it);                             // that address belongs to another geometry now
        }
        // drop entries of geometries that are gone (a handful at most)
        for (auto i = cache.begin(); i != cache.end();) i = i->second.Geometry.expired() ? cache.erase(i) : std::next(i);
        if (g_StartedFrame == g_Frame) return nullptr;  // one bake a frame: the others wait (drawn whole meanwhile)
        g_StartedFrame = g_Frame;
        Entry& e = cache[key];
        e.Geometry = geometry;
        const uint64_t disk = g_CacheDir.empty() ? 0 : DiskKey(*geometry, materials);
        const std::string file = disk ? DiskCache::EntryPath(g_CacheDir, disk, "mdbimp", geometry->CacheSource()) : std::string();
        e.Pending = LoadCached(file);               // made before (nothing to draw), else baked now
        if (!e.Pending) e.Pending = Bake(*geometry, materials, file);
        e.Failed = !e.Pending;
        return nullptr;
    }
}
