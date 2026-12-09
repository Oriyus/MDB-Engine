#include "Renderer/Environment.h"
#include "Renderer/Camera.h"
#include "Renderer/Shader.h"
#include "Core/Log.h"
#include "RHI/Gfx.h"

#include <glad/glad.h>
#include <glm/gtc/matrix_transform.hpp>
#include <stb_image.h>      // implementation is compiled in Texture.cpp
#include <algorithm>

namespace Engine {

    static uint32_t MakeCube(uint32_t size, uint32_t levels) {
        Gfx::TextureDesc d;
        d.Type = Gfx::TextureType::Cube;
        d.Fmt = Gfx::Format::RGBA16F;
        d.Width = d.Height = size;
        d.Layers = 6;
        d.Levels = levels;
        const uint32_t t = Gfx::CreateTexture(d);
        Gfx::SamplerDesc s;
        s.Mipmaps = levels > 1;
        s.U = s.V = s.W = Gfx::Wrap::Clamp;
        Gfx::SetSampler(t, s);
        return t;
    }

    Environment::Environment(const std::string& shaderDir) : m_ShaderDir(shaderDir) {
        m_VAO = Gfx::CreateVertexArray();
        if (Gfx::IsGL()) glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);   // filter across cube edges (needed by blurred mips)
        m_Sky = std::make_unique<Shader>(shaderDir + "sky.vert", shaderDir + "sky.frag");
    }

    Environment::~Environment() {
        DestroyMaps();
        Gfx::DeleteVertexArray(m_VAO);
    }

    void Environment::DestroyMaps() {
        if (m_Env)        Gfx::DeleteTexture(m_Env);
        if (m_Irradiance) Gfx::DeleteTexture(m_Irradiance);
        if (m_Prefilter)  Gfx::DeleteTexture(m_Prefilter);
        m_Env = m_Irradiance = m_Prefilter = 0;
    }

    void Environment::ReloadSkyShader() {
        m_Sky->Reload();
        if (m_ToCube) m_ToCube->Reload();
        if (m_IrradianceSh) m_IrradianceSh->Reload();
        if (m_PrefilterSh) m_PrefilterSh->Reload();
    }

    void Environment::SetSkyUniforms(Shader& s, const PhysicalSky& p) {
        s.SetVec3("u_SunDir", glm::normalize(p.SunDir));
        s.SetFloat("u_Haze", std::max(p.Haze, 0.0f));
        s.SetFloat("u_SkyExposure", std::max(p.Exposure, 0.0f));
        s.SetFloat("u_SunSize", p.SunSize);
        s.SetFloat("u_Clouds", std::clamp(p.Clouds, 0.0f, 1.0f));
        s.SetFloat("u_CloudDensity", p.CloudDensity);
        s.SetVec2("u_CloudWind", p.CloudWind);
        s.SetFloat("u_SkyTime", p.Time);
        s.SetInt("u_Stars", p.Stars ? 1 : 0);
    }

    void Environment::SetPhysical(const PhysicalSky* p) {
        m_LivePhysical = p != nullptr;
        if (p) m_Live = *p;
    }

    void Environment::BakePhysical(const PhysicalSky& p) {
        Bake(0, 2, &p);
        Name = "Physical sky";
    }

    bool Environment::UseProcedural() {
        Bake(0, 1);
        Name = "Procedural sky";
        return true;
    }

    bool Environment::LoadHDR(const std::string& path) {
        stbi_set_flip_vertically_on_load(false);      // panoramas are stored top row = straight up
        int w = 0, h = 0, channels = 0;
        float* pixels = stbi_loadf(path.c_str(), &w, &h, &channels, 3);
        if (!pixels) {
            ENGINE_ERROR("Failed to load environment '{}' (must be a Radiance .hdr file)", path);
            return false;
        }

        // Half floats overflow above 65504, and a real sun in a panorama can exceed that
        const size_t count = (size_t)w * h * 3;
        for (size_t i = 0; i < count; i++) pixels[i] = std::min(pixels[i], 60000.0f);

        Gfx::TextureDesc td;
        td.Fmt = Gfx::Format::RGBA16F;
        td.Width = (uint32_t)w; td.Height = (uint32_t)h;
        const uint32_t tex = Gfx::CreateTexture(td);
        Gfx::UploadTexture(tex, 0, 0, 0, 0, (uint32_t)w, (uint32_t)h, 1, Gfx::Format::RGB32F, pixels, count * sizeof(float));
        Gfx::SamplerDesc ts;
        ts.Mipmaps = false;
        ts.U = Gfx::Wrap::Repeat; ts.V = Gfx::Wrap::Clamp;
        Gfx::SetSampler(tex, ts);
        stbi_image_free(pixels);

        Bake(tex, 0);
        Gfx::DeleteTexture(tex);

        const size_t slash = path.find_last_of("/\\");
        Name = slash == std::string::npos ? path : path.substr(slash + 1);
        ENGINE_INFO("Environment '{}' baked ({}x{} source)", Name, w, h);
        return true;
    }

    void Environment::Bake(uint32_t equirect, int mode, const PhysicalSky* phys) {
        // The physical sky is smooth: a 256 px source is plenty, and it is baked again as the sun moves
        const uint32_t envSize = mode == 2 ? 256u : kEnvSize;
        if (envSize != m_EnvSize || !m_Env) {
            DestroyMaps();
            uint32_t levels = 1;
            while ((envSize >> levels) > 0) levels++;
            m_Env = MakeCube(envSize, levels);
            m_Irradiance = MakeCube(kIrradianceSize, 1);
            m_Prefilter = MakeCube(kPrefilterSize, kPrefilterLevels);
            m_EnvSize = envSize;
        }
        m_BakeCount++;

        const std::string vs = m_ShaderDir + "cubebake.vert";
        if (!m_ToCube) {
            m_ToCube = std::make_unique<Shader>(vs, m_ShaderDir + "equirect.frag");
            m_IrradianceSh = std::make_unique<Shader>(vs, m_ShaderDir + "irradiance.frag");
            m_PrefilterSh = std::make_unique<Shader>(vs, m_ShaderDir + "prefilter.frag");
        }
        Shader& toCube = *m_ToCube;
        Shader& irradiance = *m_IrradianceSh;
        Shader& prefilter = *m_PrefilterSh;

        GLint viewport[4] = { 0, 0, 0, 0 };
        if (Gfx::IsGL()) glGetIntegerv(GL_VIEWPORT, viewport);   // (Vulkan: the caller sets its own afterwards)
        Gfx::SetDepthTest(false);
        Gfx::SetCull(Gfx::Cull::None);

        const uint32_t fbo = Gfx::CreateFramebuffer();
        Gfx::FramebufferDrawBuffers(fbo, 1);
        Gfx::BindFramebuffer(fbo);
        Gfx::BindVertexArray(m_VAO);

        // Render a fullscreen triangle into each of the 6 faces of one mip level
        auto pass = [&](Shader& sh, uint32_t tex, uint32_t level, uint32_t size) {
            Gfx::Viewport(0, 0, (int)size, (int)size);
            for (uint32_t face = 0; face < 6; face++) {
                Gfx::FramebufferTexture(fbo, 0, tex, level, (int)face);
                sh.SetInt("u_Face", (int)face);
                Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
            }
            };

        // 1) panorama (or procedural sky) -> environment cubemap
        toCube.Bind();
        toCube.SetInt("u_Equirect", 0);
        toCube.SetInt("u_Procedural", mode);
        if (mode == 2 && phys) {
            SetSkyUniforms(toCube, *phys);
            toCube.SetFloat("u_EnvRot", glm::radians(RotationDegrees));   // baked turned back: lit.frag turns it again
        }
        if (equirect) Gfx::BindTexture(0, equirect);
        pass(toCube, m_Env, 0, envSize);
        Gfx::GenerateMipmaps(m_Env);

        // 2) environment -> diffuse irradiance
        irradiance.Bind();
        irradiance.SetInt("u_Env", 0);
        irradiance.SetFloat("u_Step", mode == 2 ? 0.07f : 0.0f);   // a smooth sky: fewer samples (0 = the default 0.04)
        irradiance.SetFloat("u_SourceLod", mode == 2 ? 3.0f : 0.0f);
        Gfx::BindTexture(0, m_Env);
        pass(irradiance, m_Irradiance, 0, kIrradianceSize);

        // 3) environment -> specular prefilter, one roughness per mip level
        prefilter.Bind();
        prefilter.SetInt("u_Env", 0);
        prefilter.SetFloat("u_Resolution", (float)envSize);
        prefilter.SetFloat("u_SourceLod", 0.0f);
        prefilter.SetInt("u_Samples", mode == 2 ? 256 : 0);
        for (uint32_t mip = 0; mip < kPrefilterLevels; mip++) {
            prefilter.SetFloat("u_Roughness", (float)mip / (float)(kPrefilterLevels - 1));
            pass(prefilter, m_Prefilter, mip, kPrefilterSize >> mip);
        }

        Gfx::BindTexture(0, 0);
        Gfx::BindVertexArray(0);
        Gfx::BindFramebuffer(0);
        Gfx::DeleteFramebuffer(fbo);
        Gfx::SetDepthTest(true);
        Gfx::SetCull(Gfx::Cull::Back);
        if (viewport[2] > 0) Gfx::Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    }

    void Environment::BindLighting(uint32_t irradianceSlot, uint32_t prefilterSlot) const {
        Gfx::BindTexture(irradianceSlot, m_Irradiance);
        Gfx::BindTexture(prefilterSlot, m_Prefilter);
    }

    void Environment::DrawSkybox(const Camera& camera, float intensity) const {
        if (!Show || !m_Env) return;

        m_Sky->Bind();
        m_Sky->SetMat4("u_InvViewProj", glm::inverse(camera.GetViewProjection()));
        m_Sky->SetVec3("u_CamPos", camera.Position);
        m_Sky->SetInt("u_Env", 0);
        m_Sky->SetFloat("u_Lod", Blur);
        m_Sky->SetFloat("u_Intensity", intensity);
        m_Sky->SetFloat("u_EnvRot", glm::radians(RotationDegrees));
        m_Sky->SetInt("u_Physical", m_LivePhysical ? 1 : 0);
        if (m_LivePhysical) SetSkyUniforms(*m_Sky, m_Live);

        Gfx::BindTexture(0, m_Env);
        Gfx::SetCull(Gfx::Cull::None);
        Gfx::SetDepthWrite(false);          // the sky never writes depth
        Gfx::SetDepthFunc(Gfx::Compare::LessEqual);         // but passes where depth is still the cleared 1.0
        Gfx::BindVertexArray(m_VAO);
        Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 3);
        Gfx::BindVertexArray(0);
        Gfx::SetDepthFunc(Gfx::Compare::Less);
        Gfx::SetDepthWrite(true);
        Gfx::SetCull(Gfx::Cull::Back);
        Gfx::BindTexture(0, 0);
    }

} // namespace Engine