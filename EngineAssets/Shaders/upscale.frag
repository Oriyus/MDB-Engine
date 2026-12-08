#version 450 core

// Spatial upscale (SceneRenderer, render scale below 1 without TAA): the smaller HDR scene picture to the output size.
// Lanczos 2 over the 4 x 4 source texels round the output pixel, in compressed colour (a lone bright pixel can't ring),
// clamped to the range of the nearest 2 x 2 so edges get no halos. The sharpening after the tone map finishes it.

in vec2 v_UV;
out vec4 FragColor;

uniform sampler2D u_Source;     // unit 0: the scene picture (render size)
uniform vec2 u_SourceSize;

float Luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
vec3 Compress(vec3 c)   { return c / (1.0 + Luma(c)); }
vec3 Uncompress(vec3 c) { return c / max(1.0 - Luma(c), 1e-4); }

float Lanczos2(float x) {
    x = abs(x);
    if (x < 1e-4) return 1.0;
    if (x >= 2.0) return 0.0;
    const float PI = 3.14159265;
    float px = PI * x;
    return 2.0 * sin(px) * sin(px * 0.5) / (px * px);
}

void main() {
    vec2 pos = v_UV * u_SourceSize - 0.5;        // in source texel centres
    ivec2 base = ivec2(floor(pos));
    vec2 f = pos - vec2(base);
    ivec2 last = ivec2(u_SourceSize) - 1;
    vec3 sum = vec3(0.0);
    float wsum = 0.0;
    vec3 lo = vec3(1e9), hi = vec3(-1e9);
    for (int y = -1; y <= 2; y++) {
        float wy = Lanczos2(float(y) - f.y);
        for (int x = -1; x <= 2; x++) {
            vec3 c = Compress(max(texelFetch(u_Source, clamp(base + ivec2(x, y), ivec2(0), last), 0).rgb, vec3(0.0)));
            float w = Lanczos2(float(x) - f.x) * wy;
            sum += c * w;
            wsum += w;
            if (x >= 0 && x <= 1 && y >= 0 && y <= 1) { lo = min(lo, c); hi = max(hi, c); }
        }
    }
    vec3 c = clamp(sum / max(wsum, 1e-4), lo, hi);
    FragColor = vec4(Uncompress(c), 1.0);
}
