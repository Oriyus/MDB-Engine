// Caustics: the moving net of light that waves focus onto surfaces under water (WaterComponent). Included by lit.frag;
// only its MDB_CAUSTICS variant (SceneRenderer: while water with caustics is in view) multiplies the sun by
// WaterCaustics. Uniforms only (no samplers), so the web build has it too. The pattern is procedural: the edges of
// two layers of drifting cells (distance to the second nearest point minus the nearest), followed up along the light
// to the still surface, so it slides across a slope as the sun moves; mean about 1 (the lines brighten, the cells
// between them darken a little), sharpest just under the surface, fading with depth and at the box's sides.
#ifdef MDB_CAUSTICS
uniform int   u_WaterCount;
uniform mat4  u_WaterInv[4];      // world -> the water's space (metres; origin = the middle of its still surface)
uniform vec4  u_WaterBox[4];      // half width, depth, half length, strength
uniform vec4  u_WaterParams[4];   // cell size (m), speed
uniform float u_WaterTime;        // the scene clock (Scene::WindTime: the waves' time)

vec2 CausticHash(vec2 c) {
    return fract(sin(vec2(dot(c, vec2(127.1, 311.7)), dot(c, vec2(269.5, 183.3)))) * 43758.5453);
}
// 0 on the borders between drifting cells, larger inside
float CausticEdges(vec2 p, float t) {
    vec2 c = floor(p), f = p - c;
    float d1 = 8.0, d2 = 8.0;
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++) {
            vec2 o = vec2(float(x), float(y));
            vec2 h = CausticHash(c + o);
            vec2 q = o + 0.5 + 0.4 * sin(t * (0.6 + 0.5 * h.yx) + 6.2831 * h);
            float d = length(q - f);
            if (d < d1) { d2 = d1; d1 = d; } else if (d < d2) d2 = d;
        }
    return d2 - d1;
}
float WaterCaustics(vec3 wp, vec3 toSun) {
    float k = 1.0;
    for (int i = 0; i < u_WaterCount; i++) {
        vec3 lp = (u_WaterInv[i] * vec4(wp, 1.0)).xyz;
        vec4 b = u_WaterBox[i];
        if (lp.y > 0.0 || lp.y < -b.y || abs(lp.x) > b.x || abs(lp.z) > b.z) continue;
        float depth = -lp.y;
        vec3 l = mat3(u_WaterInv[i]) * toSun;
        vec2 s = lp.xz + l.xz / max(l.y, 0.25) * depth;          // up along the light to the still surface
        vec4 pr = u_WaterParams[i];
        vec2 p = s / pr.x;
        float t = u_WaterTime * pr.y;
        float e1 = CausticEdges(p, t * 1.1);
        float e2 = CausticEdges(p * 1.6 + vec2(3.7, 1.3), t * 1.4 + 2.0);
        float blur = 0.08 + 0.05 * depth;                            // deeper: wider, dimmer lines
        float lines = (1.0 - smoothstep(0.0, blur, e1)) + 0.7 * (1.0 - smoothstep(0.0, blur * 0.8, e2));
        float c = 0.7 + 1.35 * lines / (1.0 + 2.0 * blur);
        float edge = smoothstep(0.0, 0.6, min(b.x - abs(lp.x), b.z - abs(lp.z)));
        float strength = b.w * smoothstep(0.0, 0.1, depth) * exp(-0.12 * depth) * edge;
        k *= mix(1.0, c, strength);
    }
    return k;
}
#endif
