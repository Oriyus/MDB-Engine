#version 450 core
// Order-independent transparency, the last step (SceneRenderer, with tonemap.vert): the see-through surfaces' weighted
// sums (u_Accum: premultiplied colour x weight, coverage x weight) and how much of the scene still shows through
// (u_Reveal: the product of 1 - coverage) laid over the HDR picture. Blend SRC_ALPHA / ONE_MINUS_SRC_ALPHA:
// scene x reveal + the weighted mean colour x (1 - reveal).
layout(location = 0) out vec4 FragColor;

uniform sampler2D u_Accum;     // unit 0: RGBA32F
uniform sampler2D u_Reveal;    // unit 1: R16F, cleared to 1

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    float reveal = texelFetch(u_Reveal, p, 0).r;
    if (reveal >= 0.9999) discard;                     // nothing see-through here
    vec4 accum = texelFetch(u_Accum, p, 0);
    vec3 mean = accum.rgb / max(accum.a, 1e-5);
    if (any(isinf(mean)) || any(isnan(mean))) mean = vec3(0.0);
    FragColor = vec4(mean, 1.0 - reveal);
}
