#include "Renderer/PostProcess.h"
#include "Renderer/Shader.h"
#include "Core/Log.h"

#include <glad/glad.h>
#include <algorithm>

namespace Engine {

    PostProcess::PostProcess(uint32_t width, uint32_t height)
        : m_Width(std::max(width, 1u)), m_Height(std::max(height, 1u)) {
        glCreateVertexArrays(1, &m_VAO);   // core profile needs a VAO bound even with no vertex data
        Invalidate();
    }

    PostProcess::~PostProcess() {
        Destroy();
        glDeleteVertexArrays(1, &m_VAO);
    }

    void PostProcess::Destroy() {
        if (m_FBO)   glDeleteFramebuffers(1, &m_FBO);
        if (m_Tex)   glDeleteTextures(1, &m_Tex);
        if (m_AAFBO) glDeleteFramebuffers(1, &m_AAFBO);
        if (m_AATex) glDeleteTextures(1, &m_AATex);
        m_FBO = m_Tex = m_AAFBO = m_AATex = 0;
    }

    void PostProcess::Invalidate() {
        Destroy();

        auto make = [&](uint32_t& tex, uint32_t& fbo) {
            glCreateTextures(GL_TEXTURE_2D, 1, &tex);
            glTextureStorage2D(tex, 1, GL_RGBA8, (GLsizei)m_Width, (GLsizei)m_Height);
            glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

            glCreateFramebuffers(1, &fbo);
            glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, tex, 0);
            if (glCheckNamedFramebufferStatus(fbo, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                ENGINE_ERROR("Post-process framebuffer is incomplete");
            };
        make(m_Tex, m_FBO);
        make(m_AATex, m_AAFBO);
    }

    void PostProcess::Resize(uint32_t width, uint32_t height) {
        width = std::max(width, 1u);
        height = std::max(height, 1u);
        if (width == m_Width && height == m_Height) return;
        m_Width = width;
        m_Height = height;
        Invalidate();
    }

    void PostProcess::Apply(uint32_t hdr, uint32_t ao, uint32_t bloom, Shader& shader, const PostSettings& s) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_FBO);
        glViewport(0, 0, (GLsizei)m_Width, (GLsizei)m_Height);

        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);

        shader.Bind();
        shader.SetInt("u_Scene", 0);
        shader.SetInt("u_AO", 1);
        shader.SetInt("u_Bloom", 2);
        shader.SetFloat("u_Exposure", s.Exposure);
        shader.SetInt("u_ToneMap", s.ToneMap);
        shader.SetInt("u_Gamma", s.Gamma ? 1 : 0);

        shader.SetInt("u_UseAO", (s.AOEnabled && ao) ? 1 : 0);
        shader.SetFloat("u_AOStrength", s.AOStrength);
        shader.SetInt("u_AODebug", s.AODebug ? 1 : 0);
        shader.SetInt("u_UseBloom", (s.BloomEnabled && bloom) ? 1 : 0);
        shader.SetFloat("u_BloomIntensity", s.BloomIntensity);

        // Colour grading. White balance as channel gains that keep the brightness (so it only shifts the colour)
        glm::vec3 wb(1.0f + 0.2f * s.Temperature + 0.1f * s.Tint, 1.0f - 0.1f * s.Tint, 1.0f - 0.2f * s.Temperature + 0.1f * s.Tint);
        wb /= glm::dot(wb, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        shader.SetVec3("u_WhiteBalance", wb);
        shader.SetFloat("u_Contrast", std::max(s.Contrast, 0.01f));
        shader.SetFloat("u_Saturation", std::max(s.Saturation, 0.0f));
        shader.SetVec3("u_ShadowTint", s.ShadowTint);
        shader.SetVec3("u_HighlightTint", s.HighlightTint);
        shader.SetFloat("u_Vignette", std::clamp(s.Vignette, 0.0f, 1.0f));
        shader.SetFloat("u_Grain", std::max(s.Grain, 0.0f));
        shader.SetFloat("u_GrainSeed", (float)(m_Frame++ % 997));     // a new pattern every frame
        shader.SetFloat("u_Chromatic", std::clamp(s.Chromatic, 0.0f, 1.0f));
        shader.SetInt("u_ColorVision", std::clamp(s.ColorVision, 0, 3));
        shader.SetFloat("u_ColorVisionStrength", std::clamp(s.ColorVisionStrength, 0.0f, 1.0f));
        shader.SetInt("u_ColorVisionSimulate", s.ColorVisionSimulate ? 1 : 0);

        glBindTextureUnit(0, hdr);
        glBindTextureUnit(1, ao);       // 0 simply unbinds when the effect is off
        glBindTextureUnit(2, bloom);
        glBindVertexArray(m_VAO);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);

        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void PostProcess::ApplyFinal(Shader& fxaa, Shader& sharpen, bool useFXAA, float sharpenAmount) {
        m_UseAA = false;
        const bool doSharpen = sharpenAmount > 0.001f;
        if (!useFXAA && !doSharpen) return;

        glViewport(0, 0, (GLsizei)m_Width, (GLsizei)m_Height);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glBindVertexArray(m_VAO);
        auto pass = [&](Shader& shader) {      // read the current output, write the other target
            glBindFramebuffer(GL_FRAMEBUFFER, m_UseAA ? m_FBO : m_AAFBO);
            shader.Bind();
            shader.SetInt("u_Src", 0);
            glBindTextureUnit(0, m_UseAA ? m_AATex : m_Tex);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            m_UseAA = !m_UseAA;
        };
        if (useFXAA) pass(fxaa);
        if (doSharpen) {
            sharpen.Bind();
            sharpen.SetFloat("u_Sharpen", std::min(sharpenAmount, 1.0f));
            pass(sharpen);
        }
        glBindTextureUnit(0, 0);
        glBindVertexArray(0);
        glEnable(GL_DEPTH_TEST);
        glEnable(GL_CULL_FACE);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

} // namespace Engine