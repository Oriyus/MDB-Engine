#version 450 core
// Impostor bake: albedo (sRGB-encoded bytes, alpha = covered) and the normal seen from this view (x right, y up,
// z towards the viewer; back faces turned round, cards are two-sided) + roughness
in vec3 v_Normal;
in vec2 v_TexCoord;
layout(location = 0) out vec4 o_Albedo;
layout(location = 1) out vec4 o_Normal;
layout(binding = 0) uniform sampler2D u_Albedo;
uniform int u_HasAlbedo;
uniform vec3 u_Color;          // linear
uniform float u_Roughness;
uniform float u_Cutoff;        // < 0: opaque
uniform vec3 u_Right, u_Up, u_Forward;
void main() {
    vec4 c = vec4(u_Color, 1.0);
    if (u_HasAlbedo == 1) c *= texture(u_Albedo, v_TexCoord);
    if (u_Cutoff >= 0.0 && c.a < u_Cutoff) discard;
    vec3 n = normalize(v_Normal);
    if (dot(n, u_Forward) < 0.0 && !gl_FrontFacing) n = -n;
    if (dot(n, u_Forward) < 0.0) n = normalize(n - u_Forward * dot(n, u_Forward) * 1.2);
    vec3 t = vec3(dot(n, u_Right), dot(n, u_Up), dot(n, u_Forward));
    o_Albedo = vec4(pow(clamp(c.rgb, 0.0, 1.0), vec3(1.0 / 2.2)), 1.0);
    o_Normal = vec4(normalize(t) * 0.5 + 0.5, u_Roughness);
}
