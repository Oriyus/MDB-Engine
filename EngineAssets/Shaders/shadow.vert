#version 450 core

layout(location = 0) in vec3 a_Position;
#ifdef MDB_GRAPH_VERTEX
layout(location = 1) in vec3 a_Normal;      // a shader graph's vertex offset may follow the normal
#endif
layout(location = 2) in vec2 a_TexCoord;    // for alpha-tested shadows
layout(location = 3) in ivec4 a_Bones;      // skinned meshes only
layout(location = 4) in vec4 a_Weights;
layout(location = 6) in vec4 a_Wind;         // wind weights (lit.vert)

// Terrain geomorphing (TerrainData::SelectLods): per vertex the height change onto the next level's surface, the level
// it goes at (99 never), its chunk edge (0..3 = -X, +X, -Z, +Z; -1 inside) and the normal's change; per chunk (constant
// attributes, set before each chunk's draw) the edges' factors and the inside's factor + the level drawn. Other meshes
// leave location 7 at its default 0: no change.
layout(location = 7) in vec4 a_Morph;
layout(location = 8) in vec3 a_MorphNormal;
layout(location = 9) in vec4 a_MorphEdges;
layout(location = 10) in vec2 a_MorphChunk;
float TerrainMorph() {
    if (a_Morph.x == 0.0 && a_MorphNormal == vec3(0.0)) return 0.0;
    if (abs(a_Morph.y - a_MorphChunk.y) > 0.5) return 0.0;      // not one this level drops next
    float e = a_Morph.z;
    return e < -0.5 ? a_MorphChunk.x : e < 0.5 ? a_MorphEdges.x : e < 1.5 ? a_MorphEdges.y : e < 2.5 ? a_MorphEdges.z : a_MorphEdges.w;
}

// The same per-object data as lit.vert (DrawList)
struct Instance {
    mat4  Model;
    mat4  Normal;
    vec4  Color;
    vec4  Surface;
    vec4  Emissive;
    ivec4 Info;
    mat4  PrevModel;   // last frame's Model (motion vectors; unused here)
    vec4  Lightmap;    // the lightmap square (Renderer/Lightmap): page uv = uv2 x xy + zw
};
uniform int u_InstanceBase;
#include "instance_fetch.glsl"

uniform mat4 u_LightVP;

const int MAX_BONES = 128;
uniform int u_Skinned;
uniform mat4 u_Bones[MAX_BONES];

out vec3 v_WorldPos;
out vec2 v_TexCoord;
flat out float v_Alpha;


// Sway in the scene's wind (MeshRenderer Wind > 0: trees, bushes; Scene::Wind). The higher a vertex sits in its
// mesh (Emissive.w = the mesh's lowest local y, Surface.w its height) the more it moves, so the base stays put.
// The gusts are the grass's (foliage.vert): waves rolling along the wind, so a tree and the grass under it move together.
uniform float u_SceneWindTime;
uniform vec2  u_SceneWindDir;
uniform float u_SceneWindSpeed;
uniform float u_SceneWindStrength;

vec4 ApplyWind(vec4 world, vec3 local, Instance inst, vec4 wd) {
    float windTime = u_SceneWindTime;
    float amount = inst.Surface.z * u_SceneWindStrength;
    if (amount == 0.0) return world;
    float h = clamp((local.y - inst.Emissive.w) / max(inst.Surface.w, 1e-3), 0.0, 1.0);
    // Painted weights (Info.w = 1: a vegetation model's COLOR_0, a_Wind) or the height curve
    bool painted = inst.Info.w == 1;
    float mainBend = painted ? wd.r : h * h;
    float branchBend = painted ? wd.g : 0.0;
    float flutterW = painted ? wd.a : h;
    float branchPhase = painted ? wd.b * 6.2832 : 0.0;
    vec3 root = inst.Model[3].xyz;
    float height = inst.Surface.w * length(inst.Model[1].xyz);           // metres, with the entity's scale
    float t = windTime * u_SceneWindSpeed;
    float along = dot(root.xz, u_SceneWindDir);
    float gust = sin(along * 0.23 - t * 1.7) * 0.5 + 0.5;
    gust *= 0.55 + 0.45 * sin(along * 0.061 + dot(root.xz, vec2(-u_SceneWindDir.y, u_SceneWindDir.x)) * 0.093 - t * 0.43);
    float phase = fract(sin(dot(root.xz, vec2(12.9898, 78.233))) * 43758.5453) * 6.2832;
    float sway = 0.3 + 0.7 * gust * gust + sin(t * 1.1 + phase) * 0.12;
    world.xz += u_SceneWindDir * (sway * amount * 0.035 * height * mainBend);
    // branches: each sways at its own phase (painted B), mostly along the wind, a little across and up and down
    if (branchBend > 0.0) {
        float bt = t * 2.1 + branchPhase + phase;
        vec2 across = vec2(-u_SceneWindDir.y, u_SceneWindDir.x);
        float k = amount * 0.012 * height * branchBend * (0.6 + 0.6 * gust);
        world.xz += (u_SceneWindDir * sin(bt) + across * 0.5 * sin(bt * 0.73 + 1.3)) * k;
        world.y += 0.5 * cos(bt * 1.3) * k;
    }
    // leaves flutter: small, quick and different at every point (more in the gusts)
    float f = sin(t * 5.3 + dot(world.xyz, vec3(2.1, 1.7, 2.9)) + phase + branchPhase);
    world.xyz += vec3(f, 0.6 * f, -f) * (0.03 * amount * flutterW * (0.4 + gust));
    return world;
}

#include "morph.glsl"

#ifdef MDB_GRAPH_VERTEX
// @GRAPH_CODE
// A shader graph's Vertex Offset (world space, metres), at a given time (motion vectors use last frame's)
vec3 GraphOffset(vec3 worldPos, vec3 worldNormal, vec2 uv, float time) {
    SGIn gIn;
    gIn.UV = uv; gIn.WorldPos = worldPos; gIn.WorldNormal = worldNormal;
    gIn.ViewDir = vec3(0.0, 1.0, 0.0); gIn.Time = time; gIn.ScreenUV = vec2(0.5);
    return GraphVertexOffset(gIn);
}
#endif

void main() {
    Instance inst = FetchInstance(u_InstanceBase + gl_InstanceID);
#ifdef MDB_IMPOSTOR
    // An impostor (Renderer/Impostor): the card turned to the frame nearest the light
    {
        vec4 iw; vec3 inrm; vec2 iuv;
        ImpostorPlace(inst.Model, mat3(inst.Normal), a_Position.xy, u_LightVP, iw, inrm, iuv);
        v_WorldPos = iw.xyz;
        v_TexCoord = iuv;
        v_Alpha = inst.Color.a;
        gl_Position = u_LightVP * iw;
        return;
    }
#endif
    vec4 pos = vec4(a_Position, 1.0);
    pos.y += a_Morph.x * TerrainMorph();      // terrain geomorphing, as lit.vert
    { vec4 unusedPrev = pos; vec3 unusedN = vec3(0.0, 1.0, 0.0); ApplyMorphs(pos, unusedPrev, unusedN); }   // blend shapes
    if (u_Skinned == 1) {
        mat4 skin = a_Weights.x * u_Bones[a_Bones.x] + a_Weights.y * u_Bones[a_Bones.y]
                  + a_Weights.z * u_Bones[a_Bones.z] + a_Weights.w * u_Bones[a_Bones.w];
        pos = skin * pos;
    }
    vec4 world = inst.Model * pos;
    world = ApplyWind(world, pos.xyz, inst, a_Wind);
#ifdef MDB_GRAPH_VERTEX
    world.xyz += GraphOffset(world.xyz, normalize(mat3(inst.Normal) * a_Normal),
                             a_TexCoord * (1.0 + vec2(inst.Normal[0].w, inst.Normal[1].w)) + inst.Normal[3].xy, u_SceneWindTime);
#endif
    v_WorldPos = world.xyz;
    // A material's texture placement and normal strength ride in the Normal matrix's padding (Scene.cpp SetSurfaceExtras):
    // zeros = no change
    v_TexCoord = a_TexCoord * (1.0 + vec2(inst.Normal[0].w, inst.Normal[1].w)) + inst.Normal[3].xy;
    v_Alpha = inst.Color.a;
    gl_Position = u_LightVP * world;
}
