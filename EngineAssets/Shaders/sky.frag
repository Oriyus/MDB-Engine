#version 450 core

in vec3 v_Dir;
layout(location = 0) out vec4 FragColor;
layout(location = 1) out int  EntityID;

uniform samplerCube u_Env;
uniform float u_Lod;
uniform float u_Intensity;
uniform float u_EnvRot;
uniform int u_Physical;     // 1: the physical sky, drawn live (atmosphere.glsl), not the baked cube

#define ATMO_SKY_FROM_ENV 1
#include "atmosphere.glsl"

vec3 EnvDir(vec3 d) {
    float c = cos(u_EnvRot), s = sin(u_EnvRot);
    return vec3(c * d.x + s * d.z, d.y, -s * d.x + c * d.z);
}

void main() {
    EntityID = -1;    // the picking buffer has a second output, so write "no entity" for the sky
    vec3 d = normalize(v_Dir);
    vec3 c = u_Physical == 1 ? PhysicalSky(d, 30000.0) : textureLod(u_Env, EnvDir(d), u_Lod).rgb;
    FragColor = vec4(c * u_Intensity, 1.0);
}
