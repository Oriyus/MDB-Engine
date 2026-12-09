#version 450 core

in vec2 v_UV;
in vec4 v_Color;
in vec4 v_CurClip;
in vec4 v_PrevClip;
layout(location = 0) out vec4 FragColor;
#ifndef MDB_WEB
// Motion vector (UV this frame - last frame), written only while the pass has draw buffer 2 on: blended by its alpha,
// which is 1 where the particle is solid enough to be what the pixel shows and 0 elsewhere (no mixing with the
// target's "no motion here" marker)
layout(location = 2) out vec4 Velocity;
uniform int u_Motion;
#endif

#ifdef MDB_PARTICLE_PIXEL
// Lit per pixel (ParticleEmitterComponent::PerPixel): the light where the fragment is, on a ball-shaped normal
in vec3 v_World;
in vec3 v_Glow;
in vec3 v_Albedo;
in vec3 v_AxisX;
in vec3 v_AxisY;
in vec3 v_AxisZ;
in vec2 v_Corner;
#include "lights.glsl"
#include "cloud_shadow.glsl"
#include "particle_light.glsl"
uniform mat4 u_ViewProjection;
#endif

uniform sampler2D u_Texture;   // unit 0, sRGB (decoded to linear by the GPU)
uniform int u_UseTexture;      // 0: a soft round dot (a ribbon: soft edges across)
uniform int u_Ribbon;          // 1: drawn by ribbon.vert (v_UV.y runs across the trail)

// Soft particles: a copy of the opaque scene's depth (unit 1) and the camera projection to compare distances
uniform sampler2D u_Depth;
uniform mat4 u_Projection;
uniform float u_Softness;      // metres over which a particle fades as it nears the surface behind it (0 = off)

// A depth-buffer value (0..1) back to the distance in front of the camera (perspective or orthographic)
float ViewDistance(float depth) {
    float ndc = depth * 2.0 - 1.0;
    if (u_Projection[3][3] > 0.5) return -(ndc - u_Projection[3][2]) / u_Projection[2][2];   // orthographic
    return u_Projection[3][2] / (ndc + u_Projection[2][2]);
}

void main() {
    vec3 rgb = v_Color.rgb;
    float a;
    if (u_UseTexture == 1) {
        vec4 t = texture(u_Texture, v_UV);
        rgb *= t.rgb;
        a = t.a;
    } else if (u_Ribbon == 1) {
        a = 1.0 - smoothstep(0.55, 1.0, abs(v_UV.y * 2.0 - 1.0));
    } else {
        float d = length(v_UV * 2.0 - 1.0);
        a = 1.0 - smoothstep(0.0, 1.0, d);
        a *= a;                    // a soft falloff to the edge
    }
    a *= v_Color.a;
    if (u_Softness > 0.0) {
        float behind = ViewDistance(texelFetch(u_Depth, ivec2(gl_FragCoord.xy), 0).r);
        float k = clamp((behind - ViewDistance(gl_FragCoord.z)) / u_Softness, 0.0, 1.0);
        a *= k * k * (3.0 - 2.0 * k);
    }
    if (a < 0.002) discard;
#ifdef MDB_PARTICLE_PIXEL
    {
        vec2 q = clamp(v_Corner, -1.0, 1.0);
        g_ParticleNormal = normalize(normalize(v_AxisX) * q.x + normalize(v_AxisY) * q.y
                                     + normalize(v_AxisZ) * sqrt(max(1.0 - dot(q, q), 0.05)));
        vec4 cc = u_ViewProjection * vec4(v_World, 1.0);
        vec2 suv = cc.w > 0.0 ? cc.xy / cc.w * 0.5 + 0.5 : vec2(0.5);
        rgb *= v_Glow + v_Albedo * ParticleLight(v_World, suv);   // (rgb: the texture's colour x 1)
    }
#endif
    // Premultiplied: additive blending (ONE, ONE) ignores alpha; "over" (ONE, 1 - alpha) uses it
    FragColor = vec4(rgb * a, a);
#ifndef MDB_WEB
    if (u_Motion == 1)
        Velocity = vec4((v_CurClip.xy / v_CurClip.w - v_PrevClip.xy / v_PrevClip.w) * 0.5, 0.0, a > 0.35 ? 1.0 : 0.0);
#endif
}
