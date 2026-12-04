// Cloud shadows (volumetric clouds' shadow map, VolumetricClouds / cloud_shadow.frag): the share of sunlight the clouds
// let through at a world point. Included by lit.frag and volfog.frag (desktop only: the web's 16 samplers are taken;
// not in shader graph programs, whose own textures leave no unit spare).
#if !defined(MDB_WEB) && !defined(MDB_GRAPH)
uniform sampler2D u_CloudShadowMap;   // unit 36
uniform vec4  u_CloudShadow;          // origin x, z (m), 1 / size (1 / m), strength (0 = off)
uniform float u_CloudShadowBase;      // the cloud layer's bottom (m)

float CloudShadow(vec3 p, vec3 toSun) {
    if (u_CloudShadow.w <= 0.0 || toSun.y < 0.02) return 1.0;
    vec3 q = p + toSun * max(u_CloudShadowBase - p.y, 0.0) / toSun.y;   // where the sun ray enters the layer
    vec2 uv = (q.xz - u_CloudShadow.xy) * u_CloudShadow.z;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return 1.0;
    float t = textureLod(u_CloudShadowMap, uv, 0.0).r;
    // towards the map's edge the shadow fades out instead of ending in a line
    vec2 e = min(uv, 1.0 - uv);
    float fade = smoothstep(0.0, 0.08, min(e.x, e.y));
    return mix(1.0, t, u_CloudShadow.w * fade * smoothstep(0.02, 0.12, toSun.y));
}
#else
float CloudShadow(vec3 p, vec3 toSun) { return 1.0; }
#endif
