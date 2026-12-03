#version 450 core

// Camera-facing particle quads: 6 vertices per particle from gl_VertexID, the particle from a
// storage buffer (ParticleRenderer)
struct Particle {
    vec4 PositionSize;   // xyz world position, w size
    vec4 Color;          // linear rgb (emission included), alpha
    vec4 Extra;          // x rotation (radians)
    vec4 Prev;           // xyz its world position last frame (motion vectors)
};
#ifdef MDB_WEB
#include "web_storage.glsl"
uniform highp usampler2D u_SB2;      // the particles, 4 texels each
Particle FetchParticle(int i) {
    Particle p;
    p.PositionSize = SB_Vec4(u_SB2, i * 4);
    p.Color = SB_Vec4(u_SB2, i * 4 + 1);
    p.Extra = SB_Vec4(u_SB2, i * 4 + 2);
    p.Prev = SB_Vec4(u_SB2, i * 4 + 3);
    return p;
}
#else
layout(std430, binding = 2) readonly buffer Particles { Particle u_Particles[]; };
Particle FetchParticle(int i) { return u_Particles[i]; }
#endif

uniform mat4 u_ViewProjection;
uniform vec3 u_CamRight;
uniform vec3 u_CamUp;
uniform vec2 u_Sheet;          // the texture's frames: columns, rows (1, 1 = a single image)

uniform mat4 u_CurViewProjection;    // motion vectors: unjittered, this frame and last
uniform mat4 u_PrevViewProjection;
out vec2 v_UV;
out vec4 v_Color;
out vec4 v_CurClip;
out vec4 v_PrevClip;

const vec2 kCorners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));

void main() {
    Particle p = FetchParticle(gl_InstanceID);
    vec2 c = kCorners[gl_VertexID];
    float s = sin(p.Extra.x), co = cos(p.Extra.x);
    vec2 r = vec2(c.x * co - c.y * s, c.x * s + c.y * co) * (p.PositionSize.w * 0.5);
    vec3 world = p.PositionSize.xyz + u_CamRight * r.x + u_CamUp * r.y;
    // the particle's frame of the sheet (Extra.y): left to right, top row first (textures load bottom-up)
    vec2 sheet = max(u_Sheet, vec2(1.0));
    float col = mod(p.Extra.y, sheet.x), row = sheet.y - 1.0 - floor(p.Extra.y / sheet.x);
    v_UV = (vec2(col, row) + c * 0.5 + 0.5) / sheet;
    v_Color = p.Color;
    gl_Position = u_ViewProjection * vec4(world, 1.0);
    // the same corner of the quad round where the particle was last frame (the camera's turn is in the view-projection)
    v_CurClip = u_CurViewProjection * vec4(world, 1.0);
    v_PrevClip = u_PrevViewProjection * vec4(world - p.PositionSize.xyz + p.Prev.xyz, 1.0);
}
