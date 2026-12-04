#version 450 core
// One direction of a light probe volume point (LightProbeVolumes::BakePoint): the cosine-weighted mean radiance of the
// point's cube capture round the axis u_Face (+X -X +Y -Y +Z -Z), the value lit.frag's VolumeLighting blends by the
// surface normal (an "ambient cube"). Reads mip 2 of the 32 px capture (8 x 8 a face), each texel weighted by its solid angle.
// Leak test: u_Back is the same view drawn with culling off, 1 where a back face was seen. A point that sees back faces
// in more than u_Validity of all directions (by solid angle) is inside geometry: its weight (alpha) is small and the
// colour is stored premultiplied by it, so trilinear filtering in lit.frag (rgb / a) leans on the valid points round it.
// u_Validity 0 = no test (weight 1).

in vec2 v_UV;
out vec4 o_Color;

uniform samplerCube u_Env;
uniform samplerCube u_Back;
uniform int u_Face;
uniform float u_Validity;

const vec3 kAxis[6] = vec3[](vec3(1, 0, 0), vec3(-1, 0, 0), vec3(0, 1, 0), vec3(0, -1, 0), vec3(0, 0, 1), vec3(0, 0, -1));
const float kInvalidWeight = 0.02;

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
    float wsum = 0.0, back = 0.0, all = 0.0;
    for (int f = 0; f < 6; f++) {
        for (int y = 0; y < N; y++)
            for (int x = 0; x < N; x++) {
                float s = (float(x) + 0.5) / float(N) * 2.0 - 1.0;
                float t = (float(y) + 0.5) / float(N) * 2.0 - 1.0;
                vec3 d = FaceDir(f, s, t);
                float r2 = dot(d, d);
                vec3 n = d * inversesqrt(r2);
                float solid = 1.0 / (r2 * sqrt(r2));
                if (u_Validity > 0.0) {
                    back += textureLod(u_Back, n, 2.0).r * solid;
                    all += solid;
                }
                float c = dot(n, axis);
                if (c <= 0.0) continue;
                float w = c * solid;                 // cosine x solid angle of the texel
                sum += textureLod(u_Env, n, 2.0).rgb * w;
                wsum += w;
            }
    }
    float weight = (u_Validity > 0.0 && back > u_Validity * all) ? kInvalidWeight : 1.0;
    o_Color = vec4(sum / max(wsum, 1e-6) * weight, weight);
}
