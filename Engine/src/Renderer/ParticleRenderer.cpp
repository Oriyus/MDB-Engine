#include "Renderer/ParticleRenderer.h"
#include "Renderer/Camera.h"
#include "Renderer/Shader.h"
#include "Renderer/Texture.h"
#include "Renderer/RenderStats.h"
#include <glad/glad.h>
#include <glm/gtc/matrix_access.hpp>
#include <algorithm>

namespace Engine {

    ParticleRenderer::ParticleRenderer() {
        glCreateBuffers(1, &m_Buffer);
        glCreateVertexArrays(1, &m_VAO);       // the quad corners come from gl_VertexID: no attributes
    }

    ParticleRenderer::~ParticleRenderer() {
        glDeleteBuffers(1, &m_Buffer);
        glDeleteVertexArrays(1, &m_VAO);
    }

    void ParticleRenderer::Render(std::vector<ParticleDraw>& draws, const Camera& camera, Shader& shader, Shader& ribbonShader,
                                  uint32_t depthTex, bool motion, const glm::mat4& prevViewProj, Shader* pixelShader) {
        draws.erase(std::remove_if(draws.begin(), draws.end(), [](const ParticleDraw& d) { return d.Empty(); }), draws.end());
        if (draws.empty()) return;
        std::stable_sort(draws.begin(), draws.end(), [](const ParticleDraw& a, const ParticleDraw& b) { return a.Distance > b.Distance; });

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
        if (depthTex) glBindTextureUnit(1, depthTex);
        if (motion) glBlendFunci(2, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);   // weight 0 or 1: keeps what was there, or replaces it

        glEnable(GL_BLEND);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        glColorMaski(1, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);   // leave the entity-ID target alone (not clickable)
        glBindVertexArray(m_VAO);

        auto upload = [&](const void* data, size_t bytes) {
            if (bytes > m_Capacity) m_Capacity = std::max(bytes, m_Capacity * 2);
            glNamedBufferData(m_Buffer, (GLsizeiptr)m_Capacity, nullptr, GL_STREAM_DRAW);   // orphan, then fill
            glNamedBufferSubData(m_Buffer, 0, (GLsizeiptr)bytes, data);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, m_Buffer);
        };
        for (const ParticleDraw& d : draws) {
            Shader& s = !d.Ribbon.empty() ? ribbonShader : (d.PerPixel && pixelShader ? *pixelShader : shader);
            s.Bind();
            if (d.Additive) glBlendFunci(0, GL_ONE, GL_ONE);
            else glBlendFunci(0, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // premultiplied "over"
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
                upload(d.Ribbon.data(), d.Ribbon.size() * sizeof(RibbonVertex));
                glDrawArrays(GL_TRIANGLES, 0, (GLsizei)((d.Ribbon.size() / 2 - 1) * 6));
                RenderStats::DrawCalls++;
                RenderStats::Trails++;
            }
#ifndef __EMSCRIPTEN__
            else if (d.GpuIndirect) {                        // a GPU emitter: its own buffers, its count on the GPU
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, d.GpuInstances);
                glBindBuffer(GL_DRAW_INDIRECT_BUFFER, d.GpuIndirect);
                glDrawArraysIndirect(GL_TRIANGLES, nullptr);
                glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
                RenderStats::DrawCalls++;
                RenderStats::Particles += d.GpuCount;
                RenderStats::GpuParticles += d.GpuCount;
            }
#endif
            else {
                upload(d.Instances.data(), d.Instances.size() * sizeof(ParticleInstance));
                glDrawArraysInstanced(GL_TRIANGLES, 0, 6, (GLsizei)d.Instances.size());
                RenderStats::DrawCalls++;
                RenderStats::Particles += (uint32_t)d.Instances.size();
                if (motion)
                    for (const ParticleInstance& p : d.Instances)
                        if (glm::vec3(p.Prev) != glm::vec3(p.PositionSize)) RenderStats::ParticleMotion++;
            }
        }

        glBindVertexArray(0);
        glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glEnable(GL_CULL_FACE);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
    }

    uint32_t ParticleRenderer::RenderShadows(const std::vector<ParticleDraw>& draws, const glm::mat4& viewProj, const glm::vec3& lightDir,
                                             const glm::vec3& center, Shader& shader, uint32_t frame) {
        uint32_t drawn = 0;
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
        glDisable(GL_CULL_FACE);
        glBindVertexArray(m_VAO);
        for (const ParticleDraw& d : draws) {
            if (!d.CastShadows || !d.Ribbon.empty() || d.Empty() || d.ShadowDensity <= 0.0f) continue;
            shader.SetInt("u_UseTexture", d.Texture ? 1 : 0);
            shader.SetVec2("u_Sheet", d.Texture ? glm::vec2(d.Sheet) : glm::vec2(1.0f));
            shader.SetFloat("u_Density", d.ShadowDensity);
            if (d.Texture) d.Texture->Bind(0);
#ifndef __EMSCRIPTEN__
            if (d.GpuIndirect) {
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, d.GpuInstances);
                glBindBuffer(GL_DRAW_INDIRECT_BUFFER, d.GpuIndirect);
                glDrawArraysIndirect(GL_TRIANGLES, nullptr);
                glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
                RenderStats::DrawCalls++;
                drawn++;
                continue;
            }
#endif
            if (d.Instances.empty()) continue;
            const size_t bytes = d.Instances.size() * sizeof(ParticleInstance);
            if (bytes > m_Capacity) m_Capacity = std::max(bytes, m_Capacity * 2);
            glNamedBufferData(m_Buffer, (GLsizeiptr)m_Capacity, nullptr, GL_STREAM_DRAW);
            glNamedBufferSubData(m_Buffer, 0, (GLsizeiptr)bytes, d.Instances.data());
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, m_Buffer);
            glDrawArraysInstanced(GL_TRIANGLES, 0, 6, (GLsizei)d.Instances.size());
            RenderStats::DrawCalls++;
            drawn++;
        }
        glBindVertexArray(0);
        glEnable(GL_CULL_FACE);
        return drawn;
    }

} // namespace Engine
