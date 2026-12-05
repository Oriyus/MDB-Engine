#pragma once
// Bodies of water (WaterComponent) on the CPU: the surface the physics floats things on, matching what the water
// material draws (the shader graph's Waves node, sg_waves in ShaderGraph.cpp, ported here line for line).
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Engine {

    class Scene;
    struct WaterComponent;

    // Four directional sine waves (sg_waves with no pixel footprint): x = height (metres above the still surface),
    // y / z = its slope along world X / Z, at world x, z and time t (Scene::WindTime: the shaders' Time)
    glm::vec3 WaterWaves(const WaterComponent& w, const glm::vec2& p, float t);

    // A water's box in the world: placement without scale (position + turn), half extents in metres
    struct WaterBox {
        glm::mat4 World{ 1.0f }, Inverse{ 1.0f };
        glm::vec3 Half{ 0.0f };        // half width (x), depth (y, the whole of it), half length (z)
    };
    WaterBox WaterBoxOf(Scene& scene, entt::entity e);

    struct WaterSample {
        entt::entity Water = entt::null;
        float SurfaceY = 0.0f;         // world height of the surface over the point (waves included)
        float Depth = 0.0f;            // how far the point is below it (negative: above)
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };   // the surface's (waves)
        glm::vec3 Surface{ 0.0f };     // the surface point over it
        glm::vec3 Current{ 0.0f };     // how the water moves there (world m/s): the water's Current, plus a river's flow
    };
    // The water whose column holds the world point: inside its width and length (a river: its width along its
    // spline, Scene/Spline RiverAt), above its bottom and at most `above`
    // metres over its surface. The smallest such water if several overlap. False if none.
    // anyHeight: the column only (a point at any height over or under it)
    bool WaterAt(Scene& scene, const glm::vec3& p, WaterSample& out, float above = 0.0f, bool anyHeight = false);

    // Copies each water's waves from its material (FollowMaterial): the graph material's Direction, Wavelength,
    // Wave height and Speed params where the material sets them (else the component keeps its own: the Water graph's
    // defaults). Physics calls it every frame.
    void SyncWaterWaves(Scene& scene);

} // namespace Engine
