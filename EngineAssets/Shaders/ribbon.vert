#version 450 core

// Trail ribbons (TrailComponent, ParticleRenderer), drawn with particle.frag: two vertices a point (left, right edge),
// built on the CPU; 6 vertices a segment from gl_VertexID, no attributes
struct RibbonVertex {
    vec4 PositionU;      // xyz world, w = u along the trail
    vec4 Color;          // linear rgb, alpha
    vec4 Misc;           // x = v across
};
#ifdef MDB_WEB
#include "web_storage.glsl"
uniform highp usampler2D u_SB2;      // 3 texels a vertex
RibbonVertex FetchVertex(int i) {
    RibbonVertex r;
    r.PositionU = SB_Vec4(u_SB2, i * 3);
    r.Color = SB_Vec4(u_SB2, i * 3 + 1);
    r.Misc = SB_Vec4(u_SB2, i * 3 + 2);
    return r;
}
#else
layout(std430, binding = 2) readonly buffer Ribbon { RibbonVertex u_RibbonVerts[]; };
RibbonVertex FetchVertex(int i) { return u_RibbonVerts[i]; }
#endif

uniform mat4 u_ViewProjection;
uniform mat4 u_CurViewProjection;
uniform mat4 u_PrevViewProjection;
out vec2 v_UV;
out vec4 v_Color;
out vec4 v_CurClip;
out vec4 v_PrevClip;

// segment corners: (point offset, edge)
const ivec2 kCorner[6] = ivec2[](ivec2(0, 0), ivec2(0, 1), ivec2(1, 1), ivec2(0, 0), ivec2(1, 1), ivec2(1, 0));

void main() {
    int seg = gl_VertexID / 6;
    ivec2 k = kCorner[gl_VertexID % 6];
    RibbonVertex r = FetchVertex((seg + k.x) * 2 + k.y);
    v_UV = vec2(r.PositionU.w, r.Misc.x);
    v_Color = r.Color;
    vec4 world = vec4(r.PositionU.xyz, 1.0);
    gl_Position = u_ViewProjection * world;
    v_CurClip = u_CurViewProjection * world;
    v_PrevClip = u_PrevViewProjection * world;     // camera motion only
}
