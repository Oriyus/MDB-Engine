#version 450 core
// post_shaders_test: shows the kept frame (scene.capture_frame), or pure red while there is none
in vec2 v_UV;
out vec4 FragColor;
uniform sampler2D u_Captured;
uniform float u_CaptureAge;
void main() {
    FragColor = u_CaptureAge < 0.0 ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(texture(u_Captured, v_UV).rgb, 1.0);
}
