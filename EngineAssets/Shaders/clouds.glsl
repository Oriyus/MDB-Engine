// Volumetric clouds' density (Scene::Sky with volumetric clouds; Renderer/VolumetricClouds): a layer between
// u_CloudLayer.x and .x + .y metres above y = 0, shaped by two tiling noise volumes (cloud_noise.frag) drifting with the
// wind. Used by the ray march (clouds.frag), the cloud shadow map (cloud_shadow.frag).

uniform highp sampler3D u_CloudShape;    // 64^3: R Perlin-Worley, GBA Worley octaves
uniform highp sampler3D u_CloudDetail;   // 32^3: RGB Worley octaves
uniform vec4 u_CloudLayer;               // bottom (m), thickness (m), coverage 0..1, density
uniform vec4 u_CloudMove;                // wind offset x, z (m), feature size (x 1 = shapes repeat every 14 km), time (s)

float CloudRemap(float v, float a, float b, float c, float d) { return c + (v - a) / max(b - a, 1e-4) * (d - c); }

// 0..1 through the layer (outside: < 0 or > 1)
float CloudHeight(vec3 p) { return (p.y - u_CloudLayer.x) / max(u_CloudLayer.y, 1.0); }

// The cloud's density at p (0 = clear air); detail = erode the edges with the fine noise (the march's samples; the light
// and shadow samples skip it)
float CloudDensity(vec3 p, bool detail) {
    float h = CloudHeight(p);
    if (h <= 0.0 || h >= 1.0) return 0.0;
    float size = 14000.0 * max(u_CloudMove.z, 0.05);
    vec3 q = vec3(p.x + u_CloudMove.x, p.y, p.z + u_CloudMove.y) / size;
    // Weather: how cloudy it is over tens of kilometres (the shape volume read very large), so cover is patchy
    float weather = textureLod(u_CloudShape, vec3(q.x * 0.21, 0.37, q.z * 0.21), 0.0).g;
    float cover = clamp(u_CloudLayer.z * (0.55 + 0.9 * weather), 0.0, 1.0);
    if (cover <= 0.0) return 0.0;
    vec4 s = textureLod(u_CloudShape, q, 0.0);
    float fbm = s.g * 0.625 + s.b * 0.25 + s.a * 0.125;
    float base = CloudRemap(s.r, fbm - 1.0, 1.0, 0.0, 1.0);
    // Rounded bottoms and tops: cumulus are flat below, puffed above; thicker cover reaches higher
    float top = mix(0.35, 1.0, clamp(cover * 1.2, 0.0, 1.0));
    float grad = smoothstep(0.0, 0.07, h) * smoothstep(top, top * 0.45, h);
    base *= grad;
    base = clamp(CloudRemap(base, 1.0 - cover, 1.0, 0.0, 1.0), 0.0, 1.0) * cover;
    if (base <= 0.0) return 0.0;
    if (detail) {
        vec3 dq = q * 9.0 + vec3(0.0, u_CloudMove.w * 0.004, 0.0);   // slowly boiling edges
        vec3 d = textureLod(u_CloudDetail, dq, 0.0).rgb;
        float dfbm = d.r * 0.625 + d.g * 0.25 + d.b * 0.125;
        float wisp = mix(dfbm, 1.0 - dfbm, clamp(h * 6.0, 0.0, 1.0));   // wispy below, billowy above
        base = clamp(CloudRemap(base, wisp * 0.35, 1.0, 0.0, 1.0), 0.0, 1.0);
    } else {
        // the erosion's average cut, so the cheap samples (light, shadow) don't find cloud in the faint fringes: added up over
        // a kilometre those turned the whole ground dark
        base = clamp(CloudRemap(base, 0.2, 1.0, 0.0, 1.0), 0.0, 1.0);
    }
    return base * u_CloudLayer.w;
}

const float kCloudSigma = 0.045;   // extinction per metre at density 1
