// The physical sky (Scene::Sky, Environment's physical mode): single scattering in an earth-like atmosphere (Nishita
// 1993: Rayleigh + Mie, exponential densities, 16 view samples x 6 light samples), the sun disc through it, a cloud
// layer 2 km up drifting with the wind, and at night the moon and stars. Used by sky.frag (drawn live each frame) and
// equirect.frag (baked into the environment cube the ambient light comes from). Scene/Sky.cpp repeats the
// transmittance on the CPU for the sun light's colour. Distances in metres, directions in world space.

const float kAtmoPi = 3.14159265359;
const float kEarthR = 6360e3, kAtmoR = 6420e3, kHR = 8000.0, kHM = 1200.0;
const vec3  kBetaR = vec3(5.8e-6, 13.5e-6, 33.1e-6);
const float kBetaM = 21e-6;
const float kSunE = 20.0;                 // sunlight entering the atmosphere
const float kEyeHeight = 200.0;          // the sky seen from a little up: the ground horizon is far enough (50 km) to be hazy
const float kSkyScale = 0.6;              // brings the sky to the engine's light scale (a noon zenith ~0.4 blue; the sun light ~3)

uniform vec3  u_SunDir;                   // towards the sun
uniform float u_Haze;
uniform float u_SkyExposure;
uniform float u_SunSize;
uniform float u_Clouds;
uniform float u_CloudDensity;
uniform vec2  u_CloudWind;                // drift in metres / s (the scene wind x cloud speed)
uniform float u_SkyTime;                  // seconds (the wind clock)
uniform int   u_Stars;

vec2 AtmoRaySphere(vec3 o, vec3 d, float r) {
    float l = length(o);
    float b = dot(o, d), c = (l - r) * (l + r), h = b * b - c;   // (not dot(o, o) - r * r: it cancels to noise near the ground)
    if (h < 0.0) return vec2(-1.0, -1.0);
    h = sqrt(h);
    return vec2(-b - h, -b + h);
}

vec2 AtmoDepthToTop(vec3 p, vec3 d) {
    float t = AtmoRaySphere(p, d, kAtmoR).y;
    float ds = t / 6.0;
    vec2 od = vec2(0.0);
    for (int i = 0; i < 6; i++) {
        float h = length(p + d * (ds * (float(i) + 0.5))) - kEarthR;
        od += exp(-vec2(h / kHR, h / kHM)) * ds;
    }
    return od;
}

vec3 AtmoTransmittance(vec3 p, vec3 d) {
    if (AtmoRaySphere(p, d, kEarthR).x > 0.0) return vec3(0.0);   // the planet is in the way
    vec2 od = AtmoDepthToTop(p, d);
    return exp(-(kBetaR * od.x + kBetaM * 1.1 * u_Haze * od.y));
}

// Light scattered towards the eye along a ray above the ground (no sun disc), on the engine's scale
vec3 AtmosphereRay(vec3 dir, vec3 sun) {
    vec3 o = vec3(0.0, kEarthR + kEyeHeight, 0.0);
    float tmax = AtmoRaySphere(o, dir, kAtmoR).y;
    float tg = AtmoRaySphere(o, dir, kEarthR).x;
    if (tg > 0.0) tmax = tg;
    const int N = 16;
    // samples spaced quadratically: dense near the eye, where the air is thick (even steps left a yellow band at the horizon)
    vec3 sumR = vec3(0.0), sumM = vec3(0.0);
    vec2 od = vec2(0.0);
    float mu = dot(dir, sun);
    float phR = 3.0 / (16.0 * kAtmoPi) * (1.0 + mu * mu);
    const float g = 0.76;
    float phM = 3.0 / (8.0 * kAtmoPi) * ((1.0 - g * g) * (1.0 + mu * mu)) / ((2.0 + g * g) * pow(1.0 + g * g - 2.0 * g * mu, 1.5));
    for (int i = 0; i < N; i++) {
        float t0 = tmax * float(i * i) / float(N * N), t1 = tmax * float((i + 1) * (i + 1)) / float(N * N);
        float ds = t1 - t0;
        vec3 p = o + dir * (0.5 * (t0 + t1));
        float h = length(p) - kEarthR;
        vec2 hd = exp(-vec2(h / kHR, h / kHM)) * ds;
        od += hd;
        if (AtmoRaySphere(p, sun, kEarthR).x > 0.0) continue;        // in the planet's shadow
        vec2 ol = AtmoDepthToTop(p, sun);
        vec3 att = exp(-(kBetaR * (od.x + ol.x) + kBetaM * 1.1 * u_Haze * (od.y + ol.y)));
        sumR += att * hd.x;
        sumM += att * hd.y;
    }
    vec3 c = kSunE * (sumR * kBetaR * phR + sumM * kBetaM * u_Haze * phM);
    return c * kSkyScale * u_SkyExposure + vec3(0.0006, 0.0009, 0.0016);   // a faint night glow, never pitch black
}

// Along any dir: below the horizon the horizon's haze fades into a ground lit by the sun and the sky (a level's floor
// rarely reaches the true horizon, and the real one is only a few kilometres of air away: a dark band)
vec3 AtmosphereScatter(vec3 dir, vec3 sun) {
    if (dir.y >= 0.0) return AtmosphereRay(dir, sun);
    vec3 level = normalize(vec3(dir.x, 0.0, dir.z) + vec3(0.0, 1e-3, 0.0));
    vec3 horizon = AtmosphereRay(level, sun);
    vec3 o = vec3(0.0, kEarthR + kEyeHeight, 0.0);
    vec3 albedo = vec3(0.16, 0.14, 0.11);
    vec3 ground = albedo * (kSunE * 0.05 * max(sun.y, 0.0) * AtmoTransmittance(o, sun) + kSunE * 0.006 * smoothstep(-0.1, 0.1, sun.y))
                * kSkyScale * u_SkyExposure + vec3(0.0004, 0.0005, 0.0007);
    return mix(horizon, ground, smoothstep(0.0, 0.3, -dir.y));
}

float AtmoHash(vec3 p) { return fract(sin(dot(p, vec3(12.9898, 78.233, 37.719))) * 43758.5453); }
float AtmoHash2(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float AtmoNoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(AtmoHash2(i), AtmoHash2(i + vec2(1, 0)), f.x), mix(AtmoHash2(i + vec2(0, 1)), AtmoHash2(i + vec2(1, 1)), f.x), f.y);
}
float AtmoFbm(vec2 p) {
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 5; i++) { v += a * AtmoNoise(p); p = p * 2.03 + vec2(17.1, 9.3); a *= 0.5; }
    return v;
}

// The cloud layer along dir: rgb = its light, a = cover (0 = clear)
vec4 AtmosphereClouds(vec3 dir, vec3 sun) {
    if (u_Clouds <= 0.0 || dir.y < 0.01) return vec4(0.0);
    float t = 2000.0 / dir.y;
    vec2 p = dir.xz * t + u_CloudWind * u_SkyTime;
    float n = AtmoFbm(p / 1800.0);
    float edge = 1.0 - u_Clouds * 0.75;
    float a = smoothstep(edge, edge + 0.22, n) * clamp(u_CloudDensity, 0.0, 2.0);
    a = clamp(a, 0.0, 1.0) * smoothstep(0.01, 0.12, dir.y);
    if (a <= 0.0) return vec4(0.0);
    vec3 o = vec3(0.0, kEarthR + 2000.0, 0.0);
    vec3 sunLight = kSunE * AtmoTransmittance(o, sun) * kSkyScale * u_SkyExposure;
    float mu = dot(dir, sun);
    float forward = 0.6 + 0.9 * pow(max(mu, 0.0), 8.0);            // silver lining towards the sun
#ifdef ATMO_SKY_FROM_ENV
    vec3 skyLight = textureLod(u_Env, vec3(0.0, 1.0, 0.0), 5.0).rgb * 1.6;   // the live sky: the baked cube has it (no second scatter a pixel)
#else
    vec3 skyLight = AtmosphereScatter(vec3(0.0, 1.0, 0.0), sun) * 1.6;
#endif
    vec3 lit = sunLight * 0.09 * forward * (1.0 - 0.55 * a) + skyLight;
    return vec4(lit, a);
}

// The sun disc's light along dir (0 off the disc); limit caps it (the bake keeps it small)
vec3 AtmosphereSunDisc(vec3 dir, vec3 sun, float limit) {
    float r = 0.0046 * max(u_SunSize, 0.05);
    float c = dot(dir, sun);
    float edge = cos(r);
    if (c < cos(r * 1.15)) return vec3(0.0);
    float limb = smoothstep(cos(r * 1.15), edge, c);
    vec3 o = vec3(0.0, kEarthR + kEyeHeight, 0.0);
    return min(AtmoTransmittance(o, sun) * kSunE * 60.0 * kSkyScale * u_SkyExposure, vec3(limit)) * limb;
}

// Moon and stars (night only)
vec3 AtmosphereNight(vec3 dir, vec3 sun) {
    if (u_Stars == 0 || dir.y < 0.0) return vec3(0.0);
    float night = 1.0 - smoothstep(-0.12, 0.02, sun.y);
    if (night <= 0.0) return vec3(0.0);
    vec3 moon = -sun;
    vec3 c = vec3(0.0);
    float m = dot(dir, moon);
    if (m > cos(0.012)) c += vec3(0.55, 0.58, 0.62) * smoothstep(cos(0.012), cos(0.010), m);
    c += vec3(0.02, 0.025, 0.035) * pow(max(m, 0.0), 300.0);         // its glow
    vec3 cell = floor(dir * 260.0);
    float h = AtmoHash(cell);
    if (h > 0.9965) {
        vec3 centre = (cell + 0.5) / 260.0;
        float d = length(normalize(dir) - normalize(centre)) * 260.0;
        float tw = 0.7 + 0.3 * sin(u_SkyTime * 3.0 + h * 400.0);
        c += vec3(0.9, 0.95, 1.0) * (h - 0.9965) / 0.0035 * 0.5 * tw * smoothstep(0.5, 0.1, d);
    }
    return c * night * smoothstep(0.0, 0.08, dir.y);
}

// Everything the eye sees along dir; sunLimit caps the disc (the bake: small, the live sky: bright)
vec3 PhysicalSky(vec3 dir, float sunLimit) {
    vec3 sun = normalize(u_SunDir);
    vec3 c = AtmosphereScatter(dir, sun);
    vec3 behind = AtmosphereSunDisc(dir, sun, sunLimit) + AtmosphereNight(dir, sun);
    vec4 cl = AtmosphereClouds(dir, sun);
    return mix(c + behind, cl.rgb, cl.a);
}
