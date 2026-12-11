#version 450 core
// post_shaders_test: inverts the picture by u_Amount and multiplies it by u_Tint
in vec2 v_UV;
out vec4 FragColor;
uniform sampler2D u_Src;
uniform float u_Amount;
uniform vec3 u_Tint;
void main() {
    vec3 c = texture(u_Src, v_UV).rgb;
    FragColor = vec4(mix(c, 1.0 - c, u_Amount) * u_Tint, 1.0);
}
