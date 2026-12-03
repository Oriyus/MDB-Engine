#version 450 core
// One direction of a light probe volume point (LightProbeVolumes::BakePoint): the cosine-weighted mean radiance of the
// point's cube capture round the axis u_Face (+X -X +Y -Y +Z -Z), the value lit.frag's VolumeLighting blends by the
// surface normal (an "ambient cube"). Reads mip 2 of the 32 px capture (8 x 8 a face), each texel weighted by its solid angle.

in vec2 v_UV;
out vec4 o_Color;

uniform samplerCube u_Env;
uniform int u_Face;

const vec3 kAxis[6] = vec3[](vec3(1, 0, 0), vec3(-1, 0, 0), vec3(0, 1, 0), vec3(0, -1, 0), vec3(0, 0, 1), vec3(0, 0, -1));

vec3 FaceDir(int f, float s, float t) {
    if (f == 0) return vec3(1.0, -t, -s);
    if (f == 1) return vec3(-1.0, -t, s);
    if (f == 2) return vec3(s, 1.0, t);
    if (f == 3) return vec3(s, -1.0, -t);
    if (f == 4) return vec3(s, -t, 1.0);
    return vec3(-s, -t, -1.0);
}

void main() {
    const int N = 8;
    vec3 axis = kAxis[u_Face];
    vec3 sum = vec3(0.0);
    float wsum = 0.0;
    for (int f = 0; f < 6; f++) {
        if (f == (u_Face ^ 1)) continue;            // the opposite face is wholly behind
        for (int y = 0; y < N; y++)
            for (int x = 0; x < N; x++) {
                float s = (float(x) + 0.5) / float(N) * 2.0 - 1.0;
                float t = (float(y) + 0.5) / float(N) * 2.0 - 1.0;
                vec3 d = FaceDir(f, s, t);
                float r2 = dot(d, d);
                vec3 n = d * inversesqrt(r2);
                float c = dot(n, axis);
                if (c <= 0.0) continue;
                float w = c / (r2 * sqrt(r2));       // cosine x solid angle of the texel
                sum += textureLod(u_Env, n, 2.0).rgb * w;
                wsum += w;
            }
    }
    o_Color = vec4(sum / max(wsum, 1e-6), 1.0);
}
