#version 450 core
// Volumetric clouds over time (VolumetricClouds): this frame's noisy march blended into last frame's result, found
// where the cloud was (its distance, last frame's view-projection) and clamped to this frame's neighbourhood so moving
// clouds don't smear.
in vec2 v_UV;
layout(location = 0) out vec4 FragColor;

uniform sampler2D u_Current;      // this frame's march: light, transmittance
uniform sampler2D u_CurrentDist;
uniform sampler2D u_History;      // last frame's result
uniform mat4 u_InvViewProj;       // unjittered, this frame
uniform mat4 u_PrevViewProj;      // unjittered, last frame
uniform vec3 u_CamPos;
uniform int  u_HistoryValid;
uniform float u_Blend;            // the share of this frame

void main() {
    vec4 cur = texture(u_Current, v_UV);
    if (u_HistoryValid == 0) { FragColor = cur; return; }
    float d = texture(u_CurrentDist, v_UV).r;
    vec4 w = u_InvViewProj * vec4(v_UV * 2.0 - 1.0, 1.0, 1.0);
    vec3 dir = normalize(w.xyz / w.w - u_CamPos);
    vec4 prev = u_PrevViewProj * vec4(u_CamPos + dir * min(d, 2e5), 1.0);
    vec2 puv = prev.xy / prev.w * 0.5 + 0.5;
    if (prev.w <= 0.0 || any(lessThan(puv, vec2(0.0))) || any(greaterThan(puv, vec2(1.0)))) { FragColor = cur; return; }
    vec4 mn = cur, mx = cur;
    ivec2 c = ivec2(gl_FragCoord.xy), size = textureSize(u_Current, 0) - 1;
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++) {
            vec4 s = texelFetch(u_Current, clamp(c + ivec2(x, y), ivec2(0), size), 0);
            mn = min(mn, s); mx = max(mx, s);
        }
    vec4 hist = clamp(texture(u_History, puv), mn, mx);
    FragColor = mix(hist, cur, u_Blend);
}
