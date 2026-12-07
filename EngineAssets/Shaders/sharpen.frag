#version 450 core
// Contrast-adaptive sharpening (after AMD's CAS) of the finished picture (PostProcess, after the tone map; with TAA
// mostly, which softens a little). Each pixel is pushed away from its four neighbours by an amount that shrinks where
// the neighbourhood already has strong contrast, so edges don't ring and flat areas don't turn noisy.
in vec2 v_UV;
out vec4 FragColor;

uniform sampler2D u_Src;
uniform float u_Sharpen;           // 0..1

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 last = textureSize(u_Src, 0) - 1;
    vec3 e = texelFetch(u_Src, p, 0).rgb;
    vec3 b = texelFetch(u_Src, clamp(p + ivec2(0, -1), ivec2(0), last), 0).rgb;
    vec3 d = texelFetch(u_Src, clamp(p + ivec2(-1, 0), ivec2(0), last), 0).rgb;
    vec3 f = texelFetch(u_Src, clamp(p + ivec2(1, 0), ivec2(0), last), 0).rgb;
    vec3 h = texelFetch(u_Src, clamp(p + ivec2(0, 1), ivec2(0), last), 0).rgb;
    vec3 mn = min(e, min(min(b, d), min(f, h)));
    vec3 mx = max(e, max(max(b, d), max(f, h)));
    // How much room there is before clipping, relative to the brightest: a lot in flat areas, little at edges
    vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, 1e-4), 0.0, 1.0));
    float peak = -1.0 / mix(8.0, 5.0, clamp(u_Sharpen, 0.0, 1.0));
    vec3 w = amp * peak;
    vec3 result = (e + (b + d + f + h) * w) / (1.0 + 4.0 * w);
    FragColor = vec4(clamp(result, 0.0, 1.0), 1.0);
}
