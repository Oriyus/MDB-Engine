#pragma once
// Splines (SplineComponent) and what is built along them (RoadComponent: roads and rivers).
// A spline is a centripetal Catmull-Rom curve through every point (it never overshoots into loops at sharp turns),
// sampled into a polyline with the distance along it at each sample. Open splines end at their first and last points;
// closed ones join the last point back to the first.
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace Engine {

    class Scene;
    struct SplineComponent;
    struct RoadComponent;
    enum class RoadKind : uint8_t;

    struct SplineSample {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Tangent{ 0.0f, 0.0f, 1.0f };   // unit length, along the curve's direction
        float Distance = 0.0f;                    // metres from the start
    };
    struct SplineCurve {
        std::vector<SplineSample> Samples;        // about every 0.25 m (at least 4 per segment, at most 64)
        float Length = 0.0f;
        bool Closed = false;
        glm::vec3 Min{ 0.0f }, Max{ 0.0f };       // bounds of the samples
    };

    uint64_t SplineHash(const SplineComponent& s);
    // The curve in the spline's own space (cached in the component; made again when the points change)
    const SplineCurve& SplineCurveOf(SplineComponent& s);
    // The same curve placed in the world (distances measured there, so scale counts)
    SplineCurve SplineInWorld(const SplineCurve& local, const glm::mat4& world);
    const SplineCurve& SplineWorldCurve(Scene& scene, entt::entity e);   // cached in the component; empty without one

    // The point `distance` metres along (clamped to the ends; a closed curve wraps), interpolated between samples
    SplineSample SplineAt(const SplineCurve& c, float distance);

    struct SplineHit {
        float Distance = 0.0f;                    // along the curve
        glm::vec3 Point{ 0.0f };                  // the nearest point on it
        glm::vec3 Tangent{ 0.0f, 0.0f, 1.0f };
        float Gap = 0.0f;                         // how far p is from it (horizontally if asked)
        float Offset = 0.0f;                      // signed horizontal distance across: + = to the right of the tangent
    };
    // The curve's nearest point to p. horizontal: measured in X / Z only (columns: rivers, carving, roads).
    bool SplineClosest(const SplineCurve& c, const glm::vec3& p, SplineHit& out, bool horizontal = false);

    // Right of a tangent on the ground (+Y up): facing +Z, that is -X
    glm::vec3 SplineRight(const glm::vec3& tangent);

    const char* RoadKindName(RoadKind k);
    bool RoadKindFromName(const std::string& n, RoadKind& out);

    // Shapes every terrain under the road / river (or only `terrain`) to it: a road's width at the curve's height, a
    // river's channel Depth deep with banks a little over its surface, blending back to the ground over Falloff.
    // Terrain data shared with snapshots (undo, Play) is copied first. Returns how many height samples changed.
    int CarveTerrain(Scene& scene, entt::entity road, entt::entity terrain = entt::null);

    // A river's surface over a world point: in its width (the curve's column), within its depth and at most `above`
    // over the surface (anyHeight: any height). surfaceY without waves, current = Flow along the curve.
    bool RiverAt(Scene& scene, entt::entity e, const glm::vec3& p, float above, bool anyHeight,
                 float& surfaceY, float& bottomY, glm::vec3& current, float& area);

} // namespace Engine
