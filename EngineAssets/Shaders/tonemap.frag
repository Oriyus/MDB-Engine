#version 450 core

in vec2 v_UV;
out vec4 FragColor;

uniform sampler2D u_Scene;
uniform sampler2D u_AO;
uniform sampler2D u_Bloom;
uniform float u_Exposure;
uniform int   u_ToneMap;     // 0 = clamp, 1 = Reinhard, 2 = ACES
uniform int   u_Gamma;

uniform int   u_UseAO;
uniform float u_AOStrength;
uniform int   u_AODebug;     // show the AO buffer on its own
uniform int   u_UseBloom;
uniform float u_BloomIntensity;

// Colour grading (PostSettings): neutral values leave the picture as it was
uniform vec3  u_WhiteBalance;
uniform float u_Contrast;
uniform float u_Saturation;
uniform vec3  u_ShadowTint, u_HighlightTint;
uniform float u_Vignette;
uniform float u_Grain, u_GrainSeed;
uniform float u_Chromatic;   // 0..1 (camera effects)
uniform int   u_ColorVision;          // accessibility: 0 off, 1 protanopia, 2 deuteranopia, 3 tritanopia
uniform float u_ColorVisionStrength;  // 0..1
uniform int   u_ColorVisionSimulate;  // 1 = show what that eye sees (a preview), 0 = correct for it (daltonize)

// Colour vision deficiency as seen, on linear RGB (Machado, Oliveira and Fernandes 2009, severity 1). GLSL matrices
// are built column by column, so the rows of the paper's matrices are transposed here.
vec3 SimulateCVD(int kind, vec3 c) {
    mat3 m;
    if (kind == 1)      m = transpose(mat3( 0.152286, 1.052583, -0.204868,   0.114503, 0.786281, 0.099216,  -0.003882, -0.048116, 1.051998));
    else if (kind == 2) m = transpose(mat3( 0.367322, 0.860646, -0.227968,   0.280085, 0.672501, 0.047413,  -0.011820,  0.042940, 0.968881));
    else                m = transpose(mat3( 1.255528,-0.076749, -0.178779,  -0.078411, 0.930809, 0.147602,   0.004733,  0.691367, 0.303900));
    return m * c;
}

const vec3 kLuma = vec3(0.2126, 0.7152, 0.0722);

vec3 ACES(vec3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

void main() {
    if (u_AODebug == 1 && u_UseAO == 1) {
        FragColor = vec4(vec3(texture(u_AO, v_UV).r), 1.0);
        return;
    }

    // Chromatic aberration: red and blue taken a little outwards / inwards, growing with the distance from the centre
    // (squared, as a lens does); bloom follows, so glows fringe too
    vec2 off = (v_UV - 0.5) * length(v_UV - 0.5) * u_Chromatic * 0.03;
    vec3 hdr = texture(u_Scene, v_UV).rgb;
    if (u_Chromatic > 0.0) { hdr.r = texture(u_Scene, v_UV + off).r; hdr.b = texture(u_Scene, v_UV - off).b; }
    if (u_UseAO == 1)    hdr *= mix(1.0, texture(u_AO, v_UV).r, u_AOStrength);
    if (u_UseBloom == 1) {
        vec3 glow = texture(u_Bloom, v_UV).rgb;
        if (u_Chromatic > 0.0) { glow.r = texture(u_Bloom, v_UV + off).r; glow.b = texture(u_Bloom, v_UV - off).b; }
        hdr += glow * u_BloomIntensity;
    }
    hdr *= u_Exposure;

    // ---- colour grading, part 1: on the scene's light, before the tone map (so it rolls off, never clips)
    hdr *= u_WhiteBalance;                                              // temperature / tint
    hdr = 0.18 * pow(max(hdr, vec3(0.0)) / 0.18, vec3(u_Contrast));     // contrast about mid grey (a power curve)
    hdr = max(mix(vec3(dot(hdr, kLuma)), hdr, u_Saturation), vec3(0.0));

    vec3 mapped;
    if      (u_ToneMap == 1) mapped = hdr / (1.0 + hdr);
    else if (u_ToneMap == 2) mapped = ACES(hdr);
    else                     mapped = clamp(hdr, 0.0, 1.0);

    // ---- part 2: on the picture. Shadows take one tint and highlights another; the corners darken
    float luma = dot(mapped, kLuma);
    mapped *= mix(u_ShadowTint, u_HighlightTint, smoothstep(0.0, 0.6, luma));
    vec2 fromCentre = (v_UV - 0.5) * vec2(1.0, 0.8);
    mapped *= 1.0 - u_Vignette * smoothstep(0.25, 0.85, length(fromCentre) * 1.6);

    // Colour vision (on the linear picture): simulate it, or daltonize: the difference the eye loses (picture - as
    // seen) is added back into the channels it can still tell apart (red / green confusions into blue and green
    // brightness; blue / yellow ones into red and green)
    if (u_ColorVision > 0) {
        vec3 c = clamp(mapped, 0.0, 1.0);
        vec3 seen = SimulateCVD(u_ColorVision, c);
        if (u_ColorVisionSimulate == 1) mapped = mix(c, seen, u_ColorVisionStrength);
        else {
            vec3 err = c - seen;
            vec3 shift = u_ColorVision == 3 ? vec3(err.r + 0.7 * err.b, err.g + 0.7 * err.b, 0.0)
                                            : vec3(0.0, err.g + 0.7 * err.r, err.b + 0.7 * err.r);
            mapped = clamp(c + shift * u_ColorVisionStrength, 0.0, 1.0);
        }
    }

    if (u_Gamma == 1) mapped = pow(max(mapped, vec3(0.0)), vec3(1.0 / 2.2));

    // Film grain: fine noise, new every frame, strongest in the mid tones. An integer hash (PCG3D, Jarzynski & Olano
    // 2020) of the pixel and the frame: the old fract(sin(dot(...)) * 43758.5) ran out of float precision at
    // screen-sized arguments and drew faint diagonal lines, most visible on light surfaces.
    if (u_Grain > 0.0) {
        uvec3 h = uvec3(uvec2(gl_FragCoord.xy), uint(u_GrainSeed)) * 1664525u + 1013904223u;
        h.x += h.y * h.z; h.y += h.z * h.x; h.z += h.x * h.y;
        h ^= h >> 16u;
        h.x += h.y * h.z; h.y += h.z * h.x; h.z += h.x * h.y;
        float n = float(h.x) * (1.0 / 4294967296.0) - 0.5;
        mapped += n * u_Grain * (1.0 - abs(luma * 2.0 - 1.0) * 0.6);
    }

    FragColor = vec4(clamp(mapped, 0.0, 1.0), 1.0);
}