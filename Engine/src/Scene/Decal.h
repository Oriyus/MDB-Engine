#pragma once
#include <glm/glm.hpp>
#include <memory>

namespace Engine {

    class Texture2D;

    // A shape projected down onto whatever is under it (ground, steps, ramps): target circles, area
    // templates, movement ranges, path markers. Scripts add them every frame (decal.draw, like ui.*);
    // SceneRenderer draws them after the opaque scene by rebuilding each pixel's world position from the
    // depth buffer and keeping the pixels inside the decal's box.
    struct Decal {
        enum class Shape { Circle, Square, Texture };
        glm::vec3 Position{ 0.0f };        // the centre of the box (on the ground)
        glm::vec3 Size{ 1.0f };            // box: width (x), height (y, how far up / down it reaches), depth (z)
        float Yaw = 0.0f;                  // radians, about the world up axis
        Shape Kind = Shape::Circle;
        glm::vec3 Color{ 1.0f };           // sRGB, like every colour picker
        float Alpha = 0.6f;
        float Thickness = 0.0f;            // 0 = filled; > 0 = an outline this wide (fraction of the half size)
        float Fill = 0.0f;                 // outlines: the inside's alpha, as a fraction of Alpha
        float Softness = 0.04f;            // edge blur (fraction of the half size)
        float Emission = 1.0f;             // brightness (> 1 glows with bloom)
        std::shared_ptr<Texture2D> Texture; // Shape::Texture: its alpha is the shape, its colour tints
        // A tangent-space normal map (linear; +X along the box's X, green up the image = the box's -Z, as the texture
        // shows): the surface under the decal is shaded as if bent by it (relief), its colour drawn over that. With
        // Alpha 0 the decal is only the relief (cracks, dents).
        std::shared_ptr<Texture2D> NormalMap;
        float NormalStrength = 1.0f;
        bool OnGlass = false;              // also projected onto see-through surfaces in its box (an extra depth pass)
        // Decal components: the unit box -> world (any rotation and scale, Size already in it); when set (Box[3][3] == 1)
        // it replaces Position / Yaw / Size
        glm::mat4 Box{ 0.0f };
    };

} // namespace Engine
