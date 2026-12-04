#version 450 core
// Fills one slice of a cloud noise volume (VolumetricClouds: drawn once per slice into a 3D texture, so WebGL builds it
// too). Every pattern repeats over the volume (periodic cells), so the textures tile without seams.
//   u_Kind 0 = shape (64^3): R = Perlin-Worley (billowy blobs), G / B / A = inverted Worley at 4, 8, 16 cells
//   u_Kind 1 = detail (32^3): R / G / B = inverted Worley at 4, 8, 16 cells (erodes the blobs' edges)
in vec2 v_UV;
layout(location = 0) out vec4 FragColor;

uniform int   u_Kind;
uniform float u_Slice;    // the slice (texel index)
uniform float u_Size;     // texels a side

vec3 Hash33(vec3 p) {
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}

// 1 at a feature point, 0 far from it; cells repeat every `period`
float Worley(vec3 p, float period) {
    vec3 id = floor(p), f = fract(p);
    float d = 1.0;
    for (int z = -1; z <= 1; z++)
        for (int y = -1; y <= 1; y++)
            for (int x = -1; x <= 1; x++) {
                vec3 o = vec3(x, y, z);
                vec3 q = o + Hash33(mod(id + o, period)) - f;
                d = min(d, dot(q, q));
            }
    return 1.0 - clamp(sqrt(d), 0.0, 1.0);
}
float WorleyFbm(vec3 p, float cells) {
    return Worley(p * cells, cells) * 0.625 + Worley(p * cells * 2.0, cells * 2.0) * 0.25 + Worley(p * cells * 4.0, cells * 4.0) * 0.125;
}

// Gradient noise, -1..1, repeating every `period`
float Perlin(vec3 p, float period) {
    vec3 i = floor(p), f = fract(p);
    vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float n[8];
    for (int k = 0; k < 8; k++) {
        vec3 o = vec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        vec3 g = normalize(Hash33(mod(i + o, period)) * 2.0 - 1.0);
        n[k] = dot(g, f - o);
    }
    float x0 = mix(mix(n[0], n[1], u.x), mix(n[2], n[3], u.x), u.y);
    float x1 = mix(mix(n[4], n[5], u.x), mix(n[6], n[7], u.x), u.y);
    return mix(x0, x1, u.z) * 1.4;
}

float Remap(float v, float a, float b, float c, float d) { return c + (v - a) / max(b - a, 1e-4) * (d - c); }

void main() {
    vec3 p = vec3(gl_FragCoord.xy, u_Slice + 0.5) / u_Size;   // 0..1 across the volume
    if (u_Kind == 0) {
        float perlin = 0.0, amp = 0.5, freq = 4.0;
        for (int o = 0; o < 4; o++) { perlin += amp * Perlin(p * freq, freq); amp *= 0.5; freq *= 2.0; }
        perlin = clamp(perlin * 0.5 + 0.5, 0.0, 1.0);
        float w = WorleyFbm(p, 4.0);
        float pw = clamp(Remap(perlin, w - 1.0, 1.0, 0.0, 1.0), 0.0, 1.0);   // Perlin dented by Worley: cauliflower
        FragColor = vec4(pw, w, WorleyFbm(p, 8.0), WorleyFbm(p, 16.0));
    } else {
        FragColor = vec4(WorleyFbm(p, 4.0), WorleyFbm(p, 8.0), WorleyFbm(p, 16.0), 1.0);
    }
}
