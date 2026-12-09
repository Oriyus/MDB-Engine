#version 450 core

// Camera-facing particle quads: 6 vertices per particle from gl_VertexID, the particle from a
// storage buffer (ParticleRenderer; GPU emitters' buffers are written by particle_sim.comp)
struct Particle {
    vec4 PositionSize;   // xyz world position, w size
    vec4 Color;          // linear rgb (emission included), alpha
    vec4 Extra;          // x rotation (radians), y sheet frame
    vec4 Prev;           // xyz its world position last frame (motion vectors)
    vec4 Velocity;       // xyz world velocity, w stretch seconds
};
#ifdef MDB_WEB
#include "web_storage.glsl"
uniform highp usampler2D u_SB2;      // the particles, 5 texels each
Particle FetchParticle(int i) {
    Particle p;
    p.PositionSize = SB_Vec4(u_SB2, i * 5);
    p.Color = SB_Vec4(u_SB2, i * 5 + 1);
    p.Extra = SB_Vec4(u_SB2, i * 5 + 2);
    p.Prev = SB_Vec4(u_SB2, i * 5 + 3);
    p.Velocity = SB_Vec4(u_SB2, i * 5 + 4);
    return p;
}
#else
layout(std430, binding = 2) readonly buffer Particles { Particle u_Particles[]; };
Particle FetchParticle(int i) { return u_Particles[i]; }
#endif

// Lit emitters (u_Lit > 0): the light at the particle's middle (particle_light.glsl), mixed with its glow
#define LIGHTS_NOISE_POS vec2(float(gl_InstanceID), 0.0)
#include "lights.glsl"
#include "cloud_shadow.glsl"
#include "particle_light.glsl"
uniform float u_Lit;           // 0: Color is final (emission in it); else Color = albedo, Extra.z = emission

uniform mat4 u_ViewProjection;
uniform vec3 u_CamRight;
uniform vec3 u_CamUp;
uniform vec3 u_CamPos;
uniform vec2 u_Sheet;          // the texture's frames: columns, rows (1, 1 = a single image)

uniform mat4 u_CurViewProjection;    // motion vectors: unjittered, this frame and last
uniform mat4 u_PrevViewProjection;
out vec2 v_UV;
out vec4 v_Color;
out vec4 v_CurClip;
out vec4 v_PrevClip;
#ifdef MDB_PARTICLE_PIXEL
// Lit per pixel (particle.frag): where the fragment is, what glows and what is lit, and the quad's axes for its normal
out vec3 v_World;
out vec3 v_Glow;
out vec3 v_Albedo;
out vec3 v_AxisX;
out vec3 v_AxisY;
out vec3 v_AxisZ;
out vec2 v_Corner;
uniform int u_GpuPacked;       // 1: a GPU emitter's instance: Color.rgb = albedo x lit, glow in Extra.zw + Prev.w
#endif

const vec2 kCorners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));

void main() {
    Particle p = FetchParticle(gl_InstanceID);
    vec2 c = kCorners[gl_VertexID];
    float half_ = p.PositionSize.w * 0.5;
    vec3 world;
    vec3 ax, ay;                   // the quad's axes in the world
    // stretched along its motion across the view (sparks, rain): the quad's long axis is the velocity seen from the camera
    vec3 toCam = normalize(u_CamPos - p.PositionSize.xyz);
    vec3 across = p.Velocity.xyz - toCam * dot(p.Velocity.xyz, toCam);
    float sl = length(across) * p.Velocity.w;
    if (p.Velocity.w > 0.0 && sl > 1e-4) {
        vec3 axis = across / length(across);
        vec3 side = normalize(cross(axis, toCam));
        world = p.PositionSize.xyz + axis * (c.y * (half_ + sl * 0.5) - sl * 0.5) + side * (c.x * half_);   // the head leads, the tail behind it
        ax = side; ay = axis;
    } else {
        float s = sin(p.Extra.x), co = cos(p.Extra.x);
        vec2 r = vec2(c.x * co - c.y * s, c.x * s + c.y * co) * half_;
        world = p.PositionSize.xyz + u_CamRight * r.x + u_CamUp * r.y;
        ax = u_CamRight * co + u_CamUp * s; ay = u_CamUp * co - u_CamRight * s;
    }
    // the particle's frame of the sheet (Extra.y): left to right, top row first (textures load bottom-up)
    vec2 sheet = max(u_Sheet, vec2(1.0));
    float col = mod(p.Extra.y, sheet.x), row = sheet.y - 1.0 - floor(p.Extra.y / sheet.x);
    v_UV = (vec2(col, row) + c * 0.5 + 0.5) / sheet;
    v_Color = p.Color;
#ifdef MDB_PARTICLE_PIXEL
    float lit = clamp(u_Lit, 0.0, 1.0);
    if (u_GpuPacked == 1) { v_Albedo = p.Color.rgb; v_Glow = vec3(p.Extra.z, p.Extra.w, p.Prev.w); }
    else { v_Albedo = p.Color.rgb * lit; v_Glow = p.Color.rgb * p.Extra.z * (1.0 - lit); }
    v_Color.rgb = vec3(1.0);
    v_World = world;
    v_AxisX = ax; v_AxisY = ay; v_AxisZ = toCam;
    v_Corner = c;
#else
    if (u_Lit > 0.0 && p.Color.a > 0.002) {
        vec4 cc = u_ViewProjection * vec4(p.PositionSize.xyz, 1.0);
        vec2 suv = cc.w > 0.0 ? cc.xy / cc.w * 0.5 + 0.5 : vec2(0.5);
        v_Color.rgb = mix(p.Color.rgb * p.Extra.z, p.Color.rgb * ParticleLight(p.PositionSize.xyz, suv), u_Lit);
    }
#endif
    gl_Position = u_ViewProjection * vec4(world, 1.0);
    // the same corner of the quad round where the particle was last frame (the camera's turn is in the view-projection)
    v_CurClip = u_CurViewProjection * vec4(world, 1.0);
    v_PrevClip = u_PrevViewProjection * vec4(world - p.PositionSize.xyz + p.Prev.xyz, 1.0);
}
