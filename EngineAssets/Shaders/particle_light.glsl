// Lighting for particles (ParticleEmitterComponent::Lit): the light arriving at a point, as a soft blob with no
// normal sees it. GPU emitters light each particle once a frame in particle_sim.comp; CPU emitters at each quad's
// middle in particle.vert. The same lights as volfog.frag: the sky (the irradiance map's average), the sun through one
// tap of its shadow cascade and the cloud shadow, the 4 direct lamps and the clustered ones (one shadow-atlas tap;
// cookies). The uniforms come from Scene::SetLightingUniforms. Include after lights.glsl and cloud_shadow.glsl.
#ifndef MAX_CASCADES
const int MAX_CASCADES = 4;
#endif

uniform int   u_HasSun;
uniform vec3  u_SunDir;                    // the way the sunlight travels
uniform vec3  u_SunColor;
uniform int   u_SunShadow;
uniform int   u_CascadeCount;
uniform float u_CascadeSplits[MAX_CASCADES];
uniform vec4  u_ViewRow;
uniform mat4  u_SunVP[MAX_CASCADES];
uniform float u_SunBias[MAX_CASCADES];
uniform sampler2DArray u_SunShadowMap;     // unit 2
uniform samplerCube u_IrradianceMap;       // unit 6
uniform int   u_UseIBL;
uniform float u_Ambient;

// A lit surface takes albedo / pi of the light falling on it times the cosine; a blob facing every way at once
// takes about half of that on average (the share of its surface the light reaches, weighted by the cosine)
const float kParticleDirect = 0.5 / 3.14159265;

// Per-pixel lighting (particle.frag's MDB_PARTICLE_PIXEL variant) sets a normal: each light then takes n.L + 1 (a
// wrapped ball, 1 on average, as the blob) and the sky comes from that way. Zero = a blob facing every way.
vec3 g_ParticleNormal = vec3(0.0);
float ParticleFacing(vec3 L) {
    return dot(g_ParticleNormal, g_ParticleNormal) > 0.0 ? max(dot(g_ParticleNormal, L) + 1.0, 0.0) : 1.0;
}

float ParticleSun(vec3 p) {
    float cloud = CloudShadow(p, normalize(-u_SunDir));
    if (u_SunShadow != 1) return cloud;
    float depth = -dot(u_ViewRow, vec4(p, 1.0));
    int c = 0;
    while (c < u_CascadeCount && depth > u_CascadeSplits[c]) c++;
    if (c >= u_CascadeCount) return cloud;
    vec4 lp = u_SunVP[c] * vec4(p, 1.0);
    vec3 q = lp.xyz / lp.w * 0.5 + 0.5;
    if (q.z > 1.0 || q.x < 0.0 || q.x > 1.0 || q.y < 0.0 || q.y > 1.0) return cloud;
    float closest = textureLod(u_SunShadowMap, vec3(q.xy, float(c)), 0.0).r;
    return q.z - u_SunBias[c] * 2.0 > closest ? 0.0 : cloud;
}

vec3 ParticleSky() {
    if (u_UseIBL == 1 && dot(g_ParticleNormal, g_ParticleNormal) > 0.0)
        return textureLod(u_IrradianceMap, g_ParticleNormal, 0.0).rgb * u_Ambient;
    if (u_UseIBL == 1)
        return (textureLod(u_IrradianceMap, vec3(0, 1, 0), 0.0).rgb * 0.4 + textureLod(u_IrradianceMap, vec3(1, 0, 0), 0.0).rgb * 0.15
              + textureLod(u_IrradianceMap, vec3(-1, 0, 0), 0.0).rgb * 0.15 + textureLod(u_IrradianceMap, vec3(0, 0, 1), 0.0).rgb * 0.15
              + textureLod(u_IrradianceMap, vec3(0, 0, -1), 0.0).rgb * 0.15) * u_Ambient;
    return vec3(0.05, 0.075, 0.12) * u_Ambient;
}

// One lamp's light at p (0 past its range), with its cone, cookie and one tap of its atlas shadow
vec3 ParticleLamp(vec3 pos, float range, vec4 color, vec4 spot, vec4 extra, vec4 area, ivec2 shadow, vec3 cookieOf, vec3 frames, bool pgl, PointLightGpu pl, vec3 p) {
    vec3 toLight = pos - p;
    if (extra.z > 0.5) toLight = AreaClosest(pos, spot.xyz, area, extra.z, p) - p;
    float d2 = dot(toLight, toLight);
    if (d2 >= range * range) return vec3(0.0);
    float dl = sqrt(d2);
    vec3 L = toLight / max(dl, 1e-4);
    float w = PointFalloff(dl, range) * SpotCone(L, spot, color.w) * AreaEmission(spot, extra, L) * ParticleFacing(L);
    if (w <= 0.0) return vec3(0.0);
    vec3 lc = color.rgb * w;
    if (dot(lc, vec3(0.333)) < 1e-4) return vec3(0.0);
    if (pgl) { if (pl.Shadow.z >= 0.0 || pl.Cookie.x >= 0.0) lc *= LightCookie(pl, L, 0.05); }
    else if (cookieOf.x >= 0.0 || cookieOf.z >= 0.0) lc *= LightCookie(spot, cookieOf, frames, L, 0.05);
    if (shadow.x >= 0) lc *= AtlasSpotLit(shadow.x, p, 1.0, dl, 1, 0.0);
    else if (shadow.y >= 0) lc *= AtlasCubeLit(shadow.y, pos, p, 1.0, 1, 0.0);
    return lc;
}

// The light reaching p (linear, ambient intensity included); screenUV: where p is on the screen (its light tile)
vec3 ParticleLight(vec3 p, vec2 screenUV) {
    vec3 sky = ParticleSky();
    vec3 direct = vec3(0.0);
    if (u_HasSun == 1) direct += u_SunColor * ParticleSun(p) * ParticleFacing(-u_SunDir);
    PointLightGpu none = PointLightGpu(vec4(0.0), vec4(0.0), vec4(0.0), vec4(-1.0), vec4(-1.0), vec4(0.0), vec4(0.0));
    for (int k = 0; k < u_PointCount; k++)
        direct += ParticleLamp(u_PointPosRange[k].xyz, u_PointPosRange[k].w, u_PointColor[k], u_PointSpot[k], u_PointExtra[k],
                               u_PointArea[k], u_PointShadow[k].xy, u_PointCookie[k].xyz, u_PointFrames[k].xyz, false, none, p);
    if (u_ClusterLightCount > 0) {
        uvec2 cell = LightCluster(clamp(screenUV, vec2(0.0), vec2(0.9999)), p);
        for (uint k = 0u; k < cell.y; k++) {
            PointLightGpu pl = ClusterLight(cell.x + k);
            direct += ParticleLamp(pl.PosRange.xyz, pl.PosRange.w, pl.Color, pl.Spot, pl.Extra, pl.Area, ivec2(pl.Shadow.xy),
                                   vec3(-1.0), vec3(0.0), true, pl, p);
        }
    }
    return sky + direct * kParticleDirect;
}
