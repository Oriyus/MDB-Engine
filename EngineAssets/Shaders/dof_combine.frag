#version 450 core
// Depth of field, pass 5: the sharp picture mixed with the blurred one by this pixel's circle of confusion, and the
// foreground's blur laid over it where it spreads
out vec4 FragColor;

uniform sampler2D u_Color;
uniform sampler2D u_Coc;           // full resolution, pixels
uniform sampler2D u_Dof;           // half resolution: rgb, a = foreground cover

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec3 src = texelFetch(u_Color, p, 0).rgb;
    float coc = texelFetch(u_Coc, p, 0).r;
    vec4 d = texture(u_Dof, gl_FragCoord.xy / vec2(textureSize(u_Color, 0)));
    float strength = smoothstep(0.5, 2.0, abs(coc));
    float k = strength + d.a - strength * d.a;
    FragColor = vec4(mix(src, d.rgb, k), 1.0);
}
