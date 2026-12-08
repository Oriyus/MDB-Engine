#version 450 core
// Depth of field, pass 1 (CameraEffects): the circle of confusion of every pixel, in pixels, signed (negative = in
// front of the focus). Thin-lens shaped: none within FocusDistance +- FocusRange; behind it 1 - (F + R) / d of
// BlurSize (approaching it far away); in front (F - R) / d - 1, reaching BlurSize x NearBlur at half that distance.
out vec4 FragColor;

uniform sampler2D u_Depth;
uniform vec2  u_DepthScale;     // the scene buffers' size / this pass's (render scale; 1 = the same)
uniform sampler2D u_Focus;         // auto focus: 1 x 1, metres
uniform int   u_AutoFocus;
uniform float u_FocusDistance, u_FocusRange, u_BlurSize, u_NearBlur;
#include "dof_common.glsl"

void main() {
    float d = LinearDepth(texelFetch(u_Depth, ivec2(gl_FragCoord.xy * u_DepthScale), 0).r);
    float F = max(u_AutoFocus == 1 ? texelFetch(u_Focus, ivec2(0), 0).r : u_FocusDistance, 0.05);
    float R = min(u_FocusRange, F * 0.95);
    float coc = 0.0;
    if (d > F + R) coc = (1.0 - (F + R) / d) * u_BlurSize;
    else if (d < F - R) coc = -min((F - R) / max(d, 1e-3) - 1.0, 1.0) * u_BlurSize * u_NearBlur;
    FragColor = vec4(coc);
}
