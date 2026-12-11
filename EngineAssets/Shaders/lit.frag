#version 450 core

in vec3 v_WorldPos;
in vec3 v_Normal;
in vec2 v_TexCoord;
in vec4  v_Color;            // per instance (DrawList), or per vertex (foliage.vert): rgb sRGB-style, a alpha
flat in float v_Parallax;    // parallax occlusion depth (texture repeats), 0 = none: the normal map's alpha is height
in vec3 v_Lightmap;          // xy: the lightmap page's uv, z: page + 1 (0 = none: Renderer/Lightmap)
flat in vec4  v_Surface;     // metallic, roughness, specular (KHR_materials_specular factor x Mesh Renderer Specular), normal strength
flat in vec3  v_Emissive;
flat in int   v_EntityID;
flat in int   v_Unlit;

layout(location = 0) out vec4 FragColor;
layout(location = 1) out int  EntityID;
layout(location = 2) out vec2 Velocity;    // motion vector (UV this frame - last frame); written only while enabled
uniform int u_OIT;          // 1: the order-independent see-through pass (SceneRenderer): weighted sums, not a blended colour
in vec4 v_CurClip;
in vec4 v_PrevClip;

#include "lights.glsl"
#include "cloud_shadow.glsl"
#include "water_caustics.glsl"
const float PI = 3.14159265359;
const float kUnlitGlow = 4.0;   // unlit objects (light markers) are drawn as hot, glowing emitters

uniform sampler2D        u_Texture;          // unit 0: albedo
uniform sampler2DArray   u_SunShadowMap;     // unit 2: one layer per cascade
uniform sampler2D        u_NormalMap;        // unit 3
uniform sampler2D        u_MetalRoughMap;    // unit 4
uniform sampler2D        u_EmissiveMap;      // unit 5

uniform int  u_UseTexture;
uniform int  u_UseNormalMap;
uniform int  u_UseMetalRough;
uniform int  u_UseEmissive;
uniform int  u_DoubleSided;      // 1: back faces are drawn too (Mesh Renderer / material Double-sided)
uniform int  u_ViewMode;        // editor view mode: 0 rendered (never set by the game), 1 solid, 2 textured

// Terrain (Scene/Terrain.h): four layers blended by a weight map over the terrain (v_TexCoord 0..1 across it)
uniform int       u_Terrain;            // 1: this batch is a terrain chunk
#if defined(MDB_WEB) && defined(MDB_GRAPH)
// A shader graph on the web: never a terrain, and its own textures need the units (16 per fragment shader)
#define u_TerrainSplat u_Texture
#define u_TerrainLayer0 u_Texture
#define u_TerrainLayer1 u_Texture
#define u_TerrainLayer2 u_Texture
#define u_TerrainLayer3 u_Texture
#else
uniform sampler2D u_TerrainSplat;       // unit 9: RGBA = weights of layers 0..3
uniform sampler2D u_TerrainLayer0;      // units 10..13: each layer's colour texture (optional, repeating)
uniform sampler2D u_TerrainLayer1;
uniform sampler2D u_TerrainLayer2;
uniform sampler2D u_TerrainLayer3;
#endif
#ifndef MDB_WEB
uniform sampler2D u_TerrainSurface0;    // units 14..17: each layer's packed maps (optional, linear, same repeat):
uniform sampler2D u_TerrainSurface1;    //   RG = normal X / Y (0..1, Z rebuilt), B = roughness, A = height
uniform sampler2D u_TerrainSurface2;
uniform sampler2D u_TerrainSurface3;
#endif
uniform vec4  u_TerrainUseTex;          // per layer: 1 = has a colour texture
uniform ivec4 u_TerrainMaps;            // per layer: which packed maps it has (1 normal, 2 roughness, 4 height)
#ifdef MDB_WEB
// The web build has 16 textures per fragment shader: no packed layer maps (the colour samplers stand in, never read)
#define u_TerrainSurface0 u_TerrainLayer0
#define u_TerrainSurface1 u_TerrainLayer1
#define u_TerrainSurface2 u_TerrainLayer2
#define u_TerrainSurface3 u_TerrainLayer3
#define u_TerrainMaps ivec4(0)
#endif
uniform float u_MipBias;        // render scale: log2(render / output size), so textures keep the output's sharpness (0 = none)
uniform vec4  u_TerrainNormalStrength;  // per layer: scales the normal map's tilt
uniform vec4  u_TerrainColor[4];        // rgb sRGB-style tint, a roughness (times the roughness map)
uniform vec4  u_TerrainTiling;          // per layer: metres per repeat
uniform vec2  u_TerrainSize;            // the terrain's metres in X / Z
uniform float u_TerrainBlend;           // 0 = plain weights, 1 = height blending
uniform vec4  u_TerrainVariation;       // per layer: 0 = plain repeat, 1 = full stochastic (hex) tiling

// One layer at one point: its colour and its surface = tangent normal XY (in the terrain's UV axes, -1..1),
// roughness factor (1 without a map) and height (the height map, else the colour's brightness; 0.5 without either)
struct TerrainTap { vec4 color; vec4 surf; };

TerrainTap TerrainFetch(sampler2D col, sampler2D surf, bool useCol, int maps, vec2 uv, vec2 dx, vec2 dy, mat2 rot) {
    TerrainTap t;
    vec2 gx = rot * dx * exp2(u_MipBias), gy = rot * dy * exp2(u_MipBias);   // (render scale: the output's detail)
    t.color = useCol ? textureGrad(col, uv, gx, gy) : vec4(1.0);
    t.surf = vec4(0.0, 0.0, 1.0, useCol ? dot(t.color.rgb, vec3(0.2126, 0.7152, 0.0722)) : 0.5);
    if (maps != 0) {
        vec4 s = textureGrad(surf, uv, gx, gy);
        if ((maps & 1) != 0) t.surf.xy = transpose(rot) * (s.rg * 2.0 - 1.0);   // back from the copy's turn
        if ((maps & 2) != 0) t.surf.z = s.b;
        if ((maps & 4) != 0) t.surf.w = s.a;
    }
    return t;
}

// ------------------------------------------------------------ stochastic tiling
// Hex-tiling (Mikkelsen 2022, "Practical Real-Time Hex-Tiling"): the plane is covered by a triangle grid, and every
// grid vertex owns a copy of the texture at a random offset and turn. A point takes the three copies of its
// triangle's corners, weighted by its barycentrics sharpened (power 7) and by the copies' heights, so the seams
// fall along the texture's own low parts instead of cross-fading into mush. Colour and maps use the same copies;
// a copy's normal is turned back by its turn. The derivatives are the plain ones turned with each copy, so the
// mip level is unchanged (no seams, no blur).
uint TileHash(ivec2 v, uint seed) {
    uint h = uint(v.x) * 0x8da6b343u ^ uint(v.y) * 0xd8163841u ^ seed * 0xcb1ab31fu;
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    return h;
}
vec3 TileRandom(ivec2 v, uint seed) {         // offset x, offset y, turn: 0..1
    uint h = TileHash(v, seed);
    return vec3(h & 0x3FFu, (h >> 10) & 0x3FFu, (h >> 20) & 0x3FFu) / 1023.0;
}
TerrainTap HexCopy(sampler2D col, sampler2D surf, bool useCol, int maps, vec2 st, vec2 dx, vec2 dy, ivec2 v,
                   float amount, uint seed) {
    vec3 r = TileRandom(v, seed);
    float a = (r.z * 2.0 - 1.0) * 3.14159265 * amount;
    mat2 rot = mat2(cos(a), sin(a), -sin(a), cos(a));
    vec2 cen = vec2(float(v.x) + 0.5 * float(v.y), 0.8660254 * float(v.y)) / 3.4641016;   // the vertex in st
    return TerrainFetch(col, surf, useCol, maps, rot * (st - cen) + cen + r.xy, dx, dy, rot);   // offset: always a whole repeat; Variation turns
}
TerrainTap TerrainSample(sampler2D col, sampler2D surf, bool useCol, int maps, vec2 st, vec2 dx, vec2 dy,
                         float amount, uint seed) {
    if (amount <= 0.0) return TerrainFetch(col, surf, useCol, maps, st, dx, dy, mat2(1.0));
    vec2 g = st * 3.4641016;                                  // 2 sqrt(3): about three hexes per repeat
    vec2 skew = vec2(g.x - 0.57735027 * g.y, 1.15470054 * g.y);   // lattice (1, 0), (0.5, sqrt(3)/2) -> unit square
    ivec2 base = ivec2(floor(skew));
    vec2 f = fract(skew);
    float z = 1.0 - f.x - f.y;
    float s = step(0.0, -z), s2 = 2.0 * s - 1.0;
    vec3 bw = vec3(-z * s2, s - f.y * s2, s - f.x * s2);
    ivec2 v1 = base + ivec2(s, s), v2 = base + ivec2(s, 1.0 - s), v3 = base + ivec2(1.0 - s, s);
    TerrainTap c1 = HexCopy(col, surf, useCol, maps, st, dx, dy, v1, amount, seed);
    TerrainTap c2 = HexCopy(col, surf, useCol, maps, st, dx, dy, v2, amount, seed);
    TerrainTap c3 = HexCopy(col, surf, useCol, maps, st, dx, dy, v3, amount, seed);
    vec3 d = mix(vec3(1.0), vec3(c1.surf.w, c2.surf.w, c3.surf.w), 0.6);
    vec3 w = d * pow(bw, vec3(7.0));
    w /= max(w.x + w.y + w.z, 1e-6);
    TerrainTap t;
    t.color = w.x * c1.color + w.y * c2.color + w.z * c3.color;
    t.surf  = w.x * c1.surf  + w.y * c2.surf  + w.z * c3.surf;
    return t;
}

// The terrain's surface here: albedo (linear), its sRGB colour without textures (solid view), roughness and the
// normal in tangent space (UV axes; (0, 0, 1) without normal maps). Height blending takes each layer's height
// (its height map, else its colour's brightness), so where layers meet, the higher one (stones, thick grass) shows
// through first instead of a soft cross-fade. A layer that isn't painted here is not sampled.
#ifdef MDB_TERRAIN_GRAPH
// Layers drawn by shader graphs (MDB_TG<n>: Scene.cpp UpdateTerrainGraphs): defined after the graph code below
TerrainTap TerrainGraphTap(int layer, vec2 st);
#endif
void TerrainSurface(vec2 uv, out vec3 albedo, out vec3 flatColor, out float rough, out vec3 tanNormal) {
    vec4 w = texture(u_TerrainSplat, uv);
    float total = w.x + w.y + w.z + w.w;
    w = total > 1e-4 ? w / total : vec4(1.0, 0.0, 0.0, 0.0);
    vec2 p = uv * u_TerrainSize;                       // metres across the terrain
    vec2 px = dFdx(p), py = dFdy(p);                   // taken here, before the per-layer branches
    vec4 inv = 1.0 / u_TerrainTiling;
    vec4 painted = step(1e-3, w);
    bvec4 useTex = greaterThan(u_TerrainUseTex, vec4(0.5));
    TerrainTap none = TerrainTap(vec4(1.0), vec4(0.0, 0.0, 1.0, 0.5));
    TerrainTap t0 = none, t1 = none, t2 = none, t3 = none;
#ifdef MDB_TG0
    t0 = TerrainGraphTap(0, p * inv.x);             // outside the branch: graph nodes sample with implicit derivatives
#else
    if (painted.x > 0.5 && (useTex.x || u_TerrainMaps.x != 0))
        t0 = TerrainSample(u_TerrainLayer0, u_TerrainSurface0, useTex.x, u_TerrainMaps.x, p * inv.x, px * inv.x, py * inv.x, u_TerrainVariation.x, 1u);
#endif
#ifdef MDB_TG1
    t1 = TerrainGraphTap(1, p * inv.y);             // outside the branch: graph nodes sample with implicit derivatives
#else
    if (painted.y > 0.5 && (useTex.y || u_TerrainMaps.y != 0))
        t1 = TerrainSample(u_TerrainLayer1, u_TerrainSurface1, useTex.y, u_TerrainMaps.y, p * inv.y, px * inv.y, py * inv.y, u_TerrainVariation.y, 2u);
#endif
#ifdef MDB_TG2
    t2 = TerrainGraphTap(2, p * inv.z);             // outside the branch: graph nodes sample with implicit derivatives
#else
    if (painted.z > 0.5 && (useTex.z || u_TerrainMaps.z != 0))
        t2 = TerrainSample(u_TerrainLayer2, u_TerrainSurface2, useTex.z, u_TerrainMaps.z, p * inv.z, px * inv.z, py * inv.z, u_TerrainVariation.z, 3u);
#endif
#ifdef MDB_TG3
    t3 = TerrainGraphTap(3, p * inv.w);             // outside the branch: graph nodes sample with implicit derivatives
#else
    if (painted.w > 0.5 && (useTex.w || u_TerrainMaps.w != 0))
        t3 = TerrainSample(u_TerrainLayer3, u_TerrainSurface3, useTex.w, u_TerrainMaps.w, p * inv.w, px * inv.w, py * inv.w, u_TerrainVariation.w, 4u);
#endif
    if (u_TerrainBlend > 0.0) {
        vec4 h = vec4(t0.surf.w, t1.surf.w, t2.surf.w, t3.surf.w);
        vec4 c = w + h * 0.6 * painted;                    // a layer that isn't painted here never shows
        float top = max(max(c.x, c.y), max(c.z, c.w)) - 0.15;
        vec4 b = max(c - top, 0.0);
        b /= max(b.x + b.y + b.z + b.w, 1e-4);
        w = mix(w, b, u_TerrainBlend);
    }
    vec3 c0 = pow(u_TerrainColor[0].rgb, vec3(2.2)), c1 = pow(u_TerrainColor[1].rgb, vec3(2.2));
    vec3 c2 = pow(u_TerrainColor[2].rgb, vec3(2.2)), c3 = pow(u_TerrainColor[3].rgb, vec3(2.2));
    albedo = c0 * t0.color.rgb * w.x + c1 * t1.color.rgb * w.y + c2 * t2.color.rgb * w.z + c3 * t3.color.rgb * w.w;
    flatColor = u_TerrainColor[0].rgb * w.x + u_TerrainColor[1].rgb * w.y + u_TerrainColor[2].rgb * w.z + u_TerrainColor[3].rgb * w.w;
    rough = dot(w, vec4(u_TerrainColor[0].a * t0.surf.z, u_TerrainColor[1].a * t1.surf.z,
                        u_TerrainColor[2].a * t2.surf.z, u_TerrainColor[3].a * t3.surf.z));
    // Normals: each layer's tilt scaled by its strength, Z rebuilt, blended by the final weights
    vec4 k = u_TerrainNormalStrength;
    vec2 n0 = t0.surf.xy * k.x, n1 = t1.surf.xy * k.y, n2 = t2.surf.xy * k.z, n3 = t3.surf.xy * k.w;
    tanNormal = w.x * vec3(n0, sqrt(max(1.0 - dot(n0, n0), 0.0))) + w.y * vec3(n1, sqrt(max(1.0 - dot(n1, n1), 0.0)))
              + w.z * vec3(n2, sqrt(max(1.0 - dot(n2, n2), 0.0))) + w.w * vec3(n3, sqrt(max(1.0 - dot(n3, n3), 0.0)));
    tanNormal = normalize(tanNormal);
}


// Transparency: 0 opaque, 1 cutout (discard below u_AlphaCutoff), 2 blend (premultiplied output)
uniform int   u_AlphaMode;
uniform float u_AlphaCutoff;

uniform vec3  u_ViewPos;
uniform float u_Ambient;        // strength of the procedural sky light


uniform int   u_HasSun;
uniform vec3  u_SunDir;
uniform vec3  u_SunColor;
uniform int   u_SunShadow;
// Cascaded sun shadows: cascade c covers view depth up to u_CascadeSplits[c]
const int MAX_CASCADES = 4;
uniform int   u_CascadeCount;
uniform float u_CascadeSplits[MAX_CASCADES];   // a float array: indexing a vec4 by a loop variable misbehaves on some drivers
uniform vec4  u_ViewRow;      // row 2 of the camera view matrix: view depth = -dot(u_ViewRow, (p, 1))
uniform mat4  u_SunVP[MAX_CASCADES];
uniform float u_SunBias[MAX_CASCADES];      // depth units of that cascade
uniform float u_SunTexel[MAX_CASCADES];     // world size of one texel, for the normal offset
uniform int   u_CascadeDebug;

float ViewDepth() { return -dot(u_ViewRow, vec4(v_WorldPos, 1.0)); }

// The cascade covering this pixel, or u_CascadeCount when it is beyond the shadow distance
int SunCascade(float depth) {
    int c = 0;
    while (c < u_CascadeCount && depth > u_CascadeSplits[c]) c++;
    return c;
}

float SampleCascade(int c, vec3 N, vec3 L) {
    vec4 lp = u_SunVP[c] * vec4(v_WorldPos + N * u_SunTexel[c] * 2.0, 1.0);
    vec3 p = lp.xyz / lp.w * 0.5 + 0.5;
    if (p.z > 1.0 || p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0) return 0.0;

    float bias = max(u_SunBias[c] * (1.0 - dot(N, L)), u_SunBias[c] * 0.1);
    vec2 texel = 1.0 / vec2(textureSize(u_SunShadowMap, 0).xy);

    float shadow = 0.0;
    for (int x = -1; x <= 1; x++) {
        for (int y = -1; y <= 1; y++) {
            float closest = textureLod(u_SunShadowMap, vec3(p.xy + vec2(x, y) * texel, float(c)), 0.0).r;
            shadow += (p.z - bias > closest) ? 1.0 : 0.0;
        }
    }
    return shadow / 9.0;
}

// How much of the sun's real-time shadow is there at this depth (1 inside the cascades, fading to 0 past the last)
float SunShadowReach() {
    if (u_CascadeCount <= 0) return 0.0;
    float depth = ViewDepth();
    int last = u_CascadeCount - 1;
    float end = u_CascadeSplits[last];
    float start = last == 0 ? 0.0 : u_CascadeSplits[last - 1];
    float band = 0.1 * (end - start);
    return 1.0 - clamp((depth - (end - band)) / max(band, 1e-4), 0.0, 1.0);
}

float SunShadow(vec3 N, vec3 L) {
    float depth = ViewDepth();
    int c = SunCascade(depth);
    if (c >= u_CascadeCount) return 0.0;
    float shadow = SampleCascade(c, N, L);

    // The last 10% of a cascade blends into the next one; the last cascade fades out instead
    float end = u_CascadeSplits[c];
    float start = c == 0 ? 0.0 : u_CascadeSplits[c - 1];
    float band = 0.1 * (end - start);
    float t = clamp((depth - (end - band)) / max(band, 1e-4), 0.0, 1.0);
    if (t > 0.0) {
        if (c + 1 < u_CascadeCount) shadow = mix(shadow, SampleCascade(c + 1, N, L), t);
        else shadow *= 1.0 - t;
    }
    return shadow;
}

// ------------------------------------------------------------ PBR building blocks
float DistributionGGX(float NdotH, float a) {          // how many microfacets face the half vector
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

float GeometrySchlick(float NdotX, float k) {
    return NdotX / (NdotX * (1.0 - k) + k);
}

float GeometrySmith(float NdotV, float NdotL, float rough) {   // microfacet self-shadowing
    float r = rough + 1.0;
    float k = r * r / 8.0;
    return GeometrySchlick(NdotV, k) * GeometrySchlick(NdotL, k);
}

// Surfaces reflect more at grazing angles, up to F90 (1, or the specular factor for non-metals: KHR_materials_specular)
vec3 FresnelSchlick(float cosTheta, vec3 F0, vec3 F90) {
    return F0 + (F90 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// Cook-Torrance for one light. "radiance" is multiplied by PI so a light of intensity 1
// lights a white surface facing it to about 1.0, like the old shader did.
vec3 Shade(vec3 N, vec3 V, vec3 L, vec3 albedo, float metallic, float rough, vec3 F0, vec3 F90,
           vec3 radiance, float shadow) {
    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= 0.0) return vec3(0.0);

    vec3  H = normalize(V + L);
    float NdotV = max(dot(N, V), 1e-4);
    float NdotH = max(dot(N, H), 0.0);

    float D = DistributionGGX(NdotH, rough * rough);
    float G = GeometrySmith(NdotV, NdotL, rough);
    vec3  F = FresnelSchlick(max(dot(H, V), 0.0), F0, F90);

    vec3 specular = D * G * F / (4.0 * NdotV * NdotL + 1e-4);
    vec3 kD = (1.0 - F) * (1.0 - metallic);             // metals have no diffuse

    return (1.0 - shadow) * (kD * albedo / PI + specular) * radiance * PI * NdotL;
}

// Shade for point, spot and area lights: diffuse towards L, the highlight towards Ls (the same for a plain light: then
// it equals Shade). specScale: an area light's energy normalisation (Karis 2013: the highlight of a long or wide light
// spreads its energy along it: alpha / alpha' per stretched direction)
vec3 ShadeArea(vec3 N, vec3 V, vec3 L, vec3 Ls, vec3 albedo, float metallic, float rough, vec3 F0, vec3 F90,
               vec3 radiance, float shadow, float specScale) {
    float NdotL = max(dot(N, L), 0.0), NdotLs = max(dot(N, Ls), 0.0);
    if (NdotL <= 0.0 && NdotLs <= 0.0) return vec3(0.0);
    float NdotV = max(dot(N, V), 1e-4);
    vec3  H = normalize(V + Ls);
    float D = DistributionGGX(max(dot(N, H), 0.0), rough * rough);
    float G = GeometrySmith(NdotV, NdotLs, rough);
    vec3  F = FresnelSchlick(max(dot(H, V), 0.0), F0, F90);
    vec3 specular = D * G * F / (4.0 * NdotV * NdotLs + 1e-4) * NdotLs * specScale;
    vec3 Fd = FresnelSchlick(max(dot(normalize(V + L), V), 0.0), F0, F90);
    vec3 kD = (1.0 - Fd) * (1.0 - metallic);
    return (1.0 - shadow) * (kD * albedo / PI * NdotL + specular) * radiance * PI;
}
// specScale for a light (1 unless it is a tube or a rect): rough = the roughness used, sd = distance to the highlight point
float AreaSpecScale(vec4 extra, vec4 area, float rough, float sd) {
    if (extra.z < 0.5) return 1.0;
    float a = max(rough * rough, 0.002), k = 0.5 / max(sd, 1e-3);
    float s = a / min(a + length(area.xyz) * k, 1.0);
    if (extra.z > 1.5) s *= a / min(a + area.w * k, 1.0);
    return s;
}

// Normal mapping without a tangent attribute: the tangent frame is rebuilt per pixel
// from screen-space derivatives of position and UV.
vec3 PerturbNormal(vec3 N, vec3 p, vec2 uv, vec3 mapN) {
    vec3 dp1 = dFdx(p), dp2 = dFdy(p);
    vec2 duv1 = dFdx(uv), duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, N);
    vec3 dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float m = max(dot(T, T), dot(B, B));
    if (m < 1e-20) return N;
    float invmax = inversesqrt(m);
    return normalize(mat3(T * invmax, B * invmax, N) * mapN);
}

// Parallax occlusion mapping: the texture coordinate where the view ray, entering the surface at uv, meets the height
// field (the normal map's alpha, white = high) sunk `depth` texture repeats deep. The ray is marched in layers (more
// at grazing angles), then the crossing is found between the last two (a secant step). Same derivative tangent frame
// as PerturbNormal; the height is read with the surface's own derivatives (no seams between steps).
#ifdef MDB_PARALLAX
vec2 ParallaxUV(vec2 uv, vec3 V, vec3 N, vec3 p, float depth) {
    vec3 dp1 = dFdx(p), dp2 = dFdy(p);
    vec2 duv1 = dFdx(uv), duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, N), dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float m = max(dot(T, T), dot(B, B));
    if (m < 1e-20) return uv;
    float inv = inversesqrt(m);
    vec3 v = vec3(dot(V, T * inv), dot(V, B * inv), dot(V, N));
    if (v.z <= 0.02) return uv;
    depth *= smoothstep(0.02, 0.25, v.z);                  // fades out towards grazing angles (no smearing at outlines)
    float layers = mix(32.0, 8.0, v.z);
    vec2 step_ = v.xy / max(v.z, 0.15) * depth / layers;   // the ray's move across the texture per layer
    float layerDepth = 1.0 / layers;
    vec2 cur = uv;
    float rayDepth = 0.0;
    float surf = 1.0 - textureGrad(u_NormalMap, cur, duv1, duv2).a;
    for (int i = 0; i < 32; i++) {
        if (rayDepth >= surf) break;
        cur -= step_;
        rayDepth += layerDepth;
        surf = 1.0 - textureGrad(u_NormalMap, cur, duv1, duv2).a;
    }
    vec2 prev = cur + step_;
    float after = surf - rayDepth;
    float before = (1.0 - textureGrad(u_NormalMap, prev, duv1, duv2).a) - (rayDepth - layerDepth);
    float w = after / min(after - before, -1e-5);
    return mix(cur, prev, clamp(w, 0.0, 1.0));
}
#endif

// ------------------------------------------------------------ stand-in environment
// A simple sky gradient (linear values). Replaced by a real HDR skybox later.
vec3 Env(vec3 d) {
    vec3 ground  = vec3(0.010, 0.010, 0.012);
    vec3 horizon = vec3(0.045, 0.050, 0.060);
    vec3 sky     = vec3(0.050, 0.090, 0.180);
    return d.y > 0.0 ? mix(horizon, sky, sqrt(d.y)) : mix(horizon, ground, sqrt(-d.y));
}

// Analytic fit of the "split-sum" environment BRDF (Lazarov), saves a lookup texture
vec3 EnvBRDFApprox(vec3 F0, vec3 F90, float rough, float NdotV) {
    const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    const vec4 c1 = vec4( 1.0,  0.0425,  1.040, -0.040);
    vec4 r = rough * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
    vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
    return F0 * AB.x + F90 * AB.y;       // B is the grazing part: it scales with F90 (F90 = 1: as before)
}

uniform samplerCube u_IrradianceMap;   // unit 6
uniform samplerCube u_PrefilterMap;    // unit 7
uniform int   u_UseIBL;

// Ambient occlusion (SSAO, computed from the depth pre-pass before this pass): it dims only the light from the sky and
// the environment, not the sun or the lamps. Half resolution (AO, view depth): the 4 nearest texels weighted by
// distance and by how close their depth is to this pixel's (no bleeding across silhouettes)
#ifndef MDB_WEB
uniform sampler2D u_AOMap;        // unit 21 (the web build applies AO after lighting: ao_apply.frag)
#endif
uniform int   u_AOOn;             // 0: no AO here (applied afterwards, or off)
uniform float u_AOStrength;
uniform vec2  u_AOScreen;         // the full-resolution target's size
uniform int   u_SunContact;       // contact shadows for the sun too (ShadowSettings::SunContact)
float AmbientOcclusion() {
#ifdef MDB_WEB
    return 1.0;
#else
    if (u_AOOn != 1) return 1.0;
    vec2 size = vec2(textureSize(u_AOMap, 0));
    vec2 f = gl_FragCoord.xy / u_AOScreen * size - 0.5;
    vec2 base = floor(f), t = f - base;
    float z0 = (u_ContactVP * vec4(v_WorldPos, 1.0)).w;   // view depth (the same jittered camera)
    float tolerance = 0.02 * z0 + 0.01;
    float sum = 0.0, weights = 0.0;
    for (int k = 0; k < 4; k++) {
        vec2 c = vec2(k & 1, k >> 1);
        vec2 s = texelFetch(u_AOMap, clamp(ivec2(base + c), ivec2(0), ivec2(size) - 1), 0).rg;
        float w = ((c.x > 0.5 ? t.x : 1.0 - t.x) * (c.y > 0.5 ? t.y : 1.0 - t.y) + 1e-3) / (1.0 + abs(s.y - z0) / tolerance);
        sum += s.x * w;
        weights += w;
    }
    return mix(1.0, sum / weights, u_AOStrength);
#endif
}
// Screen-space reflections (SceneRenderer, Scene::Reflections; compiled in only with MDB_SSR): the reflection ray is
// marched through this frame's opaque depth (u_ContactDepth, the jittered camera u_ContactVP) evenly in screen space,
// then refined; a hit is looked up in last frame's resolved picture (u_SSRColor, the TAA history) where that point was
// then (u_SSRPrevVP). a = how much to trust it: faded with roughness, at the screen's edges, towards the ray's end and
// for rays coming back at the camera.
#if defined(MDB_SSR) && !defined(MDB_WEB) && !defined(MDB_GRAPH)
uniform int u_SSROn;
uniform sampler2D u_SSRColor;     // unit 33
uniform mat4 u_SSRPrevVP;
uniform vec4 u_SSRParams;         // intensity, max distance (m), max roughness, thickness (m)
float SSRViewDepth(vec2 ndc) {
    float n = u_ContactNearFar.x, f = u_ContactNearFar.y, z = textureLod(u_ContactDepth, ndc * 0.5 + 0.5, 0.0).r * 2.0 - 1.0;
    return 2.0 * n * f / (f + n - z * (f - n));
}
vec4 ScreenReflection(vec3 P, vec3 Ng, vec3 R, vec3 V, float rough) {
    if (u_SSROn != 1 || u_SSRParams.x <= 0.0) return vec4(0.0);
    float roughFade = 1.0 - smoothstep(u_SSRParams.z * 0.6, u_SSRParams.z, rough);
    float facing = 1.0 - smoothstep(0.25, 0.75, dot(R, V));          // rays back at the camera leave the screen's depth
    if (roughFade * facing <= 0.0) return vec4(0.0);
    float viewDepth = (u_ContactVP * vec4(P, 1.0)).w;
    vec3 start = P + Ng * (0.01 + 0.002 * viewDepth);
    float len = u_SSRParams.y;
    vec3 end = start + R * len;
    vec4 c0 = u_ContactVP * vec4(start, 1.0), c1 = u_ContactVP * vec4(end, 1.0);
    float nearW = u_ContactNearFar.x * 1.5;
    if (c1.w < nearW) {                                              // stop in front of the near plane
        float tc = (c0.w - nearW) / max(c0.w - c1.w, 1e-5);
        c1 = mix(c0, c1, tc);
        end = mix(start, end, tc);
    }
    // Screen position and 1 / depth interpolate linearly in screen space
    float k0 = 1.0 / c0.w, k1 = 1.0 / c1.w;
    vec2 s0 = c0.xy * k0, s1 = c1.xy * k1;
    // keep the segment on the screen
    vec2 d = s1 - s0;
    float fEnd = 1.0;
    if (d.x > 1e-6) fEnd = min(fEnd, (1.0 - s0.x) / d.x); else if (d.x < -1e-6) fEnd = min(fEnd, (-1.0 - s0.x) / d.x);
    if (d.y > 1e-6) fEnd = min(fEnd, (1.0 - s0.y) / d.y); else if (d.y < -1e-6) fEnd = min(fEnd, (-1.0 - s0.y) / d.y);
    fEnd = max(fEnd, 0.0);
    float pixels = length(d * fEnd * vec2(textureSize(u_ContactDepth, 0)) * 0.5);
    if (pixels < 2.0) return vec4(0.0);
    const int STEPS = 16;
    float jitter = ShadowNoise();
    float thickness = u_SSRParams.w;
    // March until the ray goes behind what is seen, then find where it crossed (bisection between the last sample in
    // front and this one) and only there ask whether it is a hit (within the thickness) or the ray passing behind
    // something thin. Testing the thickness at the coarse samples themselves made rays that crossed a surface between two
    // far-apart samples miss it, and which ones did changed with the camera's jitter every frame: flicker.
    float fPrev = 0.0, hi = -1.0;
    bool behind = false;
    for (int i = 1; i <= STEPS; i++) {
        float t = (float(i) - 1.0 + jitter) / float(STEPS);
        float f = fEnd * t * t * 0.5 + fEnd * t * 0.5;                 // denser near the start (where hits matter most)
        float rayDepth = 1.0 / mix(k0, k1, f);
        bool now = rayDepth - SSRViewDepth(mix(s0, s1, f)) > 0.0;
        if (now && !behind) {
            float lo = fPrev, h = f;
            for (int k = 0; k < 5; k++) {
                float m = 0.5 * (lo + h);
                if (1.0 / mix(k0, k1, m) - SSRViewDepth(mix(s0, s1, m)) > 0.0) h = m; else lo = m;
            }
            float rd = 1.0 / mix(k0, k1, h);
            float step = abs(rd - 1.0 / mix(k0, k1, lo));
            if (rd - SSRViewDepth(mix(s0, s1, h)) < thickness + 0.01 * rd + step) { hi = h; break; }
        }
        behind = now;
        fPrev = f;
    }
    if (hi < 0.0) return vec4(0.0);
    float w = 1.0 / mix(k0, k1, hi);
    float tWorld = abs(c1.w - c0.w) > 1e-4 * c0.w ? clamp((w - c0.w) / (c1.w - c0.w), 0.0, 1.0) : hi;   // clip space is linear along the ray
    vec3 hitPos = mix(start, end, tWorld);
    vec4 pc = u_SSRPrevVP * vec4(hitPos, 1.0);
    if (pc.w <= 0.0) return vec4(0.0);
    vec2 uv = pc.xy / pc.w * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec4(0.0);
    vec2 edge = smoothstep(vec2(0.0), vec2(0.08), uv) * (1.0 - smoothstep(vec2(0.92), vec2(1.0), uv));
    float endFade = 1.0 - smoothstep(0.7, 1.0, tWorld);
    vec3 c = textureLod(u_SSRColor, uv, 0.0).rgb;
    return vec4(min(c, vec3(64.0)), roughFade * facing * edge.x * edge.y * endFade * u_SSRParams.x);
}
#endif

uniform float u_PrefilterMaxLod;
uniform float u_EnvRot;

// Spin the environment lookup around Y (same function as sky.frag)
vec3 EnvDir(vec3 d) {
    float c = cos(u_EnvRot), s = sin(u_EnvRot);
    return vec3(c * d.x + s * d.z, d.y, -s * d.x + c * d.z);
}

// Reflection probes (SceneRenderer / ReflectionProbes): the scene captured from a point, in a cubemap array layer per
// probe: mips 0..4 = reflections prefiltered for roughness 0..1 (like u_PrefilterMap), mip 5 (4 x 4) = diffuse irradiance.
// Each probe covers a box (u_ProbeInv: world -> box space in metres, u_ProbeHalf.xyz: half size, w: blend distance);
// they come most specific (smallest) first, each taking its share of what the ones before left, and the sky gets the
// rest. Captures are what the scene looked like, ambient intensity included, so they are divided by u_Ambient here
// (the caller multiplies the ambient term by it). The web build (no cubemap arrays) keeps six 2D array layers per probe
// and picks the face itself, in the MDB_WEB_PROBES variant only (16 textures a shader: it gives up the grass shade's).
#if !defined(MDB_WEB) || defined(MDB_WEB_PROBES)
#ifdef MDB_WEB
uniform highp sampler2DArray u_ProbeMaps;   // unit 30: layer = probe x 6 + cube face
vec4 ProbeLod(vec3 d, float layer, float lod) {
    vec3 a = abs(d);
    float face, sc, tc, ma;
    if (a.x >= a.y && a.x >= a.z) { ma = a.x; face = d.x > 0.0 ? 0.0 : 1.0; sc = d.x > 0.0 ? -d.z : d.z; tc = -d.y; }
    else if (a.y >= a.z)          { ma = a.y; face = d.y > 0.0 ? 2.0 : 3.0; sc = d.x; tc = d.y > 0.0 ? d.z : -d.z; }
    else                          { ma = a.z; face = d.z > 0.0 ? 4.0 : 5.0; sc = d.z > 0.0 ? d.x : -d.x; tc = -d.y; }
    vec2 uv = vec2(sc, tc) / max(ma, 1e-6) * 0.5 + 0.5;
    return textureLod(u_ProbeMaps, vec3(uv, layer * 6.0 + face), lod);
}
#else
uniform samplerCubeArray u_ProbeMaps;   // unit 32
vec4 ProbeLod(vec3 d, float layer, float lod) { return textureLod(u_ProbeMaps, vec4(d, layer), lod); }
#endif
uniform int  u_ProbeCount;
uniform mat4 u_ProbeInv[8];
uniform vec4 u_ProbeCenter[8];          // xyz: capture point, w: layer
uniform vec4 u_ProbeHalf[8];
uniform vec4 u_ProbeParams[8];          // x: intensity, y: box projection, z: diffuse
const float kProbeSpecLod = 4.0;
const float kProbeDiffuseLod = 5.0;

void ProbeLighting(vec3 P, vec3 N, vec3 R, float rough, float ambient, inout vec3 diffuseLight, inout vec3 specularLight) {
    if (u_ProbeCount <= 0) return;
    vec3 spec = vec3(0.0), diff = vec3(0.0);
    float left = 1.0;
    for (int i = 0; i < u_ProbeCount && i < 8; i++) {
        vec3 lp = (u_ProbeInv[i] * vec4(P, 1.0)).xyz;
        vec3 halfSize = u_ProbeHalf[i].xyz;
        // Full weight inside the box, faces included (a room's walls, floor and ceiling usually lie on them), fading
        // out over the blend distance outside it; outside, a surface facing away from the box gets nothing (a wall's
        // outer side, the next room's side of a shared wall)
        vec3 d = abs(lp) - halfSize;
        float outside = length(max(d, vec3(0.0)));
        float w = 1.0;
        if (outside > 0.0) {
            vec3 o = sign(lp) * max(d, vec3(0.0)) / outside;
            if (outside >= u_ProbeHalf[i].w || dot(mat3(u_ProbeInv[i]) * N, o) > 0.25) continue;
            w = 1.0 - smoothstep(0.0, u_ProbeHalf[i].w, outside);
        }
        w *= left;
        vec3 dir = R;
        if (u_ProbeParams[i].y > 0.5) {
            // Box projection: where the reflection ray leaves the box, seen from the capture point. The local direction
            // is the world one turned (no scale in this space), so the ray parameter t is the same in both
            vec3 ld = mat3(u_ProbeInv[i]) * R;
            ld = sign(ld) * max(abs(ld), vec3(1e-5)) + vec3(equal(ld, vec3(0.0))) * 1e-5;
            vec3 tFar = max((halfSize - lp) / ld, (-halfSize - lp) / ld);
            float t = max(min(tFar.x, min(tFar.y, tFar.z)), 0.0);   // 0 just outside the box (the blend band)
            vec3 boxDir = normalize(P + R * t - u_ProbeCenter[i].xyz);
            dir = normalize(mix(boxDir, R, rough * rough));   // rough lobes are wide anyway: less bending
        }
        float layer = u_ProbeCenter[i].w;
        float scale = u_ProbeParams[i].x / max(ambient, 1e-3);
        spec += w * ProbeLod(dir, layer, rough * kProbeSpecLod).rgb * scale;
        diff += w * (u_ProbeParams[i].z > 0.5 ? ProbeLod(N, layer, kProbeDiffuseLod).rgb * scale : diffuseLight);
        left -= w;
        if (left < 0.005) break;
    }
    specularLight = spec + specularLight * left;
    diffuseLight = diff + diffuseLight * left;
}
#endif

// Light probe volumes (LightProbeVolumes): grids of points over boxes, each point the cosine-weighted mean light from
// six world directions (an ambient cube), in one 3D atlas: a volume is a slab of layers starting at u_VolumeGrid.w,
// each layer 6 blocks of nx x ny texels (block f = direction f). Blended by the normal's squares, it replaces the sky's
// diffuse light (and what the reflection probes gave) inside the box, fading out over the blend distance; the most
// specific (smallest) volumes come first, each taking its share of what the earlier left. Bakes hold the ambient
// intensity like probe captures (divided out here). Desktop only, not in shader graph programs (samplers).
// Baked lighting (Renderer/Lightmap): the pages, RGBA16F, rgb = the mean radiance arriving (ambient intensity included).
// Desktop, and the web build's MDB_WEB_LIGHTMAPS variant (it gives up the grass shade's texture); not in shader graphs.
#if (!defined(MDB_WEB) || defined(MDB_WEB_LIGHTMAPS)) && !defined(MDB_GRAPH)
#define MDB_LIGHTMAPS 1
uniform highp sampler2DArray u_Lightmaps;   // unit 37 (the web build: 29)
uniform int u_HasLightmaps;
uniform int u_LightmapMaskLayer;  // the lamps' shadowmask pages start at this layer (0 = none)
uniform int u_LightmapSunMask;    // the sun's shadowmask is in the pages' alpha
uniform int u_LightmapDirLayer;   // the light's mean directions start at this layer (0 = none)
// The baked light on a surface whose normal is N (vertex normal Nv, which the bake used): with directions, it follows
// how N faces where the light mostly comes from (d, length = how one-sided): (1 - |d| + N.d) / (1 - |d| + Nv.d), so light
// from all round stays even and light from one side shades like a lamp
vec3 LightmapLight(vec3 N, vec3 Nv) {
    vec3 page = vec3(v_Lightmap.xy, v_Lightmap.z - 1.0);
    vec3 light = texture(u_Lightmaps, page).rgb;
    if (u_LightmapDirLayer > 0) {
        vec3 d = texture(u_Lightmaps, page + vec3(0.0, 0.0, float(u_LightmapDirLayer))).rgb * 2.0 - 1.0;
        float flat0 = 1.0 - min(length(d), 1.0);
        light *= clamp((flat0 + max(dot(N, d), 0.0)) / max(flat0 + max(dot(Nv, d), 0.0), 0.05), 0.0, 3.0);
    }
    return light;
}
#endif
#if !defined(MDB_WEB) && !defined(MDB_GRAPH)
uniform sampler3D u_LightVolumes;        // unit 35
uniform int  u_VolumeCount;
uniform mat4 u_VolumeInv[4];
uniform vec4 u_VolumeHalf[4];            // xyz: half size, w: blend distance
uniform vec4 u_VolumeGrid[4];            // points along x, y, z; first layer
uniform vec4 u_VolumeParams[4];          // x: intensity
uniform vec3 u_VolumeAtlas;

// Texels hold the light premultiplied by the point's weight (alpha: 1, or small inside geometry), so the filtered
// rgb / a leans on the valid points round a surface (leak prevention, LightProbeVolumes::Finish)
vec3 VolumeDir(int i, vec3 g, float face) {
    vec3 t = vec3(face * u_VolumeGrid[i].x + g.x + 0.5, g.y + 0.5, u_VolumeGrid[i].w + g.z + 0.5);
    vec4 c = textureLod(u_LightVolumes, t / u_VolumeAtlas, 0.0);
    return c.rgb / max(c.a, 1e-4);
}

void VolumeLighting(vec3 P, vec3 N, float ambient, inout vec3 diffuseLight) {
    if (u_VolumeCount <= 0) return;
    vec3 diff = vec3(0.0);
    float left = 1.0;
    for (int i = 0; i < u_VolumeCount && i < 4; i++) {
        vec3 lp = (u_VolumeInv[i] * vec4(P, 1.0)).xyz;
        vec3 halfSize = u_VolumeHalf[i].xyz;
        float outside = length(max(abs(lp) - halfSize, vec3(0.0)));
        float w = 1.0;
        if (outside > 0.0) {
            if (outside >= u_VolumeHalf[i].w) continue;
            w = 1.0 - smoothstep(0.0, u_VolumeHalf[i].w, outside);
        }
        w *= left;
        vec3 n = u_VolumeGrid[i].xyz;
        lp += mat3(u_VolumeInv[i]) * N * (2.0 * halfSize / (n - 1.0)) * 0.35;   // a little off the surface (NormalOffset)
        vec3 g = clamp((lp + halfSize) / (2.0 * halfSize) * (n - 1.0), vec3(0.0), n - 1.0);
        vec3 n2 = N * N;
        vec3 c = n2.x * VolumeDir(i, g, N.x >= 0.0 ? 0.0 : 1.0)
               + n2.y * VolumeDir(i, g, N.y >= 0.0 ? 2.0 : 3.0)
               + n2.z * VolumeDir(i, g, N.z >= 0.0 ? 4.0 : 5.0);
        diff += w * c * u_VolumeParams[i].x / max(ambient, 1e-3);
        left -= w;
        if (left < 0.005) break;
    }
    diffuseLight = diff + diffuseLight * left;
}
#endif

#if defined(MDB_GRAPH) || defined(MDB_TERRAIN_GRAPH)
uniform float u_SceneWindTime;   // the scene clock (Time node)
#endif
#if (defined(MDB_GRAPH) || defined(MDB_TERRAIN_GRAPH)) && !defined(MDB_WEB)
// The Scene Depth node (shader graphs): metres from this surface to the opaque scene behind it, along the view.
// Scene::DrawListBatches gives a copy of the scene depth (unit 8) to graphs in the see-through pass only; elsewhere
// (u_HasSceneDepth 0) it reads deep. The web build leaves it out (a fragment shader gets 16 textures there).
#define SG_SCENE_DEPTH_SOURCE
uniform sampler2D u_SceneDepth;
uniform mat4 u_SGProjection;
uniform int u_HasSceneDepth;
float SGViewDistance(float depth) {
    float ndc = depth * 2.0 - 1.0;
    if (u_SGProjection[3][3] > 0.5) return -(ndc - u_SGProjection[3][2]) / u_SGProjection[2][2];   // orthographic
    return u_SGProjection[3][2] / (ndc + u_SGProjection[2][2]);
}
float SGSceneDepth() {
    if (u_HasSceneDepth == 0) return 10000.0;
    float behind = SGViewDistance(texelFetch(u_SceneDepth, ivec2(gl_FragCoord.xy), 0).r);
    return max(behind - SGViewDistance(gl_FragCoord.z), 0.0);
}
// The Scene Color node: a copy of the HDR picture before the see-through pass (opaque scene, sky, decals; with mips
// for Blur), unit 34, given by Scene::DrawListBatches to graphs that use it in that pass (u_HasSceneColor). A spot
// whose depth is in front of this surface (a post standing out of the water) would show that object bent into the
// water, so the straight-behind spot is used there instead.
#define SG_SCENE_COLOR_SOURCE
uniform sampler2D u_SceneColor;
uniform int u_HasSceneColor;
vec3 SGSceneColor(vec2 uv, float blur) {
    if (u_HasSceneColor == 0) return vec3(0.0);
    vec2 size = vec2(textureSize(u_SceneColor, 0));
    vec2 here = gl_FragCoord.xy / size;
    uv = clamp(uv, vec2(0.5) / size, vec2(1.0) - vec2(0.5) / size);
    if (u_HasSceneDepth == 1 && texelFetch(u_SceneDepth, ivec2(uv * size), 0).r < gl_FragCoord.z) uv = here;
    float lod = clamp(blur, 0.0, 1.0) * float(textureQueryLevels(u_SceneColor) - 1) * 0.6;
    return textureLod(u_SceneColor, uv, lod).rgb;
}
float SGSceneColorOn() { return float(u_HasSceneColor); }
#endif
// @GRAPH_CODE
#ifdef MDB_TERRAIN_GRAPH
// A graph layer at one point (st = metres / its tiling, so UV repeats with the layer): colour, tangent normal XY
// (the terrain's UV axes), roughness, height (Alpha when connected: MDB_TG<n>_HEIGHT, else the colour's brightness)
TerrainTap TerrainGraphFrom(SGOut g, bool height) {
    TerrainTap t;
    t.color = vec4(max(g.BaseColor, vec3(0.0)), 1.0);
    t.surf = vec4(g.HasNormal ? g.Normal.xy : vec2(0.0), g.Roughness, height ? clamp(g.Alpha, 0.0, 1.0) : dot(t.color.rgb, vec3(0.2126, 0.7152, 0.0722)));
    return t;
}
TerrainTap TerrainGraphTap(int layer, vec2 st) {
    SGIn i;
    i.UV = st;
    i.WorldPos = v_WorldPos;
    i.WorldNormal = normalize(v_Normal);
    i.ViewDir = normalize(u_ViewPos - v_WorldPos);
    i.Time = u_SceneWindTime;
    i.ScreenUV = v_CurClip.xy / v_CurClip.w * 0.5 + 0.5;
#ifdef MDB_TG0
#ifdef MDB_TG0_HEIGHT
    if (layer == 0) return TerrainGraphFrom(TerrainGraph0(i), true);
#else
    if (layer == 0) return TerrainGraphFrom(TerrainGraph0(i), false);
#endif
#endif
#ifdef MDB_TG1
#ifdef MDB_TG1_HEIGHT
    if (layer == 1) return TerrainGraphFrom(TerrainGraph1(i), true);
#else
    if (layer == 1) return TerrainGraphFrom(TerrainGraph1(i), false);
#endif
#endif
#ifdef MDB_TG2
#ifdef MDB_TG2_HEIGHT
    if (layer == 2) return TerrainGraphFrom(TerrainGraph2(i), true);
#else
    if (layer == 2) return TerrainGraphFrom(TerrainGraph2(i), false);
#endif
#endif
#ifdef MDB_TG3
#ifdef MDB_TG3_HEIGHT
    if (layer == 3) return TerrainGraphFrom(TerrainGraph3(i), true);
#else
    if (layer == 3) return TerrainGraphFrom(TerrainGraph3(i), false);
#endif
#endif
    return TerrainTap(vec4(1.0), vec4(0.0, 0.0, 1.0, 0.5));
}
#endif

// Grass shading the ground (FoliageRenderer::BindGroundShade, storage buffer binding 10): per grass field, a map over
// its area of how much grass covers each spot (0..1, built from the clumps where they grow) and the height of the
// ground there. Surfaces facing up at that height get less sun and sky light under it: the shade the blades would
// cast, without rays (grass is left out of contact shadows: thin blades made them flicker). Fades with the grass's
// own draw distance. Grass blades themselves don't use it (u_NoGroundShade).
struct GrassShadeField {
    mat4 InvWorld;      // world -> the field's space
    vec4 Area;          // size X, size Z (metres), cells X, cells Z
    vec4 Params;        // strength, fade start, fade end (metres from the camera), height band (metres)
    vec4 Range;         // lowest and highest ground height in the field's space, cell data offset, 0
};
#if defined(MDB_WEB) && (defined(MDB_WEB_PROBES) || defined(MDB_WEB_LIGHTMAPS))
// (the probe and lightmap variants on the web: no texture left for the grass shade)
uint ShadeFieldCount() { return 0u; }
GrassShadeField ShadeField(uint i) { GrassShadeField f; f.InvWorld = mat4(1.0); f.Area = vec4(1.0); f.Params = vec4(0.0); f.Range = vec4(0.0); return f; }
uint ShadeCellWord(uint i) { return 0u; }
#elif defined(MDB_WEB)
#include "web_storage.glsl"
uniform highp usampler2D u_SB10;          // the same layout as below: header texel, 8 fields of 7 texels, cells from word 228
uint ShadeFieldCount() { return SB_Texel(u_SB10, 0).x; }
GrassShadeField ShadeField(uint i) {
    int t = 1 + int(i) * 7;
    GrassShadeField f;
    f.InvWorld = SB_Mat4(u_SB10, t);
    f.Area = SB_Vec4(u_SB10, t + 4);
    f.Params = SB_Vec4(u_SB10, t + 5);
    f.Range = SB_Vec4(u_SB10, t + 6);
    return f;
}
uint ShadeCellWord(uint i) { return SB_Word(u_SB10, 228 + int(i)); }
#else
layout(std430, binding = 10) readonly buffer GrassShadeData {
    uvec4 g_ShadeHeader;                 // x: fields
    GrassShadeField g_ShadeFields[8];
    uint g_ShadeCells[];                 // per cell: coverage (8 bits) | ground height (24 bits, over Range.xy)
};
uint ShadeFieldCount() { return g_ShadeHeader.x; }
GrassShadeField ShadeField(uint i) { return g_ShadeFields[i]; }
uint ShadeCellWord(uint i) { return g_ShadeCells[i]; }
#endif
uniform int u_NoGroundShade;             // 1 for the grass's own pass

float ShadeCell(GrassShadeField f, ivec2 c, float y) {
    c = clamp(c, ivec2(0), ivec2(f.Area.zw) - 1);
    uint v = ShadeCellWord(uint(f.Range.z) + uint(c.y) * uint(f.Area.z) + uint(c.x));
    float h = mix(f.Range.x, f.Range.y, float(v >> 8u) / 16777215.0);
    return float(v & 255u) / 255.0 * (1.0 - smoothstep(0.5 * f.Params.w, f.Params.w, abs(y - h)));
}

float GroundGrassShade(vec3 p, vec3 Ng) {
    if (u_NoGroundShade == 1 || Ng.y < 0.3) return 0.0;
    uint count = min(ShadeFieldCount(), 8u);
    if (count == 0u) return 0.0;
    float dist = length(u_ViewPos - p), shade = 0.0;
    for (uint i = 0u; i < count; i++) {
        GrassShadeField f = ShadeField(i);
        if (dist > f.Params.z) continue;
        vec3 lp = (f.InvWorld * vec4(p, 1.0)).xyz;
        vec2 uv = lp.xz / f.Area.xy + 0.5;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) continue;
        vec2 c = uv * f.Area.zw - 0.5;
        ivec2 c0 = ivec2(floor(c));
        vec2 t = c - vec2(c0);
        float s = mix(mix(ShadeCell(f, c0, lp.y), ShadeCell(f, c0 + ivec2(1, 0), lp.y), t.x),
                      mix(ShadeCell(f, c0 + ivec2(0, 1), lp.y), ShadeCell(f, c0 + ivec2(1, 1), lp.y), t.x), t.y);
        shade = max(shade, s * f.Params.x * (1.0 - smoothstep(f.Params.y, f.Params.z, dist)));
    }
    return clamp(shade, 0.0, 1.0) * smoothstep(0.3, 0.7, Ng.y);
}

// Shadowmask (baked with the lightmaps, Renderer/Lightmap): x = how much of the sun this texel sees, y..w = the lamps of
// channels 1..3. 1 where nothing was baked (not lightmapped, no mask)
vec4 LightmapMask() {
    vec4 m = vec4(1.0);
#ifdef MDB_LIGHTMAPS
    if (u_HasLightmaps == 1 && v_Lightmap.z > 0.5) {
        if (u_LightmapSunMask == 1) m.x = texture(u_Lightmaps, vec3(v_Lightmap.xy, v_Lightmap.z - 1.0)).a;
        if (u_LightmapMaskLayer > 0) m.yzw = texture(u_Lightmaps, vec3(v_Lightmap.xy, v_Lightmap.z - 1.0 + float(u_LightmapMaskLayer))).rgb;
    }
#endif
    return m;
}
// A lamp's shadow from the mask (channel = Extra.y / 2; no vec indexed by a variable: explicit selects)
float MaskedLampShadow(vec4 mask, float extraY) {
    float ch = floor(extraY * 0.5 + 0.01);
    float seen = ch < 0.5 ? 1.0 : ch < 1.5 ? mask.y : ch < 2.5 ? mask.z : mask.w;
    return 1.0 - seen;
}

void main() {
    EntityID = v_EntityID;
    Velocity = (v_CurClip.xy / v_CurClip.w - v_PrevClip.xy / v_PrevClip.w) * 0.5;   // NDC -> UV

    // Parallax occlusion: every map of the part is read where the view ray meets the height field
    vec2 uv = v_TexCoord;
#if defined(MDB_PARALLAX) && !defined(MDB_GRAPH)
    if (v_Parallax > 0.0 && u_UseNormalMap == 1 && u_ViewMode != 1) {
        vec3 Nf = normalize(gl_FrontFacing ? v_Normal : -v_Normal);
        uv = ParallaxUV(v_TexCoord, normalize(u_ViewPos - v_WorldPos), Nf, v_WorldPos, v_Parallax);
    }
#endif
    // Picker colors are sRGB, albedo textures are decoded to linear by the GPU
    vec4 base = (u_UseTexture == 1) ? texture(u_Texture, uv, u_MipBias) : vec4(1.0);
#ifdef MDB_GRAPH
    // A shader graph gives the surface (linear colour); the object's tint (v_Color: script colour, opacity) still applies
    SGIn gIn;
    gIn.UV = v_TexCoord;
    gIn.WorldPos = v_WorldPos;
    gIn.WorldNormal = normalize(gl_FrontFacing ? v_Normal : -v_Normal);
    gIn.ViewDir = normalize(u_ViewPos - v_WorldPos);
    gIn.Time = u_SceneWindTime;
    gIn.ScreenUV = v_CurClip.xy / v_CurClip.w * 0.5 + 0.5;
    SGOut g = GraphSurface(gIn);
    base = vec4(g.BaseColor, g.Alpha);
#endif
    vec3 albedo = pow(v_Color.rgb, vec3(2.2)) * base.rgb;
    float alpha = clamp(v_Color.a * base.a, 0.0, 1.0);
    if (u_AlphaMode == 1 && alpha < u_AlphaCutoff) discard;
    bool blend = u_AlphaMode == 2;
    if (!blend) alpha = 1.0;
    vec3 terrainFlat = vec3(1.0);
    float terrainRough = -1.0;
    vec3 terrainN = vec3(0.0, 0.0, 1.0);                     // tangent space (the terrain's UV axes)
    bool terrainNormals = u_Terrain == 1 && any(notEqual(u_TerrainMaps & 1, ivec4(0)));
    if (u_Terrain == 1) {
        TerrainSurface(v_TexCoord, albedo, terrainFlat, terrainRough, terrainN);
        albedo *= pow(v_Color.rgb, vec3(2.2));               // the instance tint: white, except Debug > LOD Levels
        terrainFlat *= v_Color.rgb;
    }

    // Editor view modes (SceneRenderer::ViewMode): 1 solid (colour only), 2 textured. A simple studio light
    // that follows the camera, no shadows or environment. 0 (rendered, the default) is the full shading below.
    if (u_ViewMode != 0) {
        vec3 c = pow(v_Color.rgb, vec3(2.2));
        if (u_ViewMode == 2) c *= base.rgb;
        if (u_Terrain == 1) c = u_ViewMode == 2 ? albedo : pow(terrainFlat, vec3(2.2));
        if (v_Unlit == 0) {
            vec3 N = normalize(v_Normal);
            if (terrainNormals && u_ViewMode == 2) N = PerturbNormal(N, v_WorldPos, v_TexCoord, terrainN);
            if (!gl_FrontFacing) N = -N;                         // grass is drawn without culling
            vec3 V = normalize(u_ViewPos - v_WorldPos);
            vec3 L = normalize(V + vec3(0.25, 0.9, 0.1));         // from above the camera
            float key = max(dot(N, L), 0.0);
            float sky = 0.5 + 0.5 * N.y;
            c *= 0.12 + 0.18 * sky + 0.5 * key;               // white peaks at 0.8, so shapes never clip
        }
        FragColor = vec4(c * alpha, alpha);
        return;
    }

    if (v_Unlit == 1) {
        FragColor = vec4(albedo * kUnlitGlow * alpha, alpha);
        return;
    }

    float metallic = v_Surface.x;
    float roughness = terrainRough >= 0.0 ? terrainRough : v_Surface.y;
    if (u_UseMetalRough == 1) {
        vec3 mr = texture(u_MetalRoughMap, uv, u_MipBias).rgb;   // glTF: G = roughness, B = metallic
        roughness *= mr.g;
        metallic  *= mr.b;
    }
#ifdef MDB_GRAPH
    metallic = g.Metallic;
    roughness = g.Roughness;
#endif
    metallic  = clamp(metallic, 0.0, 1.0);
    roughness = clamp(roughness, 0.04, 1.0);                 // 0 would make an infinitely sharp highlight

    vec3 Ng = normalize(v_Normal);                           // geometric normal, used for shadows
    if (u_DoubleSided == 1 && !gl_FrontFacing) Ng = -Ng;    // the back of a double-sided part faces the other way
    vec3 N = Ng;
    if (u_UseNormalMap == 1) {
        vec3 m = texture(u_NormalMap, uv, u_MipBias).xyz * 2.0 - 1.0;
        m.z = sqrt(max(1.0 - dot(m.xy, m.xy), 0.0));        // rebuilt from X and Y: BC5 normal maps keep only those
        m.xy *= v_Surface.w;                                 // the material's normal strength
        N = PerturbNormal(Ng, v_WorldPos, v_TexCoord, m);
    }
    if (terrainNormals) N = PerturbNormal(Ng, v_WorldPos, v_TexCoord, terrainN);
#ifdef MDB_GRAPH
    if (g.HasNormal) N = PerturbNormal(Ng, v_WorldPos, v_TexCoord, g.Normal);
    if (g.HasWorldNormal) N = normalize(g.WorldNormal);     // a world-space normal (Triplanar Normal Map): used as it is
#endif

    vec3 V = normalize(u_ViewPos - v_WorldPos);
    // 4% reflectance for non-metals, scaled by the specular factor (0 = no reflections or highlights at all:
    // dark bark, cloth; KHR_materials_specular / Mesh Renderer Specular). Metals keep their full reflection.
    float specular = clamp(v_Surface.z, 0.0, 1.0);
#ifdef MDB_GRAPH
    specular = clamp(g.Specular, 0.0, 1.0);
#endif
    vec3 F0 = mix(vec3(0.04 * specular), albedo, metallic);
    vec3 F90 = vec3(mix(specular, 1.0, metallic));
    // See-through: the diffuse part is scaled by alpha (premultiplied), reflections stay, like glass
    vec3 diffuse = albedo * alpha;

    vec3 color = vec3(0.0);

    // Point lights (lights.glsl). The shadowed ones (shadow slots, cube layer = index) directly:
    uint lightsHere = 0u;
    // Contact shadows: at most 2 rays a pixel (the sun takes one when it has them; then the direct lights first), none
    // past 40 m (too small to see)
    int contactRays = (u_ContactLength > 0.0 && length(u_ViewPos - v_WorldPos) < 40.0) ? (u_SunContact == 1 && u_HasSun == 1 && u_SunShadow == 1 ? 1 : 2) : 0;
    vec4 lmMask = LightmapMask();
    for (int i = 0; i < u_PointCount; i++) {
#ifdef MDB_AREA_LIGHTS
        if (u_PointExtra[i].z > 0.5) continue;                 // an area light: shaded below (without the variant: as a point)
#endif
        vec3 Lv = u_PointPosRange[i].xyz - v_WorldPos;
        float dist = length(Lv);
        if (dist >= u_PointPosRange[i].w) continue;            // out of reach (or an unused slot: range 0)
        lightsHere++;
        vec3 L = Lv / max(dist, 1e-4);
        float att = PointFalloff(dist, u_PointPosRange[i].w) * SpotCone(L, u_PointSpot[i], u_PointColor[i].w);
        if (att <= 0.0) continue;
        float NdotLs = dot(Ng, L), shadow = 0.0;
        if (NdotLs > 0.0) {
            if (u_PointShadow[i].x >= 0) shadow = 1.0 - AtlasSpotLit(u_PointShadow[i].x, v_WorldPos, NdotLs, dist, 4, u_PointExtra[i].x);
            else if (u_PointShadow[i].y >= 0) shadow = 1.0 - AtlasCubeLit(u_PointShadow[i].y, u_PointPosRange[i].xyz, v_WorldPos, NdotLs, 4, u_PointExtra[i].x);
            else if (u_PointExtra[i].y > 1.5) shadow = MaskedLampShadow(lmMask, u_PointExtra[i].y);   // baked (no maps now)
        }
        vec3 radiance = u_PointColor[i].rgb * att;
        if (u_PointCookie[i].x >= 0.0 || u_PointCookie[i].z >= 0.0)
            radiance *= LightCookie(u_PointSpot[i], u_PointCookie[i].xyz, u_PointFrames[i].xyz, L, 0.0015 * length(u_ViewPos - v_WorldPos) / max(dist, 0.05));
        if (contactRays > 0 && mod(u_PointExtra[i].y, 2.0) > 0.5 && NdotLs > 0.0 && shadow < 1.0 && dot(radiance, vec3(0.333)) * NdotLs > 0.02 && contactRays-- > 0)
            shadow = max(shadow, 1.0 - ContactLit(v_WorldPos, Ng, L, dist));   // what the shadow maps miss
        color += Shade(N, V, L, diffuse, metallic, SizedRoughness(roughness, u_PointExtra[i].x, dist), F0, F90, radiance, shadow);
    }
    // ... the rest: only those whose reach covers this pixel's cluster
    uvec2 cell = uvec2(0u);
    if (u_ClusterLightCount > 0) {
        cell = LightCluster(v_CurClip.xy / v_CurClip.w * 0.5 + 0.5, v_WorldPos);
        lightsHere += cell.y;
        for (uint k = 0u; k < cell.y; k++) {
            PointLightGpu pl = ClusterLight(cell.x + k);
#ifdef MDB_AREA_LIGHTS
            if (pl.Extra.z > 0.5) continue;                    // an area light: shaded below
#endif
            vec3 Lv = pl.PosRange.xyz - v_WorldPos;
            float dist = length(Lv);
            if (dist >= pl.PosRange.w) continue;
            vec3 L = Lv / max(dist, 1e-4);
            float att = PointFalloff(dist, pl.PosRange.w) * SpotCone(L, pl.Spot, pl.Color.w);
            if (att <= 0.0) continue;
            float NdotL = dot(Ng, L);
            float shadow = 0.0;
            if (NdotL > 0.0) {
                if (pl.Shadow.x >= 0.0) shadow = 1.0 - AtlasSpotLit(int(pl.Shadow.x), v_WorldPos, NdotL, dist, 4, pl.Extra.x);
                else if (pl.Shadow.y >= 0.0) shadow = 1.0 - AtlasCubeLit(int(pl.Shadow.y), pl.PosRange.xyz, v_WorldPos, NdotL, 4, pl.Extra.x);
                else if (pl.Extra.y > 1.5) shadow = MaskedLampShadow(lmMask, pl.Extra.y);
            }
            vec3 radiance = pl.Color.rgb * att;
            if (pl.Shadow.z >= 0.0 || pl.Cookie.x >= 0.0) radiance *= LightCookie(pl, L, 0.0015 * length(u_ViewPos - v_WorldPos) / max(dist, 0.05));
            if (contactRays > 0 && mod(pl.Extra.y, 2.0) > 0.5 && NdotL > 0.0 && shadow < 1.0 && dot(radiance, vec3(0.333)) * NdotL > 0.02 && contactRays-- > 0)
                shadow = max(shadow, 1.0 - ContactLit(v_WorldPos, Ng, L, dist));
            color += Shade(N, V, L, diffuse, metallic, SizedRoughness(roughness, pl.Extra.x, dist), F0, F90, radiance, shadow);
        }
    }
    // Area lights (tubes, rects): only in the variant compiled with MDB_AREA_LIGHTS (SceneRenderer uses it for frames that
    // have one). In the plain shader their code cost about 0.3 ms on the village even when never run (a bigger shader)
#ifdef MDB_AREA_LIGHTS
    {
        vec3 Rv = reflect(-V, N);
        int count = u_PointCount + int(cell.y);
        for (int j = 0; j < count; j++) {
            vec3 c; vec4 spot, area, extra, col; int spotRec, cubeRec;
            if (j < u_PointCount) {
                extra = u_PointExtra[j];
                if (extra.z < 0.5) continue;
                c = u_PointPosRange[j].xyz; spot = u_PointSpot[j]; area = u_PointArea[j]; col = vec4(u_PointColor[j].rgb, u_PointPosRange[j].w);
                spotRec = u_PointShadow[j].x; cubeRec = u_PointShadow[j].y;
            } else {
                PointLightGpu pl = ClusterLight(cell.x + uint(j - u_PointCount));
                extra = pl.Extra;
                if (extra.z < 0.5) continue;
                c = pl.PosRange.xyz; spot = pl.Spot; area = pl.Area; col = vec4(pl.Color.rgb, pl.PosRange.w);
                spotRec = int(pl.Shadow.x); cubeRec = int(pl.Shadow.y);
            }
            vec3 Lv, Ls;
            LightVectors(c, spot, area, extra, v_WorldPos, Rv, Lv, Ls);
            float dist = length(Lv);
            if (dist >= col.w) continue;
            vec3 L = Lv / max(dist, 1e-4);
            float att = PointFalloff(dist, col.w) * AreaEmission(spot, extra, L);
            if (att <= 0.0) continue;
            float NdotL = dot(Ng, L), shadow = 0.0;
            if (NdotL > 0.0 && cubeRec >= 0) shadow = 1.0 - AtlasCubeLit(cubeRec, c, v_WorldPos, NdotL, 4, ShadowRadius(extra));
            else if (NdotL > 0.0 && extra.y > 1.5) shadow = MaskedLampShadow(lmMask, extra.y);
            vec3 radiance = col.rgb * att;
            if (contactRays > 0 && mod(extra.y, 2.0) > 0.5 && NdotL > 0.0 && shadow < 1.0 && dot(radiance, vec3(0.333)) * NdotL > 0.02 && contactRays-- > 0)
                shadow = max(shadow, 1.0 - ContactLit(v_WorldPos, Ng, L, dist));
            float rough = SizedRoughness(roughness, extra.x, dist);
            color += ShadeArea(N, V, L, Ls, diffuse, metallic, rough, F0, F90, radiance, shadow, AreaSpecScale(extra, area, rough, dist));
        }
    }
#endif

    float grassShade = blend ? 0.0 : GroundGrassShade(v_WorldPos, Ng);   // the ground under grass (stable, no rays)
    if (u_HasSun == 1) {
        vec3 L = normalize(-u_SunDir);
        float shadow = (u_SunShadow == 1 && dot(Ng, L) > 0.0) ? SunShadow(Ng, L) : 0.0;
        if (lmMask.x < 1.0)                     // baked: where the real-time shadow has faded (or is off)
            shadow = max(shadow, (1.0 - lmMask.x) * (u_SunShadow == 1 ? 1.0 - SunShadowReach() : 1.0));
        if (u_SunShadow == 1 && u_SunContact == 1 && u_ContactLength > 0.0 && shadow < 1.0 && dot(Ng, L) > 0.0 && length(u_ViewPos - v_WorldPos) < 40.0)
            shadow = max(shadow, 1.0 - ContactLit(v_WorldPos, Ng, L, 1e4));   // the small things the cascades miss
        shadow = 1.0 - (1.0 - shadow) * (1.0 - grassShade) * CloudShadow(v_WorldPos, L);   // and clouds overhead
        vec3 sunColor = u_SunColor;
#ifdef MDB_CAUSTICS
        if (!blend) sunColor *= WaterCaustics(v_WorldPos, L);                         // under water
#endif
        color += Shade(N, V, L, diffuse, metallic, roughness, F0, F90, sunColor, shadow);
    }

        // Ambient: diffuse from the irradiance map, reflections from the prefiltered map
    float NdotV = max(dot(N, V), 1e-4);
    vec3 specAmb = EnvBRDFApprox(F0, F90, roughness, NdotV);
    vec3 R = reflect(-V, N);

    vec3 diffuseLight, specularLight;
    if (u_UseIBL == 1) {
        diffuseLight  = texture(u_IrradianceMap, EnvDir(N)).rgb;
        specularLight = textureLod(u_PrefilterMap, EnvDir(R), roughness * u_PrefilterMaxLod).rgb;
    } else {
        diffuseLight  = Env(N);
        specularLight = Env(normalize(mix(R, N, roughness * roughness)));
    }
#if !defined(MDB_WEB) || defined(MDB_WEB_PROBES)
    ProbeLighting(v_WorldPos, N, R, roughness, u_Ambient, diffuseLight, specularLight);
#endif
#if !defined(MDB_WEB) && !defined(MDB_GRAPH)
    VolumeLighting(v_WorldPos, N, u_Ambient, diffuseLight);
#endif
#ifdef MDB_LIGHTMAPS
    // A lightmapped surface: the baked light replaces the sky's, the probes' and the volumes' diffuse light
    if (u_HasLightmaps == 1 && v_Lightmap.z > 0.5)
        diffuseLight = LightmapLight(N, Ng) / max(u_Ambient, 1e-3);
#endif
    vec3 ambientSpec = specularLight * u_Ambient;
#if defined(MDB_SSR) && !defined(MDB_WEB) && !defined(MDB_GRAPH)
    if (!blend) {                                            // what is on screen replaces the environment where it's found
        vec4 ssr = ScreenReflection(v_WorldPos, Ng, R, V, roughness);
        ambientSpec = mix(ambientSpec, ssr.rgb, ssr.a);
    }
#endif
    color += ((1.0 - metallic) * diffuse * (1.0 - specAmb) * diffuseLight * u_Ambient + specAmb * ambientSpec) * AmbientOcclusion() * (1.0 - 0.5 * grassShade);

    vec3 emissive = v_Emissive;
    if (u_UseEmissive == 1) emissive *= texture(u_EmissiveMap, uv, u_MipBias).rgb;
#ifdef MDB_GRAPH
    emissive = v_Emissive + g.Emission;                      // the object's own (flash, script override) plus the graph's
#endif
    color += emissive * alpha;
    // Fade the reflections out too near alpha 0, so a fully faded object disappears
    if (blend) color *= min(1.0, alpha * 8.0);

    // Debug view: tint each sun cascade (red, green, blue, yellow)
    if (u_CascadeDebug == 1 && u_SunShadow == 1) {
        const vec3 tints[4] = vec3[](vec3(1.0, 0.45, 0.45), vec3(0.45, 1.0, 0.45), vec3(0.45, 0.6, 1.0), vec3(1.0, 1.0, 0.4));
        int c = SunCascade(ViewDepth());
        if (c < u_CascadeCount) color *= tints[c];
    }
    // Debug view: how many point lights this pixel's cluster holds, over a dim copy of the picture
    if (u_ClusterDebug == 1) color = color * 0.15 + ClusterHeat(lightsHere) * 0.6;

#ifndef MDB_WEB
    // Weighted blended order-independent transparency (McGuire & Bavoil 2013): target 0 sums the premultiplied colour and
    // the coverage, both x a weight that favours what is near (eq. 7, view distance in metres); target 2 (the velocity
    // slot, R16F there) multiplies 1 - coverage. oit_composite.frag divides and lays the result over the scene.
    if (u_OIT == 1) {
        float a = clamp(alpha, 0.0, 1.0);
        float z = length(u_ViewPos - v_WorldPos);
        float w = max(a, 1e-3) * clamp(10.0 / (1e-5 + pow(z / 5.0, 2.0) + pow(z / 200.0, 6.0)), 1e-2, 3e3);
        FragColor = vec4(color * w, a * w);
        Velocity = vec2(a, 0.0);
        return;
    }
#endif
    FragColor = vec4(color, alpha);
}
