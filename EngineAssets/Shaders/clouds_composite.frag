#version 450 core
// Volumetric clouds over the scene (VolumetricClouds): the half-resolution result, upsampled, blended with ONE /
// SRC_ALPHA (rgb = light, a = transmittance). Its depth is the cloud's (clamped inside the far plane), so with the
// depth test anything nearer than the cloud stays in front: mountains, and the whole level under a cloud layer.
in vec2 v_UV;
layout(location = 0) out vec4 FragColor;

uniform sampler2D u_Clouds;
uniform sampler2D u_CloudDist;
uniform mat4 u_InvViewProj;     // the jittered camera drawn this frame (the depth buffer's)
uniform mat4 u_ViewProj;
uniform vec3 u_CamPos;
uniform float u_Intensity;      // as the sky (the scene's ambient intensity)

void main() {
    vec4 c = texture(u_Clouds, v_UV);
    if (c.a > 0.998) discard;
    float d = texture(u_CloudDist, v_UV).r;
    vec4 w = u_InvViewProj * vec4(v_UV * 2.0 - 1.0, 1.0, 1.0);
    vec3 dir = normalize(w.xyz / w.w - u_CamPos);
    vec4 clip = u_ViewProj * vec4(u_CamPos + dir * min(d, 2e5), 1.0);
    float z = clip.w > 0.0 ? clip.z / clip.w * 0.5 + 0.5 : 1.0;
    gl_FragDepth = clamp(z, 0.0, 0.99999);
    FragColor = vec4(c.rgb * u_Intensity, c.a);
}
