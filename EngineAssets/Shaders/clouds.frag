#version 450 core
// Volumetric clouds, marched at half resolution (VolumetricClouds): each texel's view ray through the cloud layer,
// jittered per pixel and frame (clouds_resolve.frag averages it over frames). Lit by the sun through the cloud above
// each sample (a short march towards it, with a cheap multiple-scattering term), and by the sky (the baked cube's
// top and a dim ground). Far clouds fade into the atmosphere. Out: rgb = light, a = transmittance; the distance to the
// cloud (weighted by what is seen) for the composite's depth test and the reprojection.
in vec2 v_UV;
layout(location = 0) out vec4 FragColor;
layout(location = 1) out vec4 Dist;

uniform mat4 u_InvViewProj;     // unjittered
uniform vec3 u_CamPos;
uniform int  u_Frame;
uniform int  u_Steps;
uniform samplerCube u_Env;

#include "atmosphere.glsl"
#include "clouds.glsl"

float HG(float mu, float g) { float g2 = g * g; return (1.0 - g2) / (4.0 * kAtmoPi * pow(1.0 + g2 - 2.0 * g * mu, 1.5)); }

void main() {
    vec4 w = u_InvViewProj * vec4(v_UV * 2.0 - 1.0, 1.0, 1.0);
    vec3 dir = normalize(w.xyz / w.w - u_CamPos);
    float bottom = u_CloudLayer.x, top = u_CloudLayer.x + u_CloudLayer.y, y = u_CamPos.y;
    float t0, t1;
    if (y < bottom) {
        if (dir.y <= 0.002) { FragColor = vec4(0.0, 0.0, 0.0, 1.0); Dist = vec4(1e6); return; }
        t0 = (bottom - y) / dir.y; t1 = (top - y) / dir.y;
    } else if (y > top) {
        if (dir.y >= -0.002) { FragColor = vec4(0.0, 0.0, 0.0, 1.0); Dist = vec4(1e6); return; }
        t0 = (top - y) / dir.y; t1 = (bottom - y) / dir.y;
    } else {
        t0 = 0.0;
        t1 = dir.y > 0.002 ? (top - y) / dir.y : dir.y < -0.002 ? (bottom - y) / dir.y : 30000.0;
    }
    const float kFar = 60000.0;
    if (t0 > kFar) { FragColor = vec4(0.0, 0.0, 0.0, 1.0); Dist = vec4(1e6); return; }
    t1 = min(t1, t0 + 20000.0);

    // More steps towards the horizon (long, thin paths), jittered per pixel and frame
    int n = int(float(u_Steps) * mix(1.0, 1.6, 1.0 - abs(dir.y)));
    float ds = (t1 - t0) / float(n);
    float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy + float(u_Frame % 64) * 5.588238, vec2(0.06711056, 0.00583715))));

    vec3 sun = normalize(u_SunDir);
    float mu = dot(dir, sun);
    vec3 sunLight = kSunE * AtmoTransmittance(vec3(0.0, kEarthR + bottom + u_CloudLayer.y * 0.5, 0.0), sun) * kSkyScale * u_SkyExposure;
    vec3 skyTop = textureLod(u_Env, vec3(0.0, 1.0, 0.0), 5.0).rgb;
    vec3 skyLow = textureLod(u_Env, vec3(0.0, -1.0, 0.0), 5.0).rgb * 0.5 + skyTop * 0.15;
    float lightStep = u_CloudLayer.y / max(sun.y, 0.25) / 12.0;

    vec3 L = vec3(0.0);
    float T = 1.0, wsum = 0.0, tsum = 0.0;
    for (int i = 0; i < n; i++) {
        float t = t0 + (float(i) + jitter) * ds;
        vec3 p = u_CamPos + dir * t;
        float dens = CloudDensity(p, true);
        if (dens <= 0.002) continue;
        float sigma = dens * kCloudSigma;
        // The cloud between this sample and the sun (steps growing outwards; the far ones without detail)
        float od = 0.0;
        vec3 lp = p;
        float ls = lightStep;
        for (int j = 0; j < 6; j++) {
            lp += sun * ls;
            od += CloudDensity(lp, j < 2) * kCloudSigma * ls;
            ls *= 1.5;
        }
        // Light reaching the sample: three octaves of scattering, each softer and wider (Wrenninge 2013)
        vec3 sunS = vec3(0.0);
        float a = 1.0, b = 1.0, c = 1.0;
        for (int k = 0; k < 3; k++) {
            float phase = mix(HG(mu, 0.75 * c), HG(mu, -0.25 * c), 0.3);
            sunS += a * exp(-od * b) * phase;
            a *= 0.5; b *= 0.4; c *= 0.5;
        }
        float h = clamp(CloudHeight(p), 0.0, 1.0);
        vec3 amb = mix(skyLow, skyTop, h * h) * 0.6;
        vec3 S = (sunLight * sunS * 12.0 + amb) * sigma;     // in-scattering a metre (sunlight: the phase is per steradian)
        float Ts = exp(-sigma * ds);
        L += T * (S - S * Ts) / sigma;                        // the step's light, integrated (Hillaire 2015)
        float wgt = T * (1.0 - Ts);
        wsum += wgt; tsum += wgt * t;
        T *= Ts;
        if (T < 0.01) break;
    }
    float d = wsum > 0.0 ? tsum / wsum : t0;
    // Far clouds sink into the air in front of them
    float air = exp(-d * 2.5e-5 * max(u_Haze, 0.2));
    vec3 sky = AtmosphereRay(dir, sun);
    L = L * air + sky * (1.0 - T) * (1.0 - air);
    // and thin out towards the end of the march's reach
    float reach = smoothstep(kFar, kFar * 0.5, d);
    T = mix(1.0, T, reach);
    L *= reach;
    FragColor = vec4(L, T);
    Dist = vec4(d);
}
