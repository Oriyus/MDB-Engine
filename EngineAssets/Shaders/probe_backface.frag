#version 450 core
// Light probe volumes' leak test (LightProbeVolumes::BakePoint, drawn with lit.vert and culling off): 1 where the
// capture sees the back of a single-sided surface, 0 for front faces, double-sided parts and the empty sky (the clear).
// A point that sees many back faces is inside geometry.

layout(location = 0) out vec4 o_Color;
uniform int u_DoubleSided;

void main() {
    o_Color = vec4((gl_FrontFacing || u_DoubleSided == 1) ? 0.0 : 1.0, 0.0, 0.0, 1.0);
}
