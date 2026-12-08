#version 450 core
// Motion blur (CameraEffects): each pixel gathers along its own motion over the time the shutter is open. Motion =
// the motion vectors where something wrote one, else the camera's, worked out from the depth (as taa.frag does).
// Weights after McGuire et al. 2012: a tap in front of this pixel counts when its own blur reaches here, one behind
// when this pixel's blur covers it, so a still object in front of a moving background keeps its edge.
out vec4 FragColor;

uniform sampler2D u_Color;
uniform sampler2D u_Depth;
uniform sampler2D u_Velocity;      // UV (current - previous); kNoVelocity = none written
uniform vec2  u_DepthScale;     // the scene buffers' size / this pass's (render scale; 1 = the same)
uniform int   u_HasVelocity;
uniform mat4  u_InvViewProj, u_CurViewProj, u_PrevViewProj;
uniform float u_Shutter;           // share of the frame the shutter is open
uniform float u_MaxBlur;           // the longest streak, pixels
uniform float u_Frame;             // moves the tap jitter each frame (TAA-free noise is fine: it's within the streak)
#include "dof_common.glsl"

const float kNoVelocity = 5000.0;
const int N = 12;

// Pixels moved over the shutter time, clamped to the longest streak
vec2 MotionAt(ivec2 p, float d, vec2 size) {
    vec2 v = vec2(kNoVelocity * 2.0);
    if (u_HasVelocity == 1) v = texelFetch(u_Velocity, ivec2(vec2(p) * u_DepthScale), 0).rg;
    if (v.x > kNoVelocity) {
        vec2 uv = (vec2(p) + 0.5) / size;
        vec4 w = u_InvViewProj * vec4(uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
        w /= w.w;
        vec4 c = u_CurViewProj * w, pr = u_PrevViewProj * w;
        v = (c.xy / c.w - pr.xy / pr.w) * 0.5;
    }
    if (any(isnan(v)) || any(isinf(v))) v = vec2(0.0);
    v *= size * u_Shutter;
    float len = length(v);
    return len > u_MaxBlur ? v * (u_MaxBlur / len) : v;
}

float Cone(float dist, float v) { return clamp(1.0 - dist / max(v, 1e-3), 0.0, 1.0); }
float Cylinder(float dist, float v) { return 1.0 - smoothstep(0.95 * v, 1.05 * v, dist); }

void main() {
    ivec2 size = textureSize(u_Color, 0);
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec3 cX = texelFetch(u_Color, p, 0).rgb;
    float dX = texelFetch(u_Depth, ivec2(vec2(p) * u_DepthScale), 0).r;
    vec2 halfV = MotionAt(p, dX, vec2(size)) * 0.5;
    float vX = length(halfV);
    if (vX < 0.5) { FragColor = vec4(cX, 1.0); return; }

    float zX = LinearDepth(dX);
    float soft = max(0.05, zX * 0.02);
    float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy + u_Frame * 5.588238, vec2(0.06711056, 0.00583715)))) - 0.5;
    float weight = 1.0 / vX;
    vec3 sum = cX * weight;
    for (int i = 0; i < N; i++) {
        if (i == N / 2) continue;          // that would be (nearly) this pixel again
        float t = mix(-1.0, 1.0, (float(i) + 0.5 + jitter) / float(N));
        vec2 off = halfV * t;
        ivec2 q = clamp(ivec2(floor(gl_FragCoord.xy + off)), ivec2(0), size - 1);
        float dY = texelFetch(u_Depth, ivec2(vec2(q) * u_DepthScale), 0).r;
        float zY = LinearDepth(dY);
        float vY = length(MotionAt(q, dY, vec2(size))) * 0.5;
        float dist = length(off);
        float front = clamp(1.0 - (zY - zX) / soft, 0.0, 1.0);    // the tap is not behind this pixel
        float back = clamp(1.0 - (zX - zY) / soft, 0.0, 1.0);     // ... not in front of it
        float a = front * Cone(dist, vY) + back * Cone(dist, vX) + Cylinder(dist, vY) * Cylinder(dist, vX) * 2.0;
        weight += a;
        sum += texelFetch(u_Color, q, 0).rgb * a;
    }
    FragColor = vec4(sum / weight, 1.0);
}
