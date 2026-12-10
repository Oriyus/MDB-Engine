#include "Renderer/ParticleRenderer.h"
#include "Renderer/Camera.h"
#include "Renderer/Shader.h"
#include "Renderer/Texture.h"
#include "Renderer/RenderStats.h"
#include "RHI/Gfx.h"
#include <glm/gtc/matrix_access.hpp>
#include <algorithm>
#include <cstring>

namespace Engine {

    // Every CPU-side draw's instances (or ribbon vertices) go into one buffer before drawing, each part at an aligned
    // offset bound as a storage range: one upload a pass (on Vulkan an upload ends the render pass, so one per draw
    // split the particle pass into as many passes)
    static constexpr size_t kAlign = 256;
    static size_t AlignUp(size_t n) { return (n + kAlign - 1) / kAlign * kAlign; }
#ifdef __EMSCRIPTEN__
    static constexpr bool kPacked = false;   // the web's storage buffers are textures bound whole: one upload a draw
#else
    static constexpr bool kPacked = true;
#endif

    ParticleRenderer::ParticleRenderer() {
        m_Buffer = Gfx::CreateBuffer(kAlign, nullptr, Gfx::BufferStorage);
        m_Capacity = kAlign;
        m_VAO = Gfx::CreateVertexArray();      // the quad corners come from gl_VertexID: no attributes
    }

    ParticleRenderer::~ParticleRenderer() {
        Gfx::DeleteBuffer(m_Buffer);
        Gfx::DeleteVertexArray(m_VAO);
    }

    size_t ParticleRenderer::Pack(const std::vector<ParticleDraw>& draws, const std::vector<char>* include, bool shadows, std::vector<size_t>& offsets) {
        offsets.assign(draws.size(), 0);
        size_t total = 0;
        auto bytesOf = [&](const ParticleDraw& d) -> size_t {
            if (include && !(*include)[&d - draws.data()]) return 0;
            if (!d.Ribbon.empty()) return shadows ? 0 : d.Ribbon.size() * sizeof(RibbonVertex);
            if (d.GpuIndirect) return 0;
            return d.Instances.size() * sizeof(ParticleInstance);
        };
        for (size_t i = 0; i < draws.size(); i++) { offsets[i] = total; total += AlignUp(bytesOf(draws[i])); }
        if (total == 0 || !kPacked) return total;
        m_Staging.resize(total);
        for (size_t i = 0; i < draws.size(); i++) {
            const ParticleDraw& d = draws[i];
            const size_t n = bytesOf(d);
            if (!n) continue;
            std::memcpy(m_Staging.data() + offsets[i], !d.Ribbon.empty() ? (const void*)d.Ribbon.data() : (const void*)d.Instances.data(), n);
        }
        if (total > m_Capacity) m_Capacity = std::max(total, m_Capacity * 2);
        Gfx::BufferData(m_Buffer, m_Capacity, nullptr);   // orphan, then fill
        Gfx::BufferSubData(m_Buffer, 0, total, m_Staging.data());
        return total;
    }

    void ParticleRenderer::BindData(size_t offset, const void* data, size_t bytes) {
        if (kPacked) { Gfx::BindStorageBuffer(2, m_Buffer, offset, bytes); return; }
        if (bytes > m_Capacity) m_Capacity = std::max(bytes, m_Capacity * 2);
        Gfx::BufferData(m_Buffer, m_Capacity, nullptr);   // orphan, then fill
        Gfx::BufferSubData(m_Buffer, 0, bytes, data);
        Gfx::BindStorageBuffer(2, m_Buffer);
    }

    void ParticleRenderer::Render(std::vector<ParticleDraw>& draws, const Camera& camera, Shader& shader, Shader& ribbonShader,
                                  uint32_t depthTex, bool motion, const glm::mat4& prevViewProj, Shader* pixelShader) {
        draws.erase(std::remove_if(draws.begin(), draws.end(), [](const ParticleDraw& d) { return d.Empty(); }), draws.end());
        if (draws.empty()) return;
        std::stable_sort(draws.begin(), draws.end(), [](const ParticleDraw& a, const ParticleDraw& b) { return a.Distance > b.Distance; });
        std::vector<size_t> offsets;
        Pack(draws, nullptr, false, offsets);                       // before any state: an upload may end a pass

        // The camera's right and up in world space: the rows of the view matrix
        const glm::mat4& view = camera.GetView();
        for (Shader* s : { &shader, &ribbonShader, pixelShader }) {
            if (!s) continue;
            s->SetMat4("u_ViewProjection", camera.GetViewProjection());
            s->SetVec3("u_CamRight", glm::vec3(glm::row(view, 0)));
            s->SetVec3("u_CamUp", glm::vec3(glm::row(view, 1)));
            s->SetVec3("u_CamPos", camera.Position);
            s->SetInt("u_Texture", 0);
            // soft particles: the scene depth on unit 1, and the projection to turn depths into distances along the view
            s->SetInt("u_Depth", 1);
            s->SetInt("u_Ribbon", s == &ribbonShader ? 1 : 0);
            s->SetMat4("u_Projection", camera.GetProjection());
#ifndef __EMSCRIPTEN__                                  // the web shader has no motion output (the uniforms are gone)
            s->SetInt("u_Motion", motion ? 1 : 0);
            s->SetMat4("u_CurViewProjection", camera.GetUnjitteredViewProjection());
            s->SetMat4("u_PrevViewProjection", prevViewProj);
#endif
        }
        if (depthTex) Gfx::BindTexture(1, depthTex);
        Gfx::BlendState over;
        over.On = true;
        if (motion) {                                  // weight 0 or 1: keeps what was there, or replaces it
            Gfx::BlendState v = over;
            v.Src = v.SrcA = Gfx::BlendFactor::SrcAlpha;
            v.Dst = v.DstA = Gfx::BlendFactor::OneMinusSrcAlpha;
            Gfx::SetBlend(2, v);
        }
        Gfx::SetDepthWrite(false);
        Gfx::SetCull(Gfx::Cull::None);
        Gfx::SetColorMask(1, false, false, false, false);   // leave the entity-ID target alone (not clickable)
        Gfx::BindVertexArray(m_VAO);

        for (size_t i = 0; i < draws.size(); i++) {
            const ParticleDraw& d = draws[i];
            Shader& s = !d.Ribbon.empty() ? ribbonShader : (d.PerPixel && pixelShader ? *pixelShader : shader);
            s.Bind();
            Gfx::BlendState b = over;
            b.Src = b.SrcA = Gfx::BlendFactor::One;
            b.Dst = b.DstA = d.Additive ? Gfx::BlendFactor::One : Gfx::BlendFactor::OneMinusSrcAlpha;   // premultiplied "over"
            Gfx::SetBlend(0, b);
            s.SetInt("u_UseTexture", d.Texture ? 1 : 0);
            s.SetFloat("u_Softness", depthTex ? d.Softness : 0.0f);
            s.SetVec2("u_Sheet", d.Texture ? glm::vec2(d.Sheet) : glm::vec2(1.0f));
            if (&s == &shader) s.SetFloat("u_Lit", d.GpuIndirect ? 0.0f : d.Lit);
            else if (&s == pixelShader) {
                s.SetFloat("u_Lit", d.Lit);
                s.SetInt("u_GpuPacked", d.GpuIndirect ? 1 : 0);
            }
            if (d.Texture) d.Texture->Bind(0);
            if (!d.Ribbon.empty()) {                         // a trail: two vertices a point, 6 a segment
                BindData(offsets[i], d.Ribbon.data(), d.Ribbon.size() * sizeof(RibbonVertex));
                Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, (uint32_t)((d.Ribbon.size() / 2 - 1) * 6));
                RenderStats::DrawCalls++;
                RenderStats::Trails++;
            }
#ifndef __EMSCRIPTEN__
            else if (d.GpuIndirect) {                        // a GPU emitter: its own buffers, its count on the GPU
                Gfx::BindStorageBuffer(2, d.GpuInstances);
                Gfx::DrawArraysIndirect(Gfx::Primitive::Triangles, d.GpuIndirect, 0);
                RenderStats::DrawCalls++;
                RenderStats::Particles += d.GpuCount;
                RenderStats::GpuParticles += d.GpuCount;
            }
#endif
            else {
                BindData(offsets[i], d.Instances.data(), d.Instances.size() * sizeof(ParticleInstance));
                Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 6, (uint32_t)d.Instances.size());
                RenderStats::DrawCalls++;
                RenderStats::Particles += (uint32_t)d.Instances.size();
                if (motion)
                    for (const ParticleInstance& p : d.Instances)
                        if (glm::vec3(p.Prev) != glm::vec3(p.PositionSize)) RenderStats::ParticleMotion++;
            }
        }

        Gfx::BindVertexArray(0);
        Gfx::SetColorMask(1, true, true, true, true);
        Gfx::SetCull(Gfx::Cull::Back);
        Gfx::SetDepthWrite(true);
        Gfx::SetBlend(-1, Gfx::BlendState{});
    }

    uint32_t ParticleRenderer::RenderShadows(const std::vector<ParticleDraw>& draws, const glm::mat4& viewProj, const glm::vec3& lightDir,
                                             const glm::vec3& center, Shader& shader, uint32_t frame) {
        uint32_t drawn = 0;
        std::vector<size_t> offsets;
        std::vector<char> casting(draws.size(), 0);
        bool any = false;
        for (size_t i = 0; i < draws.size(); i++) {
            const ParticleDraw& d = draws[i];
            casting[i] = d.CastShadows && d.Ribbon.empty() && !d.Empty() && d.ShadowDensity > 0.0f;
            any = any || casting[i];
        }
        if (!any) return 0;
        Pack(draws, &casting, true, offsets);
        // the quads' axes: across the light (like a camera looking along it)
        const glm::vec3 fwd = glm::normalize(lightDir);
        const glm::vec3 up0 = std::abs(fwd.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
        const glm::vec3 right = glm::normalize(glm::cross(fwd, up0)), up = glm::cross(right, fwd);
        shader.Bind();
        shader.SetMat4("u_ViewProjection", viewProj);
        shader.SetVec3("u_CamRight", right);
        shader.SetVec3("u_CamUp", up);
        shader.SetVec3("u_CamPos", center - fwd * 100000.0f);   // "towards the camera" = towards the sun
        shader.SetFloat("u_Lit", 0.0f);
        shader.SetInt("u_Texture", 0);
        shader.SetFloat("u_ShadowFrame", (float)(frame % 64u));
        Gfx::SetCull(Gfx::Cull::None);
        Gfx::BindVertexArray(m_VAO);
        for (size_t i = 0; i < draws.size(); i++) {
            if (!casting[i]) continue;
            const ParticleDraw& d = draws[i];
            shader.SetInt("u_UseTexture", d.Texture ? 1 : 0);
            shader.SetVec2("u_Sheet", d.Texture ? glm::vec2(d.Sheet) : glm::vec2(1.0f));
            shader.SetFloat("u_Density", d.ShadowDensity);
            if (d.Texture) d.Texture->Bind(0);
#ifndef __EMSCRIPTEN__
            if (d.GpuIndirect) {
                Gfx::BindStorageBuffer(2, d.GpuInstances);
                Gfx::DrawArraysIndirect(Gfx::Primitive::Triangles, d.GpuIndirect, 0);
                RenderStats::DrawCalls++;
                drawn++;
                continue;
            }
#endif
            if (d.Instances.empty()) continue;
            BindData(offsets[i], d.Instances.data(), d.Instances.size() * sizeof(ParticleInstance));
            Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 6, (uint32_t)d.Instances.size());
            RenderStats::DrawCalls++;
            drawn++;
        }
        Gfx::BindVertexArray(0);
        Gfx::SetCull(Gfx::Cull::Back);
        return drawn;
    }

} // namespace Engine
