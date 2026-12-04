#include "Renderer/LightProbeVolumes.h"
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
#include <filesystem>
#include <fstream>

namespace Engine {

    namespace {
        uint64_t HashFloats(uint64_t h, const float* f, size_t n) {
            for (size_t i = 0; i < n; i++) {
                uint32_t b;
                std::memcpy(&b, &f[i], 4);
                h = (h ^ b) * 1099511628211ull;
            }
            return h;
        }
        uint64_t HashU32(uint64_t h, uint32_t v) { return (h ^ v) * 1099511628211ull; }
        constexpr char kVolMagic[8] = { 'M', 'D', 'B', 'V', 'O', 'L', '0', '1' };
        constexpr uint64_t kVolVersion = 2;     // bump when bakes change (capture, integration): 2 = weights (leaks)
        std::string IdName(uint64_t id) {
            char buf[17];
            std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)id);
            return buf;
        }
        // The box a volume covers: placement without scale, half size in metres (scale included)
        void Placement(Scene& scene, entt::entity e, const LightProbeVolumeComponent& c, glm::mat4& world, glm::vec3& half) {
            glm::vec3 t, s; glm::quat r;
            Scene::Decompose(scene.GetWorldMatrix(e), t, r, s);
            world = glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r);
            half = glm::max(glm::abs(c.Size * s) * 0.5f, glm::vec3(0.05f));
        }
    }

    LightProbeVolumes::LightProbeVolumes(const std::string& shaderDir) : m_ShaderDir(shaderDir) {}

    LightProbeVolumes::~LightProbeVolumes() {
        if (m_Atlas) glDeleteTextures(1, &m_Atlas);
        if (m_Cube) glDeleteTextures(1, &m_Cube);
        if (m_BackCube) glDeleteTextures(1, &m_BackCube);
        if (m_Depth) glDeleteTextures(1, &m_Depth);
        if (m_FBO) glDeleteFramebuffers(1, &m_FBO);
        if (m_VAO) glDeleteVertexArrays(1, &m_VAO);
    }

    void LightProbeVolumes::ReloadShaders() {
        if (m_Integrate) m_Integrate->Reload();
        if (m_Backface) m_Backface->Reload();
        m_BakeAll = true;
    }

    void LightProbeVolumes::GridFor(const glm::vec3& size, float spacing, uint32_t& nx, uint32_t& ny, uint32_t& nz) {
        float sp = std::max(spacing, 0.1f);
        for (;;) {
            auto axis = [&](float len) { return (uint32_t)std::clamp((int)std::floor(len / sp + 0.5f) + 1, 2, (int)MaxAxis); };
            nx = axis(size.x); ny = axis(size.y); nz = axis(size.z);
            if (nx * ny * nz <= MaxPoints) return;
            sp *= 1.25f;
        }
    }

    bool LightProbeVolumes::Get(uint64_t id, Info& out) const {
        auto it = m_Vols.find(id);
        if (it == m_Vols.end()) return false;
        const Vol& v = it->second;
        out.Points = v.Nx * v.Ny * v.Nz;
        out.Done = v.Baking ? v.Next : (v.Ready ? out.Points : 0);
        out.Ready = v.Ready;
        out.Baking = v.Baking;
        out.Nx = v.Nx; out.Ny = v.Ny; out.Nz = v.Nz;
        return true;
    }

    void LightProbeVolumes::EnsureAtlas(uint32_t w, uint32_t h, uint32_t d) {
        if (m_Atlas && w <= m_AtlasW && h <= m_AtlasH && d <= m_AtlasD) return;
        const uint32_t nw = std::max(w, m_AtlasW), nh = std::max(h, m_AtlasH), nd = std::max(d, m_AtlasD);
        uint32_t tex = 0;
        glCreateTextures(GL_TEXTURE_3D, 1, &tex);
        glTextureStorage3D(tex, 1, GL_RGBA16F, (GLsizei)nw, (GLsizei)nh, (GLsizei)nd);
        glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        const float zero[4] = { 0, 0, 0, 0 };
        glClearTexImage(tex, 0, GL_RGBA, GL_FLOAT, zero);
        if (m_Atlas) {   // what the old one held stays where it was
            glCopyImageSubData(m_Atlas, GL_TEXTURE_3D, 0, 0, 0, 0, tex, GL_TEXTURE_3D, 0, 0, 0, 0,
                               (GLsizei)m_AtlasW, (GLsizei)m_AtlasH, (GLsizei)m_AtlasD);
            glDeleteTextures(1, &m_Atlas);
        }
        m_Atlas = tex;
        m_AtlasW = nw; m_AtlasH = nh; m_AtlasD = nd;
    }

    // A slab of nz layers for this volume: its own if it is the same depth, else the first gap between the others
    // (volumes gone leave gaps), else the end of the atlas
    uint32_t LightProbeVolumes::Place(uint64_t id, uint32_t nx, uint32_t ny, uint32_t nz) {
        std::vector<std::pair<uint32_t, uint32_t>> used;   // [z, z + nz)
        for (auto& [oid, o] : m_Vols) if (oid != id && o.Nz > 0) used.push_back({ o.Z, o.Z + o.Nz });
        std::sort(used.begin(), used.end());
        uint32_t z = 0;
        for (auto& [a, b] : used) {
            if (a >= z + nz) break;
            z = std::max(z, b);
        }
        EnsureAtlas(6 * nx, ny, z + nz);
        return z;
    }

    void LightProbeVolumes::Update(Scene& scene, ReflectionProbes& probes, const ReflectionProbes::Shaders& shaders,
                                   const Environment* env, const ShadowSettings& settings) {
#ifdef __EMSCRIPTEN__
        (void)scene; (void)probes; (void)shaders; (void)env; (void)settings;
        return;
#else
        auto& reg = scene.Registry();
        auto view = reg.view<LightProbeVolumeComponent>();
        if (view.begin() == view.end() && m_Vols.empty()) return;
        for (auto& [id, v] : m_Vols) v.Seen = false;
        {   // the sky's part (as reflection probes): a change re-bakes every volume
            const float sky[3] = { env ? env->RotationDegrees : 0.0f, scene.AmbientIntensity, (env && env->Show) ? 1.0f : 0.0f };
            const uint64_t h = HashFloats(1469598103934665603ull, sky, 3);
            if (h != m_SkyHash) { if (m_SkyHash) m_BakeAll = true; m_SkyHash = h; }
        }
        uint64_t world = 0;
        bool worldDone = false;
        // The level changed since a bake (auto re-bake, editing): noticed twice a second, acted on once it held still 1 s
        const double nowS = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (m_AutoRebake && nowS - m_WorldCheckAt >= 0.5) {
            m_WorldCheckAt = nowS;
            bool any = false;
            for (auto& [id, v] : m_Vols) any = any || (v.Ready && !v.Baking);
            if (any) {
                world = ReflectionProbes::WorldHash(scene, env);
                worldDone = true;
                for (auto& [id, v] : m_Vols) {
                    if (!v.Ready || v.Baking || v.WorldAt == 0 || v.WorldAt == world) { v.PendingWorld = 0; continue; }
                    if (v.PendingWorld != world) { v.PendingWorld = world; v.PendingSince = nowS; }
                    else if (nowS - v.PendingSince >= 1.0) { v.Rebake = true; v.PendingWorld = 0; }
                }
            }
        }
        for (auto e : view) {
            const auto* idc = reg.try_get<IDComponent>(e);
            if (!idc) continue;
            const auto& c = view.get<LightProbeVolumeComponent>(e);
            glm::mat4 W; glm::vec3 half;
            Placement(scene, e, c, W, half);
            uint32_t nx, ny, nz;
            GridFor(half * 2.0f, c.Spacing, nx, ny, nz);
            uint64_t h = HashFloats(1469598103934665603ull, &W[0][0], 16);
            h = HashFloats(h, &half.x, 3);
            h = HashU32(HashU32(HashU32(h, nx), ny), nz);
            h = HashFloats(h, &c.Validity, 1);
            h = HashU32(h, c.IgnoreMoving ? 1u : 0u);
            Vol& v = m_Vols[idc->ID];
            v.Seen = true;
            if (v.Nx != nx || v.Ny != ny || v.Nz != nz) {
                v.Nx = v.Ny = v.Nz = 0;          // out of Place's way
                v.Z = Place(idc->ID, nx, ny, nz);
                v.Nx = nx; v.Ny = ny; v.Nz = nz;
                v.Ready = false;
                v.Baking = false;
            }
            const bool asked = v.Request != c.BakeRequest && (v.Ready || v.Baking);
            v.Request = c.BakeRequest;
            const bool stale = v.Baking ? v.BakeHash != h : v.Hash != h;
            const bool changed = v.Rebake;
            v.Rebake = false;
            if (changed) { m_AutoRebakes++; ENGINE_INFO("Light probe volume: the level changed, baking it again"); }
            if (!stale && !asked && !changed && !m_BakeAll && (v.Ready || v.Baking)) continue;
            // (re)start a bake
            if (!worldDone) { world = ReflectionProbes::WorldHash(scene, env); worldDone = true; }
            v.Baking = true;
            v.Next = 0;
            v.BakeHash = h;
            v.Key = HashU32(world ^ h, (uint32_t)kVolVersion);
            v.World = W;
            v.Half = half;
            v.Validity = c.Validity;
            v.IgnoreMoving = c.IgnoreMoving;
            v.WorldAt = world;
            if (!asked && LoadCached(idc->ID, v)) {
                v.Baking = false;
                v.Ready = true;
                v.Hash = h;
                Finish(v);
                m_CacheLoads++;
                ENGINE_INFO("Light probe volume: {} points from a saved bake", nx * ny * nz);
            }
        }
        for (auto it = m_Vols.begin(); it != m_Vols.end();) {
            if (!it->second.Seen) it = m_Vols.erase(it);
            else ++it;
        }
        m_BakeAll = false;

        bool any = false;
        for (auto& [id, v] : m_Vols) any = any || v.Baking;
        if (!any) { WriteStatus(scene); return; }
        PROFILE_SCOPE("Light probe volume bakes");
        if (!m_FBO) {
            glCreateFramebuffers(1, &m_FBO);
            glNamedFramebufferDrawBuffer(m_FBO, GL_COLOR_ATTACHMENT0);
            glCreateVertexArrays(1, &m_VAO);
            uint32_t mips = 1;
            while ((CaptureSize >> mips) > 0) mips++;
            glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, &m_Cube);
            glTextureStorage2D(m_Cube, (GLsizei)mips, GL_RGBA16F, (GLsizei)CaptureSize, (GLsizei)CaptureSize);
            glTextureParameteri(m_Cube, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTextureParameteri(m_Cube, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glCreateTextures(GL_TEXTURE_2D, 1, &m_Depth);
            glTextureStorage2D(m_Depth, 1, GL_DEPTH_COMPONENT32F, (GLsizei)CaptureSize, (GLsizei)CaptureSize);
            m_Integrate = std::make_unique<Shader>(m_ShaderDir + "tonemap.vert", m_ShaderDir + "lightvolume_integrate.frag");
            glCreateTextures(GL_TEXTURE_CUBE_MAP, 1, &m_BackCube);
            glTextureStorage2D(m_BackCube, (GLsizei)mips, GL_R8, (GLsizei)CaptureSize, (GLsizei)CaptureSize);
            glTextureParameteri(m_BackCube, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTextureParameteri(m_BackCube, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            m_Backface = std::make_unique<Shader>(m_ShaderDir + "lit.vert", m_ShaderDir + "probe_backface.frag");
            m_Backface->QuietMissing = true;
        }
        probes.PrepareCapture(shaders, settings);
        const auto start = std::chrono::steady_clock::now();
        int done = 0;
        for (auto& [id, v] : m_Vols) {
            if (!v.Baking) continue;
            const uint32_t total = v.Nx * v.Ny * v.Nz;
            while (v.Next < total && done < PointsPerFrame &&
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() < FrameBudgetMs) {
                BakePoint(scene, probes, shaders, env, v, v.Next);
                v.Next++;
                done++;
                m_PointsBaked++;
            }
            if (v.Next >= total) {
                v.Baking = false;
                v.Ready = true;
                v.Hash = v.BakeHash;
                Finish(v);
                SaveCached(id, v);
            }
            if (done >= PointsPerFrame) break;
        }
        RenderStats::LightVolumePoints += (uint32_t)done;
        WriteStatus(scene);
#endif
    }

    void LightProbeVolumes::WriteStatus(Scene& scene) const {
        auto& reg = scene.Registry();
        for (auto [e, c] : reg.view<LightProbeVolumeComponent>().each()) {
            const auto* idc = reg.try_get<IDComponent>(e);
            Info info;
            if (!idc || !Get(idc->ID, info)) { c.Points = c.Done = c.Invalid = 0; c.Ready = c.Baking = false; c.Data.reset(); continue; }
            c.Points = info.Points;
            c.Done = info.Done;
            c.Ready = info.Ready;
            c.Baking = info.Baking;
            auto it = m_Vols.find(idc->ID);
            c.Invalid = it->second.Invalid;
            c.Data = it->second.Data;
        }
    }

    void LightProbeVolumes::BakePoint(Scene& scene, ReflectionProbes& probes, const ReflectionProbes::Shaders& shaders,
                                      const Environment* env, Vol& v, uint32_t index) {
        const uint32_t ix = index % v.Nx, iy = (index / v.Nx) % v.Ny, iz = index / (v.Nx * v.Ny);
        const glm::vec3 f((float)ix / (float)(v.Nx - 1), (float)iy / (float)(v.Ny - 1), (float)iz / (float)(v.Nz - 1));
        const glm::vec3 local = -v.Half + f * v.Half * 2.0f;
        const glm::vec3 pos = glm::vec3(v.World * glm::vec4(local, 1.0f));
        const bool test = v.Validity > 0.0f;
        scene.CaptureIgnoreMoving = v.IgnoreMoving;
        probes.DrawCube(scene, shaders, env, pos, m_Cube, m_Depth, CaptureSize, test ? m_BackCube : 0, test ? m_Backface.get() : nullptr);
        scene.CaptureIgnoreMoving = false;
        glGenerateTextureMipmap(m_Cube);
        if (test) glGenerateTextureMipmap(m_BackCube);

        // The six directions into the point's texels: face f at x = f * nx + ix
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glNamedFramebufferTextureLayer(m_FBO, GL_COLOR_ATTACHMENT0, m_Atlas, 0, (GLint)(v.Z + iz));
        glBindFramebuffer(GL_FRAMEBUFFER, m_FBO);
        glBindVertexArray(m_VAO);
        glBindTextureUnit(0, m_Cube);
        glBindTextureUnit(1, m_BackCube);
        m_Integrate->Bind();
        m_Integrate->SetInt("u_Env", 0);
        m_Integrate->SetInt("u_Back", 1);
        m_Integrate->SetFloat("u_Validity", test ? v.Validity : 0.0f);
        for (int face = 0; face < 6; face++) {
            glViewport((GLint)(face * v.Nx + ix), (GLint)iy, 1, 1);
            m_Integrate->SetInt("u_Face", face);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        glBindTextureUnit(0, 0);
        glBindTextureUnit(1, 0);
        glBindVertexArray(0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);
    }

    void LightProbeVolumes::ReadBack(Vol& v, std::vector<float>& out) const {
        out.assign((size_t)6 * v.Nx * v.Ny * v.Nz * 4, 0.0f);
#ifndef __EMSCRIPTEN__
        glGetTextureSubImage(m_Atlas, 0, 0, 0, (GLint)v.Z, (GLsizei)(6 * v.Nx), (GLsizei)v.Ny, (GLsizei)v.Nz, GL_RGBA, GL_FLOAT,
                             (GLsizei)(out.size() * sizeof(float)), out.data());
#endif
    }

    // A finished bake (or a loaded one): points inside geometry take the mean light of the valid points round them (the
    // nearest ring that has any, up to 3 cells out) and keep their small weight; the result goes back to the atlas and
    // into a CPU copy (scripts' sample(), the editor's coloured points)
    void LightProbeVolumes::Finish(Vol& v) {
        std::vector<float> s;
        ReadBack(v, s);
        const uint32_t nx = v.Nx, ny = v.Ny, nz = v.Nz, points = nx * ny * nz;
        auto texel = [&](uint32_t dir, uint32_t x, uint32_t y, uint32_t z) -> float* {
            return &s[(((size_t)z * ny + y) * (6 * nx) + (size_t)dir * nx + x) * 4];
        };
        std::vector<uint8_t> invalid(points, 0);
        uint32_t bad = 0;
        for (uint32_t z = 0; z < nz; z++)
            for (uint32_t y = 0; y < ny; y++)
                for (uint32_t x = 0; x < nx; x++)
                    if (texel(0, x, y, z)[3] < 0.5f) { invalid[x + nx * (y + ny * z)] = 1; bad++; }
        if (bad > 0 && bad < points) {
            std::vector<float> fixed = s;
            for (uint32_t z = 0; z < nz; z++)
                for (uint32_t y = 0; y < ny; y++)
                    for (uint32_t x = 0; x < nx; x++) {
                        if (!invalid[x + nx * (y + ny * z)]) continue;
                        for (int r = 1; r <= 3; r++) {
                            glm::vec3 sum[6] = {};
                            int n = 0;
                            for (int dz = -r; dz <= r; dz++)
                                for (int dy = -r; dy <= r; dy++)
                                    for (int dx = -r; dx <= r; dx++) {
                                        const int X = (int)x + dx, Y = (int)y + dy, Z = (int)z + dz;
                                        if (X < 0 || Y < 0 || Z < 0 || X >= (int)nx || Y >= (int)ny || Z >= (int)nz) continue;
                                        if (invalid[X + nx * (Y + ny * Z)]) continue;
                                        for (uint32_t d = 0; d < 6; d++) {
                                            const float* t = texel(d, X, Y, Z);
                                            sum[d] += glm::vec3(t[0], t[1], t[2]) / std::max(t[3], 1e-4f);
                                        }
                                        n++;
                                    }
                            if (n == 0) continue;
                            for (uint32_t d = 0; d < 6; d++) {
                                float* t = &fixed[(((size_t)z * ny + y) * (6 * nx) + (size_t)d * nx + x) * 4];
                                const glm::vec3 c = sum[d] / (float)n * t[3];   // premultiplied by its small weight
                                t[0] = c.x; t[1] = c.y; t[2] = c.z;
                            }
                            break;
                        }
                    }
            s.swap(fixed);
            glTextureSubImage3D(m_Atlas, 0, 0, 0, (GLint)v.Z, (GLsizei)(6 * nx), (GLsizei)ny, (GLsizei)nz, GL_RGBA, GL_FLOAT, s.data());
        }
        v.Invalid = bad;
        auto d = std::make_shared<LightVolumeData>();
        d->Nx = nx; d->Ny = ny; d->Nz = nz;
        d->World = v.World;
        d->Half = v.Half;
        d->Values.resize((size_t)6 * points);
        d->Invalid = std::move(invalid);
        for (uint32_t dir = 0; dir < 6; dir++)
            for (uint32_t z = 0; z < nz; z++)
                for (uint32_t y = 0; y < ny; y++)
                    for (uint32_t x = 0; x < nx; x++) {
                        const float* t = texel(dir, x, y, z);
                        const float w = std::max(t[3], 1e-4f);
                        d->Values[(size_t)dir * points + x + nx * (y + ny * z)] = glm::vec4(t[0] / w, t[1] / w, t[2] / w, t[3]);
                    }
        v.Data = std::move(d);
    }

    bool LightProbeVolumes::Sample(const LightVolumeData& d, const glm::vec3& pos, const glm::vec3& normal, glm::vec3& out) {
        if (d.Nx < 2 || d.Ny < 2 || d.Nz < 2 || d.Values.empty()) return false;
        const glm::mat4 inv = glm::inverse(d.World);
        glm::vec3 lp = glm::vec3(inv * glm::vec4(pos, 1.0f));
        if (glm::any(glm::greaterThan(glm::abs(lp), d.Half + glm::vec3(1e-3f)))) return false;
        const glm::vec3 n = glm::vec3((float)d.Nx, (float)d.Ny, (float)d.Nz);
        const glm::vec3 cell = 2.0f * d.Half / (n - 1.0f);
        const glm::vec3 N = glm::normalize(normal);
        lp += glm::mat3(inv) * N * cell * NormalOffset;                  // as lit.frag: a little off the surface
        const glm::vec3 g = glm::clamp((lp + d.Half) / (2.0f * d.Half) * (n - 1.0f), glm::vec3(0.0f), n - 1.0f);
        const glm::ivec3 i0 = glm::min(glm::ivec3(glm::floor(g)), glm::ivec3(n) - 2);
        const glm::vec3 f = g - glm::vec3(i0);
        const uint32_t points = d.Nx * d.Ny * d.Nz;
        auto dirValue = [&](uint32_t dir) {
            glm::vec3 sum(0.0f);
            float wsum = 0.0f;
            for (int k = 0; k < 8; k++) {
                const glm::ivec3 o(k & 1, (k >> 1) & 1, (k >> 2) & 1);
                const glm::ivec3 p = i0 + o;
                const float tw = (o.x ? f.x : 1.0f - f.x) * (o.y ? f.y : 1.0f - f.y) * (o.z ? f.z : 1.0f - f.z);
                const glm::vec4 v = d.Values[(size_t)dir * points + p.x + d.Nx * (p.y + d.Ny * p.z)];
                sum += glm::vec3(v) * v.w * tw;                              // premultiplied, as the texture holds it
                wsum += v.w * tw;
            }
            return sum / std::max(wsum, 1e-5f);
        };
        const glm::vec3 n2 = N * N;
        out = n2.x * dirValue(N.x >= 0.0f ? 0 : 1) + n2.y * dirValue(N.y >= 0.0f ? 2 : 3) + n2.z * dirValue(N.z >= 0.0f ? 4 : 5);
        return true;
    }

    bool LightProbeVolumes::LoadCached(uint64_t id, const Vol& v) {
        if (m_CacheDir.empty()) return false;
        std::ifstream in(m_CacheDir + IdName(id) + ".mdbvol", std::ios::binary);
        if (!in) return false;
        char magic[8];
        uint64_t key = 0;
        uint32_t dims[3] = { 0, 0, 0 };
        in.read(magic, 8);
        in.read((char*)&key, 8);
        in.read((char*)dims, 12);
        if (!in || std::memcmp(magic, kVolMagic, 8) != 0 || key != v.Key || dims[0] != v.Nx || dims[1] != v.Ny || dims[2] != v.Nz)
            return false;
        std::vector<char> data((size_t)6 * v.Nx * v.Ny * v.Nz * 8);
        in.read(data.data(), (std::streamsize)data.size());
        if (!in) return false;
        glTextureSubImage3D(m_Atlas, 0, 0, 0, (GLint)v.Z, (GLsizei)(6 * v.Nx), (GLsizei)v.Ny, (GLsizei)v.Nz, GL_RGBA, GL_HALF_FLOAT, data.data());
        return true;
    }

    void LightProbeVolumes::SaveCached(uint64_t id, const Vol& v) {
#ifndef __EMSCRIPTEN__
        if (m_CacheDir.empty()) return;
        std::error_code ec;
        std::filesystem::create_directories(m_CacheDir, ec);
        std::vector<char> data((size_t)6 * v.Nx * v.Ny * v.Nz * 8);
        glGetTextureSubImage(m_Atlas, 0, 0, 0, (GLint)v.Z, (GLsizei)(6 * v.Nx), (GLsizei)v.Ny, (GLsizei)v.Nz, GL_RGBA, GL_HALF_FLOAT,
                             (GLsizei)data.size(), data.data());
        const std::string path = m_CacheDir + IdName(id) + ".mdbvol";
        {
            std::ofstream out(path + ".tmp", std::ios::binary);
            if (!out) return;
            const uint32_t dims[3] = { v.Nx, v.Ny, v.Nz };
            out.write(kVolMagic, 8);
            out.write((const char*)&v.Key, 8);
            out.write((const char*)dims, 12);
            out.write(data.data(), (std::streamsize)data.size());
        }
        std::filesystem::rename(path + ".tmp", path, ec);
        if (ec) std::filesystem::remove(path + ".tmp", ec);
#else
        (void)id; (void)v;
#endif
    }

    void LightProbeVolumes::Fill(Scene& scene, const Camera& camera, DrawList& list) const {
        list.Volumes.clear();
        list.VolumeTexture = 0;
        if (!m_Atlas || m_Vols.empty()) return;
        auto& reg = scene.Registry();
        struct Cand { float Dist, Size; DrawList::Volume V; };
        std::vector<Cand> cands;
        for (auto [e, c] : reg.view<LightProbeVolumeComponent>().each()) {
            const auto* idc = reg.try_get<IDComponent>(e);
            if (!idc) continue;
            auto it = m_Vols.find(idc->ID);
            if (it == m_Vols.end() || !it->second.Ready) continue;
            const Vol& v = it->second;
            const glm::mat4 inv = glm::inverse(v.World);     // the placement the data was baked for
            const glm::vec3 lc = glm::vec3(inv * glm::vec4(camera.Position, 1.0f));
            Cand k;
            k.Dist = glm::length(glm::max(glm::abs(lc) - v.Half, glm::vec3(0.0f)));
            k.Size = v.Half.x * v.Half.y * v.Half.z;
            k.V.Inv = inv;
            k.V.Half = glm::vec4(v.Half, std::max(c.BlendDistance, 0.0f));
            k.V.Grid = glm::vec4((float)v.Nx, (float)v.Ny, (float)v.Nz, (float)v.Z);
            k.V.Params = glm::vec4(std::max(c.Intensity, 0.0f), 0.0f, 0.0f, 0.0f);
            cands.push_back(k);
        }
        if (cands.empty()) return;
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.Dist < b.Dist; });
        if (cands.size() > (size_t)DrawList::MaxVolumes) cands.resize(DrawList::MaxVolumes);
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.Size < b.Size; });   // most specific first
        for (const Cand& k : cands) list.Volumes.push_back(k.V);
        list.VolumeTexture = m_Atlas;
        list.VolumeAtlas = glm::vec3((float)m_AtlasW, (float)m_AtlasH, (float)m_AtlasD);
        RenderStats::LightVolumes = (uint32_t)list.Volumes.size();
    }

} // namespace Engine
