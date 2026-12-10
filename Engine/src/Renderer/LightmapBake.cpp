#include "Renderer/LightmapBake.h"

#include "Core/Log.h"
#include "Renderer/Environment.h"
#include "Renderer/LightClusters.h"
#include "Renderer/Material.h"
#include "Renderer/Mesh.h"
#include "Renderer/ReflectionProbes.h"
#include "Renderer/Texture.h"
#include "RHI/Gfx.h"
#include "Scene/Scene.h"
#include "Scene/Terrain.h"

#ifndef __EMSCRIPTEN__
#include "LightmapTracer.h"
#include <xatlas.h>
#include <glad/glad.h>
#endif

#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <unordered_map>

namespace Engine {

#ifdef __EMSCRIPTEN__
    struct LightmapBaker::Job {};
    LightmapBaker::LightmapBaker() = default;
    LightmapBaker::~LightmapBaker() = default;
    bool LightmapBaker::Start(Scene&, const Environment*, const std::function<std::string(const std::shared_ptr<Renderable>&)>&, std::string* error) {
        if (error) *error = "lightmaps are baked in the desktop editor";
        return false;
    }
    float LightmapBaker::Progress() const { return 0.0f; }
    void LightmapBaker::Cancel() {}
    std::shared_ptr<LightmapSet> LightmapBaker::Finish(std::string* error) { if (error) *error = "no bake"; return nullptr; }
#else

    namespace {
        using Clock = std::chrono::steady_clock;
        float Since(Clock::time_point t) { return std::chrono::duration<float>(Clock::now() - t).count(); }

        glm::vec3 ToLinear(const glm::vec3& c) { return glm::pow(glm::max(c, glm::vec3(0.0f)), glm::vec3(2.2f)); }
        // skinned models give no vertices (GetPartVertices false), so they unwrap to nothing; checked here to keep them out as occluders too
        bool IsSkinnedGeometry(const MeshRendererComponent& mr) { std::vector<Vertex> v; std::vector<uint32_t> i; return !mr.Geometry->GetPartVertices(0, v, i); }

        // Vulkan: one level of a texture as RGBA floats 0..1 (stored values, rows bottom first as GL gives them): read as RGBA8,
        // which the backend also decodes BC7 / BC5 into on the GPU. Its size in w / h; false if it can't be read.
        bool ReadLevelVk(uint32_t id, uint32_t level, int& w, int& h, std::vector<float>& px) {
            const Gfx::TextureDesc d = Gfx::DescribeTexture(id);
            if (level >= d.Levels) return false;
            w = (int)std::max(1u, d.Width >> level);
            h = (int)std::max(1u, d.Height >> level);
            std::vector<uint8_t> bytes((size_t)w * h * 4);
            const Gfx::Format out = d.Fmt == Gfx::Format::SRGBA8 || d.Fmt == Gfx::Format::BC7_SRGB ? Gfx::Format::SRGBA8 : Gfx::Format::RGBA8;
            if (!Gfx::ReadTexture(id, level, 0, 0, 0, (uint32_t)w, (uint32_t)h, out, bytes.data(), bytes.size())) return false;
            px.resize(bytes.size());
            for (size_t i = 0; i < bytes.size(); i++) px[i] = bytes[i] / 255.0f;
            return true;
        }

        // A texture's average colour (its 1 x 1 mip read back; stored values, so sRGB ones are decoded here)
        glm::vec3 AverageColor(const Texture2D* tex, std::unordered_map<const Texture2D*, glm::vec3>& cache) {
            if (!tex) return glm::vec3(1.0f);
            if (auto it = cache.find(tex); it != cache.end()) return it->second;
            glm::vec3 avg(1.0f);
            const uint32_t id = tex->GetID();
            if (id && Gfx::IsVulkan()) {
                const Gfx::TextureDesc d = Gfx::DescribeTexture(id);
                int lw = 0, lh = 0;
                std::vector<float> px;
                if (ReadLevelVk(id, d.Levels > 0 ? d.Levels - 1 : 0, lw, lh, px) && lw * lh <= 4096) {
                    glm::vec3 sum(0.0f);
                    for (size_t i = 0; i < (size_t)lw * lh; i++) sum += glm::vec3(px[i * 4], px[i * 4 + 1], px[i * 4 + 2]);
                    avg = sum / (float)(lw * lh);
                    if (tex->IsSRGB()) avg = ToLinear(avg);
                }
            }
            else if (id) {
                GLint w = 0, h = 0, levels = 0, fmt = 0;
                glGetTextureLevelParameteriv(id, 0, GL_TEXTURE_WIDTH, &w);
                glGetTextureLevelParameteriv(id, 0, GL_TEXTURE_HEIGHT, &h);
                glGetTextureParameteriv(id, GL_TEXTURE_IMMUTABLE_LEVELS, &levels);
                glGetTextureLevelParameteriv(id, 0, GL_TEXTURE_INTERNAL_FORMAT, &fmt);
                if (w > 0 && h > 0) {
                    int level = levels > 0 ? levels - 1 : 0;
                    GLint lw = 0, lh = 0;
                    glGetTextureLevelParameteriv(id, level, GL_TEXTURE_WIDTH, &lw);
                    glGetTextureLevelParameteriv(id, level, GL_TEXTURE_HEIGHT, &lh);
                    if (lw > 0 && lh > 0 && lw * lh <= 4096) {
                        std::vector<float> px((size_t)lw * lh * 4);
                        glGetTextureImage(id, level, GL_RGBA, GL_FLOAT, (GLsizei)(px.size() * sizeof(float)), px.data());
                        glm::vec3 sum(0.0f);
                        for (size_t i = 0; i < (size_t)lw * lh; i++) sum += glm::vec3(px[i * 4], px[i * 4 + 1], px[i * 4 + 2]);
                        avg = sum / (float)(lw * lh);
                        const bool srgb = fmt == GL_SRGB8_ALPHA8 || fmt == GL_SRGB8 || fmt == GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM;
                        if (srgb) avg = ToLinear(avg);   // (approximately: the mean of sRGB values, decoded)
                    }
                }
            }
            cache[tex] = avg;
            return avg;
        }

        // A texture as the bake reads it: the largest mip at most 128 texels a side, read back as linear rgb + alpha (sRGB decoded).
        // Index into Bake::Scene::Textures, -1 if it can't be read (cached per texture).
        int BakeTexture(const Texture2D* tex, Bake::Scene& world, std::unordered_map<const Texture2D*, int>& cache) {
            if (!tex) return -1;
            if (auto it = cache.find(tex); it != cache.end()) return it->second;
            int index = -1;
            const uint32_t vid = Gfx::IsVulkan() ? tex->GetID() : 0;
            if (vid) {
                const Gfx::TextureDesc d = Gfx::DescribeTexture(vid);
                const uint32_t levels = std::max(d.Levels, 1u);
                for (uint32_t level = 0; level < levels; level++) {
                    if (std::max(d.Width >> level, d.Height >> level) > 128 && level + 1 < levels) continue;
                    int w = 0, h = 0;
                    std::vector<float> px;
                    if (!ReadLevelVk(vid, level, w, h, px)) break;
                    Bake::Texture t;
                    t.Width = w; t.Height = h;
                    t.Texels.resize((size_t)w * h);
                    for (size_t i = 0; i < t.Texels.size(); i++) {
                        glm::vec3 c(px[i * 4], px[i * 4 + 1], px[i * 4 + 2]);
                        if (tex->IsSRGB()) c = ToLinear(c);
                        t.Texels[i] = glm::vec4(c, px[i * 4 + 3]);
                    }
                    index = (int)world.Textures.size();
                    world.Textures.push_back(std::move(t));
                    break;
                }
            }
            else if (const uint32_t id = tex->GetID()) {
                GLint levels = 0, fmt = 0;
                glGetTextureParameteriv(id, GL_TEXTURE_IMMUTABLE_LEVELS, &levels);
                glGetTextureLevelParameteriv(id, 0, GL_TEXTURE_INTERNAL_FORMAT, &fmt);
                if (levels <= 0) levels = 1;
                for (int level = 0; level < levels; level++) {
                    GLint w = 0, h = 0;
                    glGetTextureLevelParameteriv(id, level, GL_TEXTURE_WIDTH, &w);
                    glGetTextureLevelParameteriv(id, level, GL_TEXTURE_HEIGHT, &h);
                    if (w <= 0 || h <= 0) break;
                    if (std::max(w, h) > 128 && level + 1 < levels) continue;
                    std::vector<float> px((size_t)w * h * 4);
                    glGetTextureImage(id, level, GL_RGBA, GL_FLOAT, (GLsizei)(px.size() * sizeof(float)), px.data());
                    const bool srgb = fmt == GL_SRGB8_ALPHA8 || fmt == GL_SRGB8 || fmt == GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM;
                    Bake::Texture t;
                    t.Width = w; t.Height = h;
                    t.Texels.resize((size_t)w * h);
                    for (size_t i = 0; i < t.Texels.size(); i++) {
                        glm::vec3 c(px[i * 4], px[i * 4 + 1], px[i * 4 + 2]);
                        if (srgb) c = ToLinear(c);
                        // GL rows run bottom-up and UV v = 0 is the bottom: the image rows line up with v as they are
                        t.Texels[i] = glm::vec4(c, px[i * 4 + 3]);
                    }
                    index = (int)world.Textures.size();
                    world.Textures.push_back(std::move(t));
                    break;
                }
            }
            cache[tex] = index;
            return index;
        }

        // One geometry's unwrap (xatlas): parts in order, UVs in a 0..1 square; Side = how many local units that square spans
        struct Unwrapped { LightmapUnwrap Data; float Side = 1.0f; bool Ok = false; };

        Unwrapped Unwrap(const Renderable& geo, const std::string& name) {
            Unwrapped out;
            out.Data.Geometry = name;
            const uint32_t parts = geo.SubmeshCount();
            std::vector<std::vector<Vertex>> verts(parts);
            std::vector<std::vector<uint32_t>> idx(parts);
            double area = 0.0;
            for (uint32_t p = 0; p < parts; p++) {
                if (!geo.GetPartVertices((int32_t)p, verts[p], idx[p]) || idx[p].size() < 3) return out;
                for (size_t k = 0; k + 2 < idx[p].size(); k += 3) {
                    const glm::vec3 a = verts[p][idx[p][k]].Position, b = verts[p][idx[p][k + 1]].Position, c = verts[p][idx[p][k + 2]].Position;
                    area += 0.5 * glm::length(glm::cross(b - a, c - a));
                }
            }
            if (area <= 1e-12) return out;
            xatlas::Atlas* atlas = xatlas::Create();
            for (uint32_t p = 0; p < parts; p++) {
                xatlas::MeshDecl m;
                m.vertexPositionData = &verts[p][0].Position;
                m.vertexPositionStride = sizeof(Vertex);
                m.vertexNormalData = &verts[p][0].Normal;
                m.vertexNormalStride = sizeof(Vertex);
                m.vertexCount = (uint32_t)verts[p].size();
                m.indexData = idx[p].data();
                m.indexCount = (uint32_t)idx[p].size();
                m.indexFormat = xatlas::IndexFormat::UInt32;
                if (xatlas::AddMesh(atlas, m, parts) != xatlas::AddMeshError::Success) { xatlas::Destroy(atlas); return out; }
            }
            xatlas::ChartOptions co;
            xatlas::ComputeCharts(atlas, co);
            xatlas::PackOptions po;
            po.padding = 4;
            po.texelsPerUnit = (float)(240.0 / std::sqrt(area));   // about 256 texels across, whatever the size
            po.bilinear = true;
            xatlas::PackCharts(atlas, po);
            if (atlas->meshCount != parts || atlas->width == 0 || atlas->height == 0) { xatlas::Destroy(atlas); return out; }
            const float side = (float)std::max(atlas->width, atlas->height);
            out.Side = side / po.texelsPerUnit;
            out.Data.Parts.resize(parts);
            for (uint32_t p = 0; p < parts; p++) {
                const xatlas::Mesh& m = atlas->meshes[p];
                LightmapPart& lp = out.Data.Parts[p];
                lp.Xref.resize(m.vertexCount);
                lp.Uv.resize(m.vertexCount);
                for (uint32_t v = 0; v < m.vertexCount; v++) {
                    lp.Xref[v] = m.vertexArray[v].xref;
                    lp.Uv[v] = glm::vec2(m.vertexArray[v].uv[0], m.vertexArray[v].uv[1]) / side;
                }
                lp.Indices.assign(m.indexArray, m.indexArray + m.indexCount);
            }
            xatlas::Destroy(atlas);
            out.Ok = true;
            return out;
        }
    }

    struct LightmapBaker::Job {
        std::unique_ptr<Bake::World> World;
        std::vector<Bake::Texel> Texels;
        std::vector<glm::ivec3> Places;              // page x, y, page
        std::vector<std::vector<uint8_t>> Covered;   // per page
        std::shared_ptr<LightmapSet> Set;
        Bake::Options Options;
        std::string Error;
        Clock::time_point TraceStart;
    };

    LightmapBaker::LightmapBaker() = default;
    LightmapBaker::~LightmapBaker() {
        m_Cancel = true;
        if (m_Thread.joinable()) m_Thread.join();
    }

    float LightmapBaker::Progress() const {
        if (!m_Job || m_Job->Texels.empty()) return m_Finished ? 1.0f : 0.0f;
        return std::min(1.0f, (float)m_Done.load() / (float)m_Job->Texels.size());
    }

    void LightmapBaker::Cancel() { m_Cancel = true; }

    bool LightmapBaker::Start(Scene& scene, const Environment* env,
                              const std::function<std::string(const std::shared_ptr<Renderable>&)>& geometryName, std::string* error) {
        if (m_Thread.joinable()) { if (error) *error = "a bake is running"; return false; }
        const auto t0 = Clock::now();
        m_Stats = {};
        m_Finished = false; m_Cancel = false; m_Done = 0;
        m_Job = std::make_unique<Job>();
        Job& job = *m_Job;
        const Scene::LightmapSettings& settings = scene.Lightmap;
        const int pageSize = std::clamp(settings.PageSize, 128, 4096);
        job.Options.Samples = std::max(settings.Samples, 1);
        job.Options.Bounces = std::clamp(settings.Bounces, 0, 8);
        auto& reg = scene.Registry();

        Bake::Scene world;
        std::unordered_map<const Texture2D*, glm::vec3> texAvg;
        std::unordered_map<const Texture2D*, int> texIndex;

        // ---- the sky
        world.SkyLight.Scale = scene.AmbientIntensity;
        if (env && env->IsReady() && env->EnvCube()) {
            const int level = 4;                                     // 512 >> 4 = 32 texels a face
            GLint size = 0;
            if (Gfx::IsVulkan()) {
                const Gfx::TextureDesc d = Gfx::DescribeTexture(env->EnvCube());
                size = (GLint)std::max(1u, d.Width >> level);
                std::vector<float> face((size_t)size * size * 4);
                std::vector<float> faces;
                bool ok = level < (int)d.Levels && size <= 64;
                for (uint32_t f = 0; ok && f < 6; f++) {             // one face at a time, RGBA -> the tracer's RGB
                    ok = Gfx::ReadTexture(env->EnvCube(), level, f, 0, 0, size, size, Gfx::Format::RGBA32F, face.data(), face.size() * sizeof(float));
                    for (size_t i = 0; ok && i < (size_t)size * size; i++) faces.insert(faces.end(), { face[i * 4], face[i * 4 + 1], face[i * 4 + 2] });
                }
                if (ok) {
                    world.SkyLight.Size = size;
                    world.SkyLight.Faces = std::move(faces);
                    world.SkyLight.Rotation = glm::radians(env->RotationDegrees);
                }
            }
            else glGetTextureLevelParameteriv(env->EnvCube(), level, GL_TEXTURE_WIDTH, &size);
            if (!Gfx::IsVulkan() && size > 0 && size <= 64) {
                world.SkyLight.Size = size;
                world.SkyLight.Faces.resize((size_t)size * size * 6 * 3);
                glGetTextureImage(env->EnvCube(), level, GL_RGB, GL_FLOAT, (GLsizei)(world.SkyLight.Faces.size() * sizeof(float)), world.SkyLight.Faces.data());
                world.SkyLight.Rotation = glm::radians(env->RotationDegrees);
            }
        }
        if (world.SkyLight.Faces.empty()) world.SkyLight.Uniform = glm::vec3(0.05f, 0.07f, 0.11f);   // the procedural sky's mean, about

        // ---- the lights the bounces see
        glm::vec3 sunDir, sunColor;
        if (scene.SunLight(sunDir, sunColor) && glm::length(sunColor) > 0.0f) {
            Bake::Light l; l.Sun = true; l.Dir = glm::normalize(sunDir); l.Color = sunColor;
            l.Radius = 0.012f;                                       // (radians: a little wider than the real sun, as the shadow maps' filter is)
            job.Options.SunMask = settings.Shadowmask;
            world.Lights.push_back(l);
        }
        struct MaskCandidate { uint64_t Id; int Light; glm::vec3 Pos; float Reach; };
        std::vector<MaskCandidate> maskWanted;                      // lamps with Baked shadows
        for (auto [e, t, pl] : reg.view<TransformComponent, PointLightComponent>().each()) {
            const glm::mat4 m = scene.GetWorldMatrix(e);
            Bake::Light l;
            l.Pos = glm::vec3(m[3]);
            l.Color = pl.Color * pl.Intensity;
            if (glm::length(l.Color) <= 0.0f) continue;
            l.Range = pl.Range > 0.0f ? pl.Range : AutoPointLightRange(l.Color);
            l.Radius = pl.Radius;
            if (pl.IsSpot()) {
                PointLightData d;
                d.SetCone(pl.SpotAngle, pl.SpotBlend);
                l.CosOuter = d.CosOuter; l.CosInner = d.CosInner;
                const glm::vec3 fwd = -glm::vec3(m[2]);
                if (glm::length(fwd) > 1e-6f) l.Dir = glm::normalize(fwd);
            }
            world.Lights.push_back(l);
            if (pl.BakedShadows && settings.Shadowmask)
                if (const auto* idc = reg.try_get<IDComponent>(e)) maskWanted.push_back({ idc->ID, (int)world.Lights.size() - 1, l.Pos, l.Range });
        }

        // ---- shadowmask channels for the lamps that want one: lamps whose reaches overlap need different channels (three)
        std::vector<std::pair<uint64_t, int>> maskLamps;
        {
            std::vector<std::pair<const MaskCandidate*, int>> given;
            for (const MaskCandidate& m : maskWanted) {
                int channel = 0;
                for (int c = 1; c <= 3 && !channel; c++) {
                    bool clash = false;
                    for (const auto& [o, oc] : given) if (oc == c && glm::distance(o->Pos, m.Pos) < o->Reach + m.Reach) { clash = true; break; }
                    if (!clash) channel = c;
                }
                if (!channel) { ENGINE_WARN("Lightmaps: more than three lamps with Baked shadows reach the same place; one is left out of the shadowmask"); continue; }
                given.emplace_back(&m, channel);
                job.Options.MaskLights[channel - 1].push_back(m.Light);
                maskLamps.emplace_back(m.Id, channel);
            }
        }
        const bool hasSun = std::any_of(world.Lights.begin(), world.Lights.end(), [](const Bake::Light& l) { return l.Sun; });
        if (!hasSun) job.Options.SunMask = false;

        // ---- occluders: static mesh parts and terrains
        std::vector<Vertex> verts;
        std::vector<uint32_t> idx;
        for (auto [e, mr] : reg.view<MeshRendererComponent>().each()) {
            if (!mr.Geometry || !mr.Static || mr.Hidden || scene.IsMovingObject(e) || IsSkinnedGeometry(mr)) continue;
            const glm::mat4 world4 = scene.GetWorldMatrix(e) * mr.LocalOffset;
            const uint32_t parts = mr.Geometry->SubmeshCount();
            for (uint32_t p = 0; p < parts; p++) {
                const Material& mat = PartMaterialOf(mr, p);
                if (mat.Mode == AlphaMode::Blend || mr.Opacity < 0.99f) continue;     // glass lets the light through
                verts.clear(); idx.clear();
                if (!mr.Geometry->GetPartVertices((int32_t)p, verts, idx)) continue;
                Bake::Triangle tri;
                const glm::vec3 color = mr.Overrides.Color.value_or(mat.Color);                  // (a script's colour override wins, as when drawn)
                const float metallic = mr.Overrides.Metallic.value_or(mat.Metallic);
                // textured: the colour where a ray lands (and cut-outs let light through their holes); else the material's
                const int texture = BakeTexture(mat.Albedo.get(), world, texIndex);
                tri.Texture = texture;
                tri.Albedo = ToLinear(color) * (texture >= 0 ? glm::vec3(1.0f) : AverageColor(mat.Albedo.get(), texAvg)) * (1.0f - std::clamp(metallic, 0.0f, 1.0f));
                const bool cutout = mat.Mode == AlphaMode::Cutout || mr.Alpha == AlphaMode::Cutout;
                tri.Cutoff = (cutout && texture >= 0) ? (mr.Alpha == AlphaMode::Cutout ? mr.AlphaCutoff : mat.AlphaCutoff) : -1.0f;
                tri.Albedo = glm::clamp(tri.Albedo, glm::vec3(0.0f), glm::vec3(0.95f));
                tri.Emission = mr.Overrides.Emissive.value_or(mat.EmissiveColor);
                if (mat.Unlit) { tri.Emission += ToLinear(color); tri.Albedo = glm::vec3(0.0f); }
                tri.DoubleSided = mat.DoubleSided || mr.DoubleSided || mat.Mode == AlphaMode::Cutout;
                for (size_t k = 0; k + 2 < idx.size(); k += 3) {
                    tri.P0 = glm::vec3(world4 * glm::vec4(verts[idx[k]].Position, 1.0f));
                    tri.P1 = glm::vec3(world4 * glm::vec4(verts[idx[k + 1]].Position, 1.0f));
                    tri.P2 = glm::vec3(world4 * glm::vec4(verts[idx[k + 2]].Position, 1.0f));
                    tri.Uv0 = verts[idx[k]].TexCoord * mat.UVScale + mat.UVOffset;
                    tri.Uv1 = verts[idx[k + 1]].TexCoord * mat.UVScale + mat.UVOffset;
                    tri.Uv2 = verts[idx[k + 2]].TexCoord * mat.UVScale + mat.UVOffset;
                    world.Triangles.push_back(tri);
                }
            }
        }
        for (auto [e, tc] : reg.view<TerrainComponent>().each()) {
            if (!tc.Data) continue;
            const TerrainData& d = *tc.Data;
            const int res = (int)d.Resolution();
            if (res < 2) continue;
            const int step = std::max(1, (res - 1) / 256);          // at most 256 squares a side
            const glm::mat4 m = scene.GetWorldMatrix(e);
            const auto& h = d.Heights();
            auto at = [&](int x, int z) {
                const float fx = (float)x / (res - 1) - 0.5f, fz = (float)z / (res - 1) - 0.5f;
                return glm::vec3(m * glm::vec4(fx * tc.Size.x, h[(size_t)z * res + x], fz * tc.Size.y, 1.0f));
            };
            Bake::Triangle tri;
            tri.Albedo = glm::vec3(0.3f);
            for (int z = 0; z + step < res; z += step)
                for (int x = 0; x + step < res; x += step) {
                    if (d.HoleAt(x, z) || d.HoleAt(x + step, z) || d.HoleAt(x, z + step) || d.HoleAt(x + step, z + step)) continue;
                    const glm::vec3 a = at(x, z), b = at(x + step, z), c = at(x, z + step), dd = at(x + step, z + step);
                    tri.P0 = a; tri.P1 = dd; tri.P2 = b; world.Triangles.push_back(tri);   // split (x,z)-(x+1,z+1), facing up
                    tri.P0 = a; tri.P1 = c; tri.P2 = dd; world.Triangles.push_back(tri);
                }
        }
        m_Stats.Triangles = world.Triangles.size();

        // ---- receivers: unwrap each geometry once, size each object's square
        struct Receiver { uint64_t Id; entt::entity E; uint32_t Unwrap; int Texels; glm::mat4 World; glm::mat3 Normal; glm::ivec3 At{ 0 }; };
        std::vector<Receiver> receivers;
        std::map<const Renderable*, int> unwrapOf;                  // -1 = couldn't
        std::vector<Unwrapped> unwraps;
        auto set = std::make_shared<LightmapSet>();
        for (auto [e, mr, id] : reg.view<MeshRendererComponent, IDComponent>().each()) {
            if (!mr.Geometry || !mr.Static || mr.Hidden || mr.LightmapScale <= 0.0f || mr.Wind != 0.0f || !mr.Lods.empty() ||
                mr.ImpostorDistance > 0.0f || scene.IsMovingObject(e) || IsSkinnedGeometry(mr)) continue;
            if (reg.any_of<ClothComponent, RoadComponent>(e)) continue;
            int u = -1;
            if (auto it = unwrapOf.find(mr.Geometry.get()); it != unwrapOf.end()) u = it->second;
            else {
                const std::string name = geometryName ? geometryName(mr.Geometry) : std::string();
                Unwrapped w;
                if (!name.empty()) w = Unwrap(*mr.Geometry, name);
                if (w.Ok) { u = (int)unwraps.size(); unwraps.push_back(std::move(w)); }
                else if (!name.empty()) ENGINE_WARN("Lightmaps: can't unwrap '{}'", name);
                unwrapOf[mr.Geometry.get()] = u;
            }
            if (u < 0) continue;
            const glm::mat4 w4 = scene.GetWorldMatrix(e) * mr.LocalOffset;
            const float scale = std::cbrt(std::abs(glm::determinant(glm::mat3(w4))));
            const float metres = unwraps[(size_t)u].Side * scale;
            const int texels = std::clamp((int)std::ceil(metres * settings.TexelsPerMetre * mr.LightmapScale), 8, pageSize / 2);
            receivers.push_back({ id.ID, e, (uint32_t)u, texels, w4, glm::transpose(glm::inverse(glm::mat3(w4))) });
        }
        if (receivers.empty()) { if (error) *error = "nothing to bake: no Static, opaque meshes with Lightmap scale above 0"; m_Job.reset(); return false; }

        // ---- squares onto pages: rows, tallest first, a texel apart
        std::vector<size_t> order(receivers.size());
        for (size_t i = 0; i < order.size(); i++) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return receivers[a].Texels > receivers[b].Texels; });
        int page = 0, x = 1, y = 1, rowH = 0;
        for (size_t i : order) {
            Receiver& r = receivers[i];
            if (x + r.Texels + 1 > pageSize) { x = 1; y += rowH + 1; rowH = 0; }
            if (y + r.Texels + 1 > pageSize) { page++; x = 1; y = 1; rowH = 0; }
            r.At = glm::ivec3(x, y, page);
            x += r.Texels + 1;
            rowH = std::max(rowH, r.Texels);
        }
        const int pages = page + 1;
        if (pages > 64) { if (error) *error = "the lightmaps would need " + std::to_string(pages) + " pages: lower the texels per metre"; m_Job.reset(); return false; }

        // ---- texels
        job.Covered.assign((size_t)pages, std::vector<uint8_t>((size_t)pageSize * pageSize, 0));
        std::vector<Bake::UvTriangle> tris;
        std::vector<glm::ivec2> places;
        for (const Receiver& r : receivers) {
            const MeshRendererComponent& mr = reg.get<MeshRendererComponent>(r.E);
            const LightmapUnwrap& uw = unwraps[r.Unwrap].Data;
            tris.clear();
            for (uint32_t p = 0; p < (uint32_t)uw.Parts.size(); p++) {
                verts.clear(); idx.clear();
                if (!mr.Geometry->GetPartVertices((int32_t)p, verts, idx)) continue;
                const LightmapPart& lp = uw.Parts[p];
                for (size_t k = 0; k + 2 < lp.Indices.size(); k += 3) {
                    Bake::UvTriangle t;
                    for (int c = 0; c < 3; c++) {
                        const uint32_t v = lp.Indices[k + c];
                        const Vertex& src = verts[lp.Xref[v]];
                        t.Uv[c] = lp.Uv[v] * (float)r.Texels + glm::vec2(r.At.x, r.At.y);
                        t.Pos[c] = glm::vec3(r.World * glm::vec4(src.Position, 1.0f));
                        t.Normal[c] = glm::normalize(r.Normal * src.Normal);
                    }
                    tris.push_back(t);
                }
            }
            places.clear();
            const size_t before = job.Texels.size();
            Bake::RasterizeTexels(tris, r.At.x, r.At.y, r.Texels, r.Texels, pageSize, job.Texels, places, job.Covered[(size_t)r.At.z]);
            for (size_t k = 0; k < places.size(); k++) job.Places.push_back(glm::ivec3(places[k], r.At.z));
            (void)before;
            LightmapEntry entry;
            entry.Unwrap = r.Unwrap;
            entry.Page = r.At.z;
            entry.Rect = glm::vec4(glm::vec2((float)r.Texels / pageSize), glm::vec2(r.At.x, r.At.y) / (float)pageSize);
            set->Entries[r.Id] = entry;
        }
        for (Unwrapped& u : unwraps) set->Unwraps.push_back(std::move(u.Data));
        set->PageSize = pageSize;
        set->PageCount = pages;
        set->TexelsPerMetre = settings.TexelsPerMetre;
        set->Samples = job.Options.Samples;
        set->Bounces = job.Options.Bounces;
        set->SunMask = job.Options.SunMask;
        set->MaskLamps = maskLamps;
        job.Options.Directional = settings.Directional;
        set->WorldHash = ReflectionProbes::WorldHash(scene, env);
        job.Set = set;
        m_Stats.Receivers = (int)receivers.size();
        m_Stats.Geometries = (int)set->Unwraps.size();
        m_Stats.Pages = pages;
        m_Stats.Texels = job.Texels.size();
        m_Stats.PrepareSeconds = Since(t0);

        // ---- trace on a worker
        job.World = std::make_unique<Bake::World>(std::move(world));
        job.TraceStart = Clock::now();
        m_Thread = std::thread([this]() {
            Job& j = *m_Job;
            std::vector<glm::vec3> light;
            std::vector<uint8_t> valid;
            std::vector<glm::vec4> mask;
            std::vector<glm::vec3> dirs;
            Bake::TraceTexels(*j.World, j.Texels, j.Options, light, valid, &m_Done, &m_Cancel, &mask, j.Options.Directional ? &dirs : nullptr);
            const bool directional = !dirs.empty();
            const bool sunMask = j.Set->SunMask, lampMask = !j.Set->MaskLamps.empty();
            if (!m_Cancel) {
                const int size = j.Set->PageSize;
                j.Set->Pages.assign((size_t)j.Set->PageCount * size * size * 4, glm::packHalf1x16(0.0f));
                if (lampMask) j.Set->MaskPages.assign((size_t)j.Set->PageCount * size * size * 4, 255);
                if (directional) j.Set->DirPages.assign((size_t)j.Set->PageCount * size * size * 4, 128);
                std::vector<glm::vec3> dir;
                std::vector<uint8_t> okD;
                std::vector<glm::vec3> rgb, maskA, maskB;     // (masks: sun, lamp 1, lamp 2 | lamp 3, -, -)
                std::vector<uint8_t> ok, okA, okB;
                for (int p = 0; p < j.Set->PageCount; p++) {
                    rgb.assign((size_t)size * size, glm::vec3(0.0f));
                    ok.assign((size_t)size * size, 0);
                    maskA.assign((size_t)size * size, glm::vec3(1.0f));
                    maskB.assign((size_t)size * size, glm::vec3(1.0f));
                    if (directional) dir.assign((size_t)size * size, glm::vec3(0.0f));
                    for (size_t k = 0; k < j.Texels.size(); k++)
                        if (j.Places[k].z == p && valid[k]) {
                            const size_t at = (size_t)j.Places[k].y * size + j.Places[k].x;
                            rgb[at] = light[k];
                            ok[at] = 1;
                            if (!mask.empty()) { maskA[at] = glm::vec3(mask[k].x, mask[k].y, mask[k].z); maskB[at] = glm::vec3(mask[k].w, 0.0f, 0.0f); }
                            if (directional) dir[at] = dirs[k];
                        }
                    okA = ok; okB = ok;
                    if (directional) okD = ok;
                    Bake::Smooth(rgb, ok, size);
                    Bake::Dilate(rgb, ok, size, 4);
                    if (sunMask || lampMask) { Bake::Smooth(maskA, okA, size); Bake::Dilate(maskA, okA, size, 4); }
                    if (lampMask) { Bake::Smooth(maskB, okB, size); Bake::Dilate(maskB, okB, size, 4); }
                    if (directional) { Bake::Smooth(dir, okD, size); Bake::Dilate(dir, okD, size, 4); }
                    uint16_t* out = &j.Set->Pages[(size_t)p * size * size * 4];
                    for (size_t k = 0; k < (size_t)size * size; k++) {
                        out[k * 4 + 0] = glm::packHalf1x16(rgb[k].x);
                        out[k * 4 + 1] = glm::packHalf1x16(rgb[k].y);
                        out[k * 4 + 2] = glm::packHalf1x16(rgb[k].z);
                        out[k * 4 + 3] = glm::packHalf1x16(sunMask ? std::clamp(maskA[k].x, 0.0f, 1.0f) : 1.0f);
                    }
                    if (lampMask) {
                        uint8_t* mo = &j.Set->MaskPages[(size_t)p * size * size * 4];
                        auto byte = [](float v) { return (uint8_t)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
                        for (size_t k = 0; k < (size_t)size * size; k++) {
                            mo[k * 4 + 0] = byte(maskA[k].y);
                            mo[k * 4 + 1] = byte(maskA[k].z);
                            mo[k * 4 + 2] = byte(maskB[k].x);
                            mo[k * 4 + 3] = 255;
                        }
                    }
                    if (directional) {
                        uint8_t* d = &j.Set->DirPages[(size_t)p * size * size * 4];
                        for (size_t k = 0; k < (size_t)size * size; k++) {
                            glm::vec3 v = dir[k];
                            const float len = glm::length(v);
                            if (len > 1.0f) v /= len;
                            for (int c = 0; c < 3; c++) d[k * 4 + c] = (uint8_t)std::lround(std::clamp(v[c] * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f);
                            d[k * 4 + 3] = 255;
                        }
                    }
                }
            }
            m_Finished = true;
        });
        ENGINE_INFO("Lightmaps: baking {} objects ({} geometries), {} texels on {} page(s) of {}, {} triangles, {} lights, {} samples, {} bounces (gathered in {:.2f} s)",
                    m_Stats.Receivers, m_Stats.Geometries, m_Stats.Texels, pages, pageSize, m_Stats.Triangles, job.World->Data().Lights.size(),
                    job.Options.Samples, job.Options.Bounces, m_Stats.PrepareSeconds);
        return true;
    }

    std::shared_ptr<LightmapSet> LightmapBaker::Finish(std::string* error) {
        if (m_Thread.joinable()) m_Thread.join();
        if (!m_Job) { if (error) *error = "no bake"; return nullptr; }
        m_Stats.TraceSeconds = Since(m_Job->TraceStart);
        std::shared_ptr<LightmapSet> set;
        if (m_Cancel) { if (error) *error = "cancelled"; }
        else {
            set = m_Job->Set;
            set->Seconds = m_Stats.PrepareSeconds + m_Stats.TraceSeconds;
            ENGINE_INFO("Lightmaps: traced {} texels in {:.2f} s", m_Stats.Texels, m_Stats.TraceSeconds);
        }
        m_Job.reset();
        m_Finished = false;
        return set;
    }
#endif

} // namespace Engine
