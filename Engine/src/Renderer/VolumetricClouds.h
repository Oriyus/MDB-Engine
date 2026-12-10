#pragma once
#include "Renderer/Environment.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>

namespace Engine {

    class Camera;
    class Shader;
    class Scene;
    struct SkySettings;

    // Volumetric clouds (SkySettings::VolumetricClouds with the physical sky): a layer of cloud marched through at half
    // resolution and settled over frames, drawn over the sky with the cloud's own depth, and a top-down shadow map of
    // the sunlight they let through (lit.frag and the fog read it: cloud_shadow.glsl).
    //   - Shapes: two tiling noise volumes made on the GPU at first use (cloud_noise.frag: 64^3 Perlin-Worley + Worley
    //     octaves, 32^3 detail), so the web builds them too.
    //   - March (clouds.frag): up to Steps samples a ray (more towards the horizon), each lit through the cloud towards
    //     the sun (6 samples) with three octaves of scattering and the sky; jittered per pixel and frame.
    //   - Resolve (clouds_resolve.frag): blended into last frame's result, found by the cloud's distance, clamped to the
    //     neighbourhood. Composite (clouds_composite.frag): upsampled, ONE / SRC_ALPHA, depth = the cloud's.
    //   - Shadow (cloud_shadow.frag): ShadowSize texels over ShadowArea metres round the camera, every frame
    //     (Scene::CloudShadowAt reads it back, for tests).
    class VolumetricClouds {
    public:
        explicit VolumetricClouds(const std::string& shaderDir);
        ~VolumetricClouds();
        VolumetricClouds(const VolumetricClouds&) = delete;
        VolumetricClouds& operator=(const VolumetricClouds&) = delete;

        struct Frame {
            glm::vec3 SunDir{ 0.0f, 1.0f, 0.0f };   // towards the sun
            glm::vec2 Wind{ 0.0f };                 // metres a second
            float Time = 0.0f;                      // seconds (the wind clock)
            float Intensity = 1.0f;                 // the scene's ambient intensity (as the sky)
        };
        // The shadow map for this frame, into scene.CloudShadow* (call before the lit passes)
        void UpdateShadow(Scene& scene, const SkySettings& sky, const Frame& f, const glm::vec3& cameraPos);
        // March, resolve, then composite into the bound target (HDR, with its depth). camera: unjittered; view: the
        // jittered one drawn this frame. sky: the physical sky's uniforms (Environment::PhysicalSky), envCube: the baked
        // sky (ambient light on the clouds).
        void Render(const SkySettings& sky, const Frame& f, const Camera& camera, const Camera& view, uint32_t envCube,
                    uint32_t width, uint32_t height, const Environment::PhysicalSky& physicalSky);
        void ResetHistory() { m_HistoryValid = false; }
        void Reload();

        int Steps = 48;
        static constexpr int ShadowSize = 512;
        // metres the shadow map covers: 16 km at cloud size 1, less for smaller clouds (texels stay a fraction of a cloud)
        static float ShadowArea(const SkySettings& sky);
        static bool Active(const SkySettings& sky);

    private:
        void MakeNoise();
        void Resize(uint32_t w, uint32_t h);
        void SetCloudUniforms(Shader& s, const SkySettings& sky, const Frame& f) const;

        std::string m_ShaderDir;
        std::unique_ptr<Shader> m_Noise, m_March, m_Resolve, m_Composite, m_Shadow;
        uint32_t m_VAO = 0, m_FBO = 0;              // m_FBO: the march (light + distance)
        uint32_t m_HistoryFBO[2] = { 0, 0 };        // the resolve into each history texture
        uint32_t m_Shape = 0, m_Detail = 0;
        uint32_t m_Light = 0, m_Dist = 0, m_History[2] = { 0, 0 };
        uint32_t m_ShadowTex = 0, m_ShadowFBO = 0;
        uint32_t m_Width = 0, m_Height = 0;
        int m_HistoryIndex = 0;
        bool m_HistoryValid = false;
        glm::mat4 m_PrevViewProj{ 1.0f };
        uint32_t m_Frame = 0;
    };

} // namespace Engine
