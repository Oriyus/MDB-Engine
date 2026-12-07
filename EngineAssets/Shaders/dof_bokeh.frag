#version 450 core
// Depth of field, pass 3: a disc of 48 taps (a Vogel spiral) out to the largest blur, at half resolution.
// A tap counts for the background when its blur (no more than this pixel's) reaches here, so sharp parts don't spread
// over a blurred background; it counts for the foreground when its near blur reaches here, so out-of-focus things in
// front spread over sharp ones. Alpha = how much of the pixel the foreground covers.
out vec4 FragColor;

uniform sampler2D u_Src;           // rgb + CoC (half-resolution pixels)
uniform float u_Radius;            // the largest blur, half-resolution pixels

const int N = 48;
const float kGolden = 2.39996323;

float Weigh(float coc, float r) { return clamp((coc - r + 2.0) * 0.5, 0.0, 1.0); }

void main() {
    vec2 texel = 1.0 / vec2(textureSize(u_Src, 0));
    vec2 uv = gl_FragCoord.xy * texel;
    vec4 c0 = texture(u_Src, uv);
    float centre = c0.a;
    vec3 bg = vec3(0.0), fg = vec3(0.0);
    float bgW = 0.0, fgW = 0.0;
    for (int i = 0; i < N; i++) {
        float r = sqrt((float(i) + 0.5) / float(N)) * u_Radius;
        float a = float(i) * kGolden;
        vec4 s = texture(u_Src, uv + vec2(cos(a), sin(a)) * r * texel);
        float bw = Weigh(max(0.0, min(s.a, centre)), r);
        float fw = Weigh(-s.a, r) * smoothstep(0.25, 1.0, -s.a);   // only taps really in front (a sharp tap is no foreground)
        bg += s.rgb * bw; bgW += bw;
        fg += s.rgb * fw; fgW += fw;
    }
    bg = bgW > 0.0 ? bg / bgW : c0.rgb;
    fg = fgW > 0.0 ? fg / fgW : c0.rgb;
    float cover = min(1.0, fgW * 3.14159265 / float(N));
    FragColor = vec4(mix(bg, fg, cover), cover);
}
