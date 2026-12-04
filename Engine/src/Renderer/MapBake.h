#pragma once
#include <glm/glm.hpp>
#include <string>

namespace Engine {

    class Scene;
    class SceneRenderer;

    // Draws a level from straight above into a picture (the minimap's, Scene::Map): `pixels` square over `size` metres
    // round `center` (x, z), north (-Z) up and +X right, written as a PNG (`file`, absolute; folders made). Uses the
    // renderer the app already has: a camera high above with a 2 degree lens (all but orthographic: a 20 m tall house
    // is drawn 0.7% bigger than the ground) for two frames, without TAA, grain, vignette, volumetric fog, clouds, the
    // grid or the selection; sun shadows in one cascade over the whole view. Where nothing was drawn the picture is
    // clear (alpha from depth; desktop only, the web writes it opaque). Returns "" when written, else what went wrong.
    // The renderer's next frame goes back to the app's camera (its temporal history is reset).
    // A dark level is brightened (the drawn pixels' average lifted to a middle grey, at most 4x).
    std::string BakeLevelMap(SceneRenderer& renderer, Scene& scene, const std::string& file, const glm::vec2& center,
                             float size, int pixels);

} // namespace Engine
