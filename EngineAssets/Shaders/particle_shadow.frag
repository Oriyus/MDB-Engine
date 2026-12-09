#version 450 core
// Particles casting shadows (ParticleEmitterComponent::CastShadows), with particle.vert into the sun's shadow cascades:
// quads facing the sun, depth only, kept or dropped per pixel by chance in proportion to their opacity (a new pattern
// each frame, which shadow filtering and TAA smooth into a soft, partial shadow).
in vec2 v_UV;
in vec4 v_Color;
in vec4 v_CurClip;
in vec4 v_PrevClip;

uniform sampler2D u_Texture;    // unit 0
uniform int u_UseTexture;
uniform float u_Density;        // x the opacity (ParticleEmitterComponent::ShadowDensity)
uniform float u_ShadowFrame;    // 0..63: turns the pattern each frame

void main() {
    float a;
    if (u_UseTexture == 1) a = texture(u_Texture, v_UV).a;
    else {
        float d = length(v_UV * 2.0 - 1.0);
        a = 1.0 - smoothstep(0.0, 1.0, d);
        a *= a;
    }
    a = clamp(a * v_Color.a * u_Density, 0.0, 1.0);
    vec2 p = gl_FragCoord.xy + 5.588238 * u_ShadowFrame;
    float h = fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));   // interleaved gradient noise
    if (a <= h) discard;
}
