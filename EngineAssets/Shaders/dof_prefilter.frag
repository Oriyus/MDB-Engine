#version 450 core
// Depth of field, pass 2: half resolution. Colour = the four pixels weighted against very bright ones (no single hot
// pixel turns into a big disc), alpha = the strongest of their circles of confusion, in half-resolution pixels.
out vec4 FragColor;

uniform sampler2D u_Color;
uniform sampler2D u_Coc;

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy) * 2;
    ivec2 last = textureSize(u_Color, 0) - 1;
    vec3 sum = vec3(0.0);
    float wsum = 0.0, cmin = 1e9, cmax = -1e9;
    for (int i = 0; i < 4; i++) {
        ivec2 q = min(p + ivec2(i & 1, i >> 1), last);
        vec3 c = max(texelFetch(u_Color, q, 0).rgb, vec3(0.0));
        float w = 1.0 / (1.0 + max(c.r, max(c.g, c.b)));
        sum += c * w;
        wsum += w;
        float k = texelFetch(u_Coc, q, 0).r;
        cmin = min(cmin, k);
        cmax = max(cmax, k);
    }
    float coc = (cmax >= -cmin ? cmax : cmin) * 0.5;
    FragColor = vec4(sum / wsum, coc);
}
