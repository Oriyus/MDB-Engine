#version 450 core

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
layout(location = 3) in ivec4 a_Bones;     // skinned meshes only
layout(location = 4) in vec4 a_Weights;
layout(location = 5) in vec4 a_VertexColor; // sRGB-encoded RGBA8; white unless the model is architecture (Vertex::Color)
layout(location = 6) in vec4 a_Wind;        // wind weights (Vertex::Wind): R main bend, G branch bend, B phase, A flutter

// Terrain geomorphing (TerrainData::SelectLods): per vertex the height change onto the next level's surface, the level
// it goes at (99 never), its chunk edge (0..3 = -X, +X, -Z, +Z; -1 inside) and the normal's change; per chunk (constant
// attributes, set before each chunk's draw) the edges' factors and the inside's factor + the level drawn. Other meshes
// leave location 7 at its default 0: no change.
layout(location = 7) in vec4 a_Morph;
layout(location = 8) in vec3 a_MorphNormal;
layout(location = 9) in vec4 a_MorphEdges;
layout(location = 10) in vec2 a_MorphChunk;
layout(location = 11) in vec2 a_LightmapUV;   // lightmapped geometry only (Renderer/Lightmap); else 0
float TerrainMorph() {
    if (a_Morph.x == 0.0 && a_MorphNormal == vec3(0.0)) return 0.0;
    if (abs(a_Morph.y - a_MorphChunk.y) > 0.5) return 0.0;      // not one this level drops next
    float e = a_Morph.z;
    return e < -0.5 ? a_MorphChunk.x : e < 0.5 ? a_MorphEdges.x : e < 1.5 ? a_MorphEdges.y : e < 2.5 ? a_MorphEdges.z : a_MorphEdges.w;
}

// Per-object data (DrawList): one entry per instance, so one draw call can place many objects
struct Instance {
    mat4  Model;
    mat4  Normal;      // transpose(inverse(mat3(Model)))
    vec4  Color;       // rgb sRGB-style, a = alpha
    vec4  Surface;     // x metallic, y roughness
    vec4  Emissive;    // rgb linear
    ivec4 Info;        // x entity ID, y unlit, z 1000 x (1 - specular): 0 = full specular
    mat4  PrevModel;   // last frame's Model: motion vectors for temporal anti-aliasing
    vec4  Lightmap;    // the lightmap square (Renderer/Lightmap): page uv = uv2 x xy + zw
};
uniform int u_InstanceBase;          // the batch's first entry in u_Indices
#include "instance_fetch.glsl"

uniform mat4 u_ViewProjection;

// Skeletal animation: when u_Skinned is 1, each vertex is moved by up to four bone matrices
const int MAX_BONES = 128;
uniform int u_Skinned;
uniform mat4 u_Bones[MAX_BONES];
#ifndef MDB_WEB
// Last frame's bone palette (Scene.cpp SetPrevBones), for the motion vectors of skinned limbs. A uniform block: a second
// 128-matrix array would not fit the default uniform space. The web build has none (limbs move with their entity).
layout(std140, binding = 2) uniform PrevBonesBlock { mat4 u_PrevBones[MAX_BONES]; };
#endif

out vec3 v_WorldPos;
out vec3 v_Normal;
out vec2 v_TexCoord;
out vec4  v_Color;        // the same at every vertex of a mesh (foliage.vert varies it along a blade)
flat out float v_Parallax;    // parallax occlusion depth (texture repeats; the normal map's alpha is height), 0 = none
out vec3 v_Lightmap;          // xy: the lightmap page's uv, z: page + 1 (0 = no lightmap)
flat out vec4  v_Surface;     // metallic, roughness, specular (0..1, 1 = the usual 4% for non-metals), normal map strength
flat out vec3  v_Emissive;
flat out int   v_EntityID;
flat out int   v_Unlit;
out vec4 v_CurClip;       // unjittered clip position, this frame and last (lit.frag writes the motion vector)
out vec4 v_PrevClip;
uniform mat4 u_CurViewProjection;    // without the TAA jitter (SceneRenderer)
uniform mat4 u_PrevViewProjection;   // last frame's, without jitter
invariant gl_Position;    // the selection mask (select_mask.frag) compares its depth with this pass's


// Sway in the scene's wind (MeshRenderer Wind > 0: trees, bushes; Scene::Wind). The higher a vertex sits in its
// mesh (Emissive.w = the mesh's lowest local y, Surface.w its height) the more it moves, so the base stays put.
// The gusts are the grass's (foliage.vert): waves rolling along the wind, so a tree and the grass under it move together.
uniform float u_SceneWindTime;
uniform float u_SceneWindTimePrev;   // last frame's, for the motion vectors
uniform vec2  u_SceneWindDir;
uniform float u_SceneWindSpeed;
uniform float u_SceneWindStrength;

vec4 ApplyWind(vec4 world, vec3 local, Instance inst, float windTime, vec4 wd) {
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
    // An impostor (Renderer/Impostor): the card turned to the atlas frame nearest this view
    {
        vec4 iw; vec3 inrm; vec2 iuv;
        ImpostorPlace(inst.Model, mat3(inst.Normal), a_Position.xy, u_ViewProjection, iw, inrm, iuv);
        v_CurClip = u_CurViewProjection * iw;
        v_PrevClip = u_PrevViewProjection * (inst.PrevModel * (inverse(inst.Model) * iw));
        v_WorldPos = iw.xyz;
        v_Normal = inrm;
        v_TexCoord = iuv;
        v_Color = inst.Color;
        v_Parallax = 0.0;
        v_Lightmap = vec3(0.0);
        v_Surface = vec4(inst.Surface.xy, 1.0 - float(inst.Info.z) / 1000.0, 1.0);
        v_Emissive = inst.Emissive.rgb;
        v_EntityID = inst.Info.x;
        v_Unlit = inst.Info.y;
        gl_Position = u_ViewProjection * iw;
        return;
    }
#endif

    vec4 pos = vec4(a_Position, 1.0);
    vec3 nrm = a_Normal;
    float morph = TerrainMorph();
    if (morph > 0.0) { pos.y += a_Morph.x * morph; nrm = normalize(nrm + a_MorphNormal * morph); }
    vec4 prevPos = pos;
    ApplyMorphs(pos, prevPos, nrm);
    if (u_Skinned == 1) {
        mat4 skin = a_Weights.x * u_Bones[a_Bones.x] + a_Weights.y * u_Bones[a_Bones.y]
                  + a_Weights.z * u_Bones[a_Bones.z] + a_Weights.w * u_Bones[a_Bones.w];
#ifndef MDB_WEB
        mat4 prevSkin = a_Weights.x * u_PrevBones[a_Bones.x] + a_Weights.y * u_PrevBones[a_Bones.y]
                      + a_Weights.z * u_PrevBones[a_Bones.z] + a_Weights.w * u_PrevBones[a_Bones.w];
        prevPos = prevSkin * prevPos;
#endif
        pos = skin * pos;
#ifdef MDB_WEB
        prevPos = pos;
#endif
        nrm = mat3(skin) * nrm;           // bones carry no non-uniform scale in practice
    }
    vec4 world = inst.Model * pos;
    world = ApplyWind(world, pos.xyz, inst, u_SceneWindTime, a_Wind);
    // Motion vectors: this frame and last, without the TAA jitter. Skinned parts are skinned with last frame's palette
    // too (desktop), so their limbs carry their own motion.
    vec4 prevWorld = ApplyWind(inst.PrevModel * prevPos, prevPos.xyz, inst, u_SceneWindTimePrev, a_Wind);
#ifdef MDB_GRAPH_VERTEX
    {
        vec3 gN = normalize(mat3(inst.Normal) * nrm);
        vec2 gUV = a_TexCoord * (1.0 + vec2(inst.Normal[0].w, inst.Normal[1].w)) + inst.Normal[3].xy;
        world.xyz += GraphOffset(world.xyz, gN, gUV, u_SceneWindTime);
        prevWorld.xyz += GraphOffset(prevWorld.xyz, gN, gUV, u_SceneWindTimePrev);
    }
#endif
    v_CurClip = u_CurViewProjection * world;
    v_PrevClip = u_PrevViewProjection * prevWorld;
    v_WorldPos = world.xyz;
    v_Normal = mat3(inst.Normal) * nrm;   // correct under non-uniform scaling
    // A material's texture placement and normal strength ride in the Normal matrix's padding (Scene.cpp SetSurfaceExtras):
    // zeros = no change
    v_TexCoord = a_TexCoord * (1.0 + vec2(inst.Normal[0].w, inst.Normal[1].w)) + inst.Normal[3].xy;
    v_Color = inst.Color * a_VertexColor;   // sRGB-style both: pow(a*b, 2.2) = pow(a, 2.2) * pow(b, 2.2) in lit.frag
    v_Parallax = inst.Normal[3].z;
    v_Lightmap = vec3(a_LightmapUV * inst.Lightmap.xy + inst.Lightmap.zw, inst.Normal[3].w - 1.0);   // (w = page + 2; 1 = none)
    v_Surface = vec4(inst.Surface.xy, 1.0 - float(inst.Info.z) / 1000.0, 1.0 - inst.Normal[2].w);   // Info.z: 1000 x (1 - specular)
    v_Emissive = inst.Emissive.rgb;
    v_EntityID = inst.Info.x;
    v_Unlit = inst.Info.y;
    gl_Position = u_ViewProjection * world;
}
