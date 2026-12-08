#version 450 core
// Projects a decal onto the scene: each pixel's world position comes from a copy of the depth buffer;
// pixels inside the decal's box take its shape (circle, square or texture, filled or outlined).
// Fades out on steep surfaces (walls, step risers) and towards the top and bottom of the box.
// A normal map shades the surface under the decal as if bent by it (relief: sun and sky light with the bent normal over
// the same with the surface's own, multiplied into what is there), and the decal's colour goes over that. Output is
// premultiplied with the destination scaled by alpha = 1 - relief x (1 - coverage) (blend ONE, ONE_MINUS_SRC_ALPHA).
// The glass pass (u_GlassPass): u_Depth holds the see-through surfaces' depth; pixels with none in front of the
// opaque scene (u_OpaqueDepth) are left alone.

struct DecalData {
    mat4 Model;
    mat4 InvModel;
    vec4 Color;
    vec4 Params;       // shape, thickness, fill, softness
    vec4 Extra;        // emission, normal strength (0 = no normal map)
};
#ifdef MDB_WEB
#include "web_storage.glsl"
uniform highp usampler2D u_SB3;      // the decals, 11 texels each
DecalData FetchDecal(int i) {
    int t = i * 11;
    DecalData d;
    d.Model = SB_Mat4(u_SB3, t);
    d.InvModel = SB_Mat4(u_SB3, t + 4);
    d.Color = SB_Vec4(u_SB3, t + 8);
    d.Params = SB_Vec4(u_SB3, t + 9);
    d.Extra = SB_Vec4(u_SB3, t + 10);
    return d;
}
#else
layout(std430, binding = 3) readonly buffer Decals { DecalData u_Decals[]; };
DecalData FetchDecal(int i) { return u_Decals[i]; }
#endif

flat in int v_Index;

uniform sampler2D u_Depth;         // unit 0: the scene depth (a copy: the real one is still attached)
uniform sampler2D u_Texture;       // unit 1
uniform int u_UseTexture;
uniform sampler2D u_NormalMap;     // unit 2: linear, tangent space
uniform int u_UseNormal;
uniform sampler2D u_OpaqueDepth;   // unit 3: the glass pass only
uniform int u_GlassPass;
uniform vec3 u_SunDir;             // towards the sun
uniform float u_SunLight;          // the sun's brightness against the sky's
uniform mat4 u_InvViewProjection;
uniform vec2 u_ViewSize;

layout(location = 0) out vec4 o_Color;

void main() {
    vec2 uv = gl_FragCoord.xy / u_ViewSize;
    float depth = texture(u_Depth, uv).r;
    vec4 p = u_InvViewProjection * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec3 world = p.xyz / p.w;
    // the surface's normal from neighbouring pixels (before any discard: derivatives need all of them)
    vec3 n = normalize(cross(dFdx(world), dFdy(world)));
    if (depth >= 1.0) discard;                     // the sky
    if (u_GlassPass == 1 && depth >= texture(u_OpaqueDepth, uv).r - 1e-7) discard;   // no see-through surface in front

    DecalData d = FetchDecal(v_Index);
    vec3 local = (d.InvModel * vec4(world, 1.0)).xyz;
    if (any(greaterThan(abs(local), vec3(0.5)))) discard;

    vec3 up = normalize(vec3(d.Model[1]));
    float fade = smoothstep(0.3, 0.55, abs(dot(n, up))) * (1.0 - smoothstep(0.35, 0.5, abs(local.y)));

    int shape = int(d.Params.x + 0.5);
    float thick = d.Params.y, fill = d.Params.z, soft = max(d.Params.w, 0.001);
    vec3 color = pow(clamp(d.Color.rgb, 0.0, 1.0), vec3(2.2)) * d.Extra.x;   // sRGB picker colour -> linear
    vec2 st = local.xz * 2.0;                      // -1..1 across the decal
    vec2 tuv = vec2(local.x + 0.5, 0.5 - local.z);
    float a;
    if (shape == 2) {
        vec4 t = texture(u_Texture, tuv);
        a = t.a;
        color *= t.rgb;
    }
    else {
        float r = shape == 0 ? length(st) : max(abs(st.x), abs(st.y));
        float outer = 1.0 - smoothstep(1.0 - soft, 1.0, r);
        if (thick > 0.0) {
            float ring = smoothstep(1.0 - thick - soft, 1.0 - thick, r);
            a = outer * max(ring, fill);
        }
        else a = outer;
    }
    float cover = a * fade;                        // the shape, without the colour's alpha
    a = cover * d.Color.a;
    float relief = 1.0;
    if (u_UseNormal == 1 && d.Extra.y > 0.0 && cover > 0.002) {
        vec3 tn = texture(u_NormalMap, tuv).xyz * 2.0 - 1.0;
        tn.z = sqrt(max(1.0 - dot(tn.xy, tn.xy), 0.0));     // rebuilt from X and Y (BC5 normal maps)
        tn.xy *= d.Extra.y;
        // tangent frame on the surface: +X along the box's X, green = up the image = the box's -Z
        vec3 bx = normalize(vec3(d.Model[0])), bz = -normalize(vec3(d.Model[2]));
        vec3 T = bx - n * dot(n, bx), B = bz - n * dot(n, bz);
        T = dot(T, T) > 1e-6 ? normalize(T) : normalize(cross(n, abs(n.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0)));
        B = dot(B, B) > 1e-6 ? normalize(B) : normalize(cross(n, T));
        vec3 bent = normalize(T * tn.x + B * tn.y + n * max(tn.z, 0.05));
        float before = 0.75 + 0.25 * n.y + u_SunLight * max(dot(n, u_SunDir), 0.0);
        float after = 0.75 + 0.25 * bent.y + u_SunLight * max(dot(bent, u_SunDir), 0.0);
        relief = mix(1.0, after / max(before, 0.05), cover);
    }
    if (a <= 0.002 && abs(relief - 1.0) <= 0.002) discard;
    o_Color = vec4(color * a, 1.0 - relief * (1.0 - a));
}
