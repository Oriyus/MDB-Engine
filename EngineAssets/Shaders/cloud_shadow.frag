#version 450 core
// The cloud shadow map (VolumetricClouds): a top-down square around the camera, each texel = the sunlight left after
// the cloud layer along the sun from that point of the layer's bottom. lit.frag (and the fog) find a point's texel
// by following the sun up to the bottom of the layer (cloud_shadow.glsl).
in vec2 v_UV;
layout(location = 0) out vec4 FragColor;

uniform vec4 u_ShadowArea;      // origin x, z (m), size (m), unused
uniform vec3 u_SunDir;          // towards the sun

#include "clouds.glsl"

void main() {
    vec3 sun = normalize(u_SunDir);
    if (sun.y < 0.02) { FragColor = vec4(1.0); return; }
    vec2 xz = u_ShadowArea.xy + v_UV * u_ShadowArea.z;
    vec3 p = vec3(xz.x, u_CloudLayer.x, xz.y);
    const int N = 10;
    float ds = u_CloudLayer.y / sun.y / float(N);
    float od = 0.0;
    for (int i = 0; i < N; i++)
        od += CloudDensity(p + sun * (ds * (float(i) + 0.5)), false) * kCloudSigma * ds;
    FragColor = vec4(exp(-od * 0.6));   // a little light gets through even thick cloud (scattered forward)
}
