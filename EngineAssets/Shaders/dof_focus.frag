#version 450 core
// Auto focus (CameraEffects): a 1 x 1 target eased towards the distance of what is in the middle of the view.
// Nine taps round the centre, joined as a harmonic mean (what is near counts most: a figure in front of a far wall).
out vec4 FragColor;

uniform sampler2D u_Depth;
uniform sampler2D u_Prev;          // last frame's focus (metres)
uniform float u_Ease;              // 1 = jump to the new distance
#include "dof_common.glsl"

void main() {
    float inv = 0.0;
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++)
            inv += 1.0 / max(LinearDepth(texture(u_Depth, vec2(0.5) + vec2(x, y) * vec2(0.02, 0.03)).r), 0.01);
    float target = 9.0 / inv;
    float prev = texelFetch(u_Prev, ivec2(0), 0).r;
    if (!(prev > 0.0) || isinf(prev)) prev = target;
    FragColor = vec4(mix(prev, target, clamp(u_Ease, 0.0, 1.0)));
}
