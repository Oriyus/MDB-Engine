#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <glm/glm.hpp>

namespace Engine {

    class Camera;
    class Shader;

    // Image-based lighting: bakes an HDR panorama (or a procedural sky) into the cubemaps
    // the lit shader needs, and draws the sky as the background.
    class Environment {
    public:
        explicit Environment(const std::string& shaderDir);   // folder with the .vert/.frag files, trailing slash
        ~Environment();

        Environment(const Environment&) = delete;
        Environment& operator=(const Environment&) = delete;

        bool LoadHDR(const std::string& path);   // Radiance .hdr, equirectangular
        bool UseProcedural();
        void ReloadSkyShader();

        // The physical sky (Scene::Sky, atmosphere.glsl): SetPhysical(&p) draws the background live from p every frame
        // (null = the baked cube again); BakePhysical bakes p into the cubes the ambient light comes from (a 256 px
        // source: about the cost of a frame). The sun disc in the bake is kept dim (reflections), the live one is bright.
        struct PhysicalSky {
            glm::vec3 SunDir{ 0.0f, 1.0f, 0.0f };   // towards the sun
            float Haze = 1.0f, Exposure = 1.0f, SunSize = 1.0f, Clouds = 0.0f, CloudDensity = 1.0f;
            glm::vec2 CloudWind{ 0.0f };            // metres a second
            float Time = 0.0f;
            bool Stars = true;
        };
        void SetPhysical(const PhysicalSky* p);
        bool Physical() const { return m_LivePhysical; }
        void BakePhysical(const PhysicalSky& p);
        uint64_t BakeCount() const { return m_BakeCount; }

        void DrawSkybox(const Camera& camera, float intensity) const;   // call after the scene, same framebuffer
        void BindLighting(uint32_t irradianceSlot, uint32_t prefilterSlot) const;

        bool  IsReady() const { return m_Irradiance != 0; }
        float PrefilterMaxLod() const { return (float)(kPrefilterLevels - 1); }

        std::string Name = "none";
        bool  Show = true;
        float Blur = 0.0f;               // background blur, as a mip level
        float RotationDegrees = 0.0f;    // spin the environment around Y (affects lighting and background)

    private:
        static constexpr uint32_t kEnvSize = 512;
        static constexpr uint32_t kEnvLevels = 10;       // 1 + log2(512)
        static constexpr uint32_t kIrradianceSize = 32;
        static constexpr uint32_t kPrefilterSize = 128;
        static constexpr uint32_t kPrefilterLevels = 5;

        void Bake(uint32_t equirectTexture, int mode, const PhysicalSky* phys = nullptr);   // mode 0 panorama, 1 procedural, 2 physical
        void DestroyMaps();
    public:
        static void SetSkyUniforms(Shader& s, const PhysicalSky& p);   // atmosphere.glsl's uniforms (also the clouds')
        uint32_t EnvCube() const { return m_Env; }                   // the baked sky (0 = none yet)
    private:

        std::string m_ShaderDir;
        std::unique_ptr<Shader> m_Sky;
        uint32_t m_VAO = 0;                      // core profile needs one bound, even with no vertex data
        uint32_t m_Env = 0, m_Irradiance = 0, m_Prefilter = 0, m_EnvSize = 0;
        std::unique_ptr<Shader> m_ToCube, m_IrradianceSh, m_PrefilterSh;   // the bake's (kept: physical skies bake often)
        PhysicalSky m_Live;
        bool m_LivePhysical = false;
        uint64_t m_BakeCount = 0;
    };

} // namespace Engine