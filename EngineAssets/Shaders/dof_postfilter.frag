#version 450 core
// Depth of field, pass 4: a small tent filter over the gathered half-resolution picture (hides the tap pattern)
out vec4 FragColor;

uniform sampler2D u_Src;

void main() {
    vec2 texel = 1.0 / vec2(textureSize(u_Src, 0));
    vec2 uv = gl_FragCoord.xy * texel;
    vec4 o = texel.xyxy * vec4(-0.5, -0.5, 0.5, 0.5);
    FragColor = 0.25 * (texture(u_Src, uv + o.xy) + texture(u_Src, uv + o.zy) + texture(u_Src, uv + o.xw) + texture(u_Src, uv + o.zw));
}
