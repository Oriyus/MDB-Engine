#pragma once
#include <glm/glm.hpp>

namespace Engine {

    class Scene;

    // The physical sky and the time of day (Scene::Sky, saved as the "sky" settings section when not default; Scene
    // Settings > Sky and Time of Day; Lua scene.sky{}).
    //
    // **Physical sky** (Physical): instead of the panorama or the old procedural gradient, the sky is single scattering in
    // an earth-like atmosphere (Rayleigh + Mie, EngineAssets/Shaders/atmosphere.glsl) lit by the scene's sun light: it
    // turns orange at sunset and dark blue at dusk by itself. The background is drawn live each frame (the sun disc,
    // the clouds drifting with the scene wind, the moon and stars at night); the ambient light (IBL) is re-baked from it
    // when the sun has moved more than a degree and a half (at most 4 times a second) or a setting changed.
    //
    // **Time of day** (TimeOfDay): the first Directional Light is placed by the clock: Hour (0..24), Latitude and
    // DayOfYear give the sun's path (east = +X, north = -Z, turned by North degrees), its colour is the sunlight left after
    // the atmosphere, its brightness fades out at the horizon, and at night the light becomes the moon (opposite the
    // sun, MoonIntensity, bluish). During Play the clock runs: a whole day takes DayMinutes real minutes (0 = stopped).
    struct SkySettings {
        bool  Physical = false;
        float Haze = 1.0f;            // aerosols (Mie density): 1 = a clear day, 4 = hazy, 0.2 = very clean
        float Exposure = 1.0f;        // the sky's brightness
        float SunSize = 1.0f;         // the sun disc (x the real 0.53 degrees)
        float Clouds = 0.0f;          // cover 0..1 (a cloud layer 2 km up; 0 = none)
        float CloudDensity = 1.0f;    // how thick they look
        float CloudSpeed = 1.0f;      // drift along the scene wind (x Wind.Speed)
        bool  Stars = true;           // stars and the moon at night
        // Volumetric clouds (Renderer/VolumetricClouds): instead of the flat layer, clouds marched through a layer of air
        // CloudBottom .. + CloudThickness metres up (Clouds = cover, CloudDensity = how dense), lit by the sun through
        // themselves, casting moving shadows on the ground (CloudShadows = how dark, 0 = none)
        bool  VolumetricClouds = false;
        float CloudBottom = 1500.0f;
        float CloudThickness = 1500.0f;
        float CloudScale = 1.0f;      // the size of the cloud shapes (1: they repeat every 14 km)
        float CloudShadows = 0.75f;

        bool  TimeOfDay = false;
        float Hour = 14.0f;           // 0..24
        float DayMinutes = 0.0f;      // real minutes a whole day takes during Play (0 = the clock stands)
        float Latitude = 45.0f;       // degrees north
        float DayOfYear = 172.0f;     // 1..365 (172: midsummer, the sun highest)
        float North = 0.0f;           // degrees: turns the sun's path about Y
        float SunIntensity = 3.0f;    // the light at noon (overhead, through clean air)
        float MoonIntensity = 0.06f;

        bool operator==(const SkySettings&) const = default;
    };

    // Unit vector towards the sun at s.Hour (world space)
    glm::vec3 SkySunDirection(const SkySettings& s);
    // The share of sunlight that reaches the ground from direction toSun (r, g, b), the same model as the shader
    glm::vec3 SkyTransmittance(const glm::vec3& toSun, float haze);
    // Place the scene's first Directional Light for the time of day (when s.TimeOfDay): its rotation, colour and
    // intensity. Returns false when the scene has no Directional Light.
    bool ApplyTimeOfDay(Scene& scene, const SkySettings& s);
    // Advance the clock by dt real seconds (Play; DayMinutes 0 = nothing)
    void AdvanceTimeOfDay(SkySettings& s, float dt);

} // namespace Engine
