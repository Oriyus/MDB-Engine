#pragma once
#include "Scene/Decal.h"
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Engine {

    class Camera;
    class Shader;

    // The light normal-mapped decals shade their relief with: the sun's direction (the way its light travels) and its
    // brightness against the sky's (0 = sky light only)
    struct DecalLight { glm::vec3 SunDir{ 0.0f, -1.0f, 0.0f }; float Sun = 0.0f; };

    // Draws Scene::Decals over the colour target that is bound (the HDR framebuffer), after the opaque
    // scene: one instanced draw per texture, each decal a box whose pixels are projected from the depth
    // buffer (Shaders/decal.*). Blended over the scene, no depth writes, the entity-ID target untouched.
    class DecalRenderer {
    public:
        DecalRenderer();
        ~DecalRenderer();
        DecalRenderer(const DecalRenderer&) = delete;
        DecalRenderer& operator=(const DecalRenderer&) = delete;

        using Light = DecalLight;
        // depthCopy: a texture holding the scene depth (not the attached one: sampling that is a feedback loop).
        // opaqueDepth != 0: the glass pass: depthCopy holds the see-through surfaces' depth and only pixels where one is
        // in front of the opaque scene take the decals
        void Render(const std::vector<Decal>& decals, const Camera& camera, uint32_t depthCopy,
            uint32_t width, uint32_t height, Shader& shader, const Light& light = {}, uint32_t opaqueDepth = 0);

    private:
        uint32_t m_Buffer = 0, m_VAO = 0;
        size_t m_Capacity = 0;
    };

} // namespace Engine
