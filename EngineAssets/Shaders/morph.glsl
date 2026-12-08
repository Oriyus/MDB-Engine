// Blend shapes (morph targets, Renderer/Model): up to 8 targets of this part, added to the vertex before skinning.
// Desktop only (Scene.cpp SetMorph; the web build has no blend shapes). The deltas of a part: slot s of vertex v at
// u_MorphBase + (s x u_MorphVerts + v) x 2 = (position, normal). Weights by component (a vec4 indexed by a loop
// variable read wrong values on one driver, so the 8 terms are written out).
#ifndef MDB_WEB
uniform int u_MorphCount;            // 0: none
uniform int u_MorphBase;
uniform int u_MorphVerts;
uniform ivec4 u_MorphSlots[2];
uniform vec4 u_MorphWeights[2];
uniform vec4 u_MorphPrev[2];         // last frame's (motion vectors)
layout(std430, binding = 18) readonly buffer MorphDeltas { vec4 u_MorphDeltas[]; };

void MorphTerm(int count, int k, int slot, float w, float wp, inout vec3 p, inout vec3 pp, inout vec3 n) {
    if (k >= count) return;
    int at = u_MorphBase + (slot * u_MorphVerts + gl_VertexID) * 2;
    vec3 d = u_MorphDeltas[at].xyz;
    p += d * w;
    pp += d * wp;
    n += u_MorphDeltas[at + 1].xyz * w;
}
// pos / prevPos / nrm: the vertex now and last frame (prevPos starts equal to pos)
void ApplyMorphs(inout vec4 pos, inout vec4 prevPos, inout vec3 nrm) {
    int c = u_MorphCount;
    if (c <= 0) return;
    vec3 p = vec3(0.0), pp = vec3(0.0), n = vec3(0.0);
    MorphTerm(c, 0, u_MorphSlots[0].x, u_MorphWeights[0].x, u_MorphPrev[0].x, p, pp, n);
    MorphTerm(c, 1, u_MorphSlots[0].y, u_MorphWeights[0].y, u_MorphPrev[0].y, p, pp, n);
    MorphTerm(c, 2, u_MorphSlots[0].z, u_MorphWeights[0].z, u_MorphPrev[0].z, p, pp, n);
    MorphTerm(c, 3, u_MorphSlots[0].w, u_MorphWeights[0].w, u_MorphPrev[0].w, p, pp, n);
    MorphTerm(c, 4, u_MorphSlots[1].x, u_MorphWeights[1].x, u_MorphPrev[1].x, p, pp, n);
    MorphTerm(c, 5, u_MorphSlots[1].y, u_MorphWeights[1].y, u_MorphPrev[1].y, p, pp, n);
    MorphTerm(c, 6, u_MorphSlots[1].z, u_MorphWeights[1].z, u_MorphPrev[1].z, p, pp, n);
    MorphTerm(c, 7, u_MorphSlots[1].w, u_MorphWeights[1].w, u_MorphPrev[1].w, p, pp, n);
    pos.xyz += p;
    prevPos.xyz += pp;
    nrm = normalize(nrm + n);
}
#else
void ApplyMorphs(inout vec4 pos, inout vec4 prevPos, inout vec3 nrm) {}
#endif
