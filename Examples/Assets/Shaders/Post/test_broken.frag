#version 450 core
// post_shaders_test: does not compile (left out, its error logged once)
out vec4 FragColor;
void main() { FragColor = vec4(this_is_not_defined, 1.0); }
