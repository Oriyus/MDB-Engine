#version 450 core
// Impostor bake (Renderer/Impostor.cpp): the model drawn from one direction of the atlas, orthographic
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
uniform mat4 u_ViewProjection;
out vec3 v_Normal;
out vec2 v_TexCoord;
void main() {
    v_Normal = a_Normal;
    v_TexCoord = a_TexCoord;
    gl_Position = u_ViewProjection * vec4(a_Position, 1.0);
}
