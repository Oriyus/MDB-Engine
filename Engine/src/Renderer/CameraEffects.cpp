#include "Renderer/CameraEffects.h"
#include "Renderer/Shader.h"
#include "Core/Log.h"

#include <glad/glad.h>
#include <algorithm>
#include <cmath>

namespace Engine {

    CameraEffects::CameraEffects(const std::string& shaderDir) : m_ShaderDir(shaderDir) {
        glCreateVertexArrays(1, &m_VAO);
        auto make = [&](const char* frag) { return std::make_unique<Shader>(m_ShaderDir + "tonemap.vert", m_ShaderDir + frag); };
        m_Coc = make("dof_coc.frag");
        m_Prefilter = make("dof_prefilter.frag");
        m_Bokeh = make("dof_bokeh.frag");
        m_Postfilter = make("dof_postfilter.frag");
        m_Combine = make("dof_combine.frag");
        m_Focus = make("dof_focus.frag");
        m_Blur = make("motion_blur.frag");
#ifndef __EMSCRIPTEN__
        const GLbitfield flags = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        glCreateBuffers(1, &m_Readback);
        glNamedBufferStorage(m_Readback, 4 * sizeof(float), nullptr, flags);
        m_ReadbackPtr = (float*)glMapNamedBufferRange(m_Readback, 0, 4 * sizeof(float), flags);
#endif
    }

    CameraEffects::~CameraEffects() {
        for (Target* t : { &m_CocTex, &m_HalfA, &m_HalfB, &m_OutA, &m_OutB, &m_FocusTex[0], &m_FocusTex[1] }) Free(*t);
        if (m_Readback) { glUnmapNamedBuffer(m_Readback); glDeleteBuffers(1, &m_Readback); }
        glDeleteVertexArrays(1, &m_VAO);
    }

    void CameraEffects::Reload() {
        for (Shader* s : { m_Coc.get(), m_Prefilter.get(), m_Bokeh.get(), m_Postfilter.get(), m_Combine.get(), m_Focus.get(), m_Blur.get() })
            s->Reload();
    }

    void CameraEffects::Free(Target& t) {
        if (t.FBO) glDeleteFramebuffers(1, &t.FBO);
        if (t.Tex) glDeleteTextures(1, &t.Tex);
        t = Target{};
    }

    void CameraEffects::Ensure(Target& t, uint32_t w, uint32_t h, uint32_t format) {
        w = std::max(w, 1u);
        h = std::max(h, 1u);
        if (t.Tex && t.W == w && t.H == h) return;
        Free(t);
        glCreateTextures(GL_TEXTURE_2D, 1, &t.Tex);
        glTextureStorage2D(t.Tex, 1, format, (GLsizei)w, (GLsizei)h);
        glTextureParameteri(t.Tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(t.Tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(t.Tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(t.Tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glCreateFramebuffers(1, &t.FBO);
        glNamedFramebufferTexture(t.FBO, GL_COLOR_ATTACHMENT0, t.Tex, 0);
        if (glCheckNamedFramebufferStatus(t.FBO, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            ENGINE_ERROR("Camera effects: a framebuffer is incomplete");
        t.W = w;
        t.H = h;
    }

    void CameraEffects::Draw(const Target& t) {
        glBindFramebuffer(GL_FRAMEBUFFER, t.FBO);
        glViewport(0, 0, (GLsizei)t.W, (GLsizei)t.H);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    uint32_t CameraEffects::Apply(const Scene::CameraEffectSettings& s, const Frame& f) {
        m_RanDof = m_RanBlur = false;
        const float pxScale = (float)f.Height / 1080.0f;          // sizes are given at 1080 lines
        const bool dof = s.DepthOfField && s.BlurSize * pxScale >= 0.5f;
        const bool blur = s.MotionBlur && s.Shutter > 0.0f && s.MaxBlur * pxScale >= 1.0f;
        if (!s.DepthOfField || !s.AutoFocus) { m_FocusNow = s.FocusDistance; m_FocusValid = false; }
        if ((!dof && !blur) || !f.Color || !f.Depth) return f.Color;

        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glBindVertexArray(m_VAO);
        uint32_t color = f.Color;
        const glm::vec2 nearFar(f.Near, f.Far);
        const uint32_t hw = (f.Width + 1) / 2, hh = (f.Height + 1) / 2;

        if (dof) {
            m_RanDof = true;
            // Auto focus: ease the 1 x 1 focus target towards the depth in the middle of the view
            if (s.AutoFocus) {
                Ensure(m_FocusTex[0], 1, 1, GL_R32F);
                Ensure(m_FocusTex[1], 1, 1, GL_R32F);
                const int read = m_FocusIndex, write = 1 - m_FocusIndex;
                Shader& sh = *m_Focus;
                sh.Bind();
                sh.SetInt("u_Depth", 0);
                sh.SetInt("u_Prev", 1);
                sh.SetVec2("u_NearFar", nearFar);
                sh.SetFloat("u_Ease", m_FocusValid ? 1.0f - std::exp(-std::max(s.AutoFocusSpeed, 0.0f) * std::max(f.Dt, 0.0f)) : 1.0f);
                glBindTextureUnit(0, f.Depth);
                glBindTextureUnit(1, m_FocusTex[read].Tex);
                Draw(m_FocusTex[write]);
                m_FocusIndex = write;
#ifndef __EMSCRIPTEN__
                if (m_ReadbackPtr) {
                    // Read what was written a few frames ago (the buffer is coherent; slot = frame % 4), no wait
                    const int slot = (int)(m_Frame % 4);
                    if (m_FocusValid && m_Frame >= 4) m_FocusNow = m_ReadbackPtr[slot];
                    glBindBuffer(GL_PIXEL_PACK_BUFFER, m_Readback);
                    glGetTextureSubImage(m_FocusTex[write].Tex, 0, 0, 0, 0, 1, 1, 1, GL_RED, GL_FLOAT, (GLsizei)sizeof(float),
                                         (void*)(intptr_t)(slot * sizeof(float)));
                    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
                }
#endif
                m_FocusValid = true;
            }

            // 1) Circle of confusion, full resolution, signed pixels (negative = in front of the focus)
            Ensure(m_CocTex, f.Width, f.Height, GL_R16F);
            {
                Shader& sh = *m_Coc;
                sh.Bind();
                sh.SetInt("u_Depth", 0);
                sh.SetInt("u_Focus", 1);
                sh.SetInt("u_AutoFocus", s.AutoFocus ? 1 : 0);
                sh.SetVec2("u_NearFar", nearFar);
                sh.SetFloat("u_FocusDistance", std::max(s.FocusDistance, 0.05f));
                sh.SetFloat("u_FocusRange", std::max(s.FocusRange, 0.0f));
                sh.SetFloat("u_BlurSize", s.BlurSize * pxScale);
                sh.SetFloat("u_NearBlur", std::clamp(s.NearBlur, 0.0f, 1.0f));
                sh.SetVec2("u_DepthScale", f.DepthScale);
                glBindTextureUnit(0, f.Depth);
                glBindTextureUnit(1, s.AutoFocus ? m_FocusTex[m_FocusIndex].Tex : 0);
                Draw(m_CocTex);
            }
            // 2) Half resolution: colour + CoC (the strongest of the four)
            Ensure(m_HalfA, hw, hh, GL_RGBA16F);
            Ensure(m_HalfB, hw, hh, GL_RGBA16F);
            {
                Shader& sh = *m_Prefilter;
                sh.Bind();
                sh.SetInt("u_Color", 0);
                sh.SetInt("u_Coc", 1);
                glBindTextureUnit(0, color);
                glBindTextureUnit(1, m_CocTex.Tex);
                Draw(m_HalfA);
            }
            // 3) The disc gather, then a tent filter
            {
                Shader& sh = *m_Bokeh;
                sh.Bind();
                sh.SetInt("u_Src", 0);
                sh.SetFloat("u_Radius", std::max(s.BlurSize * pxScale * 0.5f, 1.0f));
                glBindTextureUnit(0, m_HalfA.Tex);
                Draw(m_HalfB);
            }
            {
                Shader& sh = *m_Postfilter;
                sh.Bind();
                sh.SetInt("u_Src", 0);
                glBindTextureUnit(0, m_HalfB.Tex);
                Draw(m_HalfA);
            }
            // 4) Mixed with the sharp picture by the CoC
            Ensure(m_OutA, f.Width, f.Height, GL_RGBA16F);
            {
                Shader& sh = *m_Combine;
                sh.Bind();
                sh.SetInt("u_Color", 0);
                sh.SetInt("u_Coc", 1);
                sh.SetInt("u_Dof", 2);
                glBindTextureUnit(0, color);
                glBindTextureUnit(1, m_CocTex.Tex);
                glBindTextureUnit(2, m_HalfA.Tex);
                Draw(m_OutA);
            }
            color = m_OutA.Tex;
        }

        if (blur) {
            m_RanBlur = true;
            Target& out = (color == m_OutA.Tex) ? m_OutB : m_OutA;
            Ensure(out, f.Width, f.Height, GL_RGBA16F);
            Shader& sh = *m_Blur;
            sh.Bind();
            sh.SetInt("u_Color", 0);
            sh.SetInt("u_Depth", 1);
            sh.SetInt("u_Velocity", 2);
            sh.SetInt("u_HasVelocity", f.Velocity ? 1 : 0);
            sh.SetMat4("u_InvViewProj", f.InvViewProj);
            sh.SetMat4("u_CurViewProj", f.CurViewProj);
            sh.SetMat4("u_PrevViewProj", f.PrevViewProj);
            sh.SetVec2("u_NearFar", nearFar);
            sh.SetFloat("u_Shutter", s.Shutter);
            sh.SetFloat("u_MaxBlur", s.MaxBlur * pxScale);
            sh.SetFloat("u_Frame", (float)(m_Frame % 64));
            sh.SetVec2("u_DepthScale", f.DepthScale);
            glBindTextureUnit(0, color);
            glBindTextureUnit(1, f.Depth);
            glBindTextureUnit(2, f.Velocity);
            Draw(out);
            color = out.Tex;
        }

        for (int u = 0; u < 3; u++) glBindTextureUnit(u, 0);
        glBindVertexArray(0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);
        m_Frame++;
        return color;
    }

} // namespace Engine
