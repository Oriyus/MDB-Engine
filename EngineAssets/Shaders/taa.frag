#version 450 core

// Temporal anti-aliasing resolve (SceneRenderer, after the scene passes, before bloom and the tone map).
// Each frame is drawn with the projection shifted by a different sub-pixel offset (Halton 2,3). This pass blends
// the new frame into the history of earlier ones, reprojected through the motion vectors, so edges, thin leaves and
// noisy effects average out over a few frames. The history is clipped to the colour range of the current pixel's
// neighbourhood, which stops ghosting when something moves or appears.

in vec2 v_UV;
out vec4 FragColor;

uniform sampler2D u_Current;    // unit 0: this frame's HDR colour (jittered)
uniform sampler2D u_History;    // unit 1: last resolve (linear filtering)
uniform sampler2D u_Velocity;   // unit 2: motion vectors in UV (current - previous); kNoVelocity = none written
uniform sampler2D u_Depth;      // unit 3: this frame's depth
uniform mat4  u_InvViewProj;    // inverse of this frame's jittered view-projection (the depth was drawn with it)
uniform mat4  u_CurViewProj;    // this frame's, without jitter
uniform mat4  u_PrevViewProj;   // last frame's, without jitter
uniform int   u_HistoryValid;   // 0: first frame after a reset (size change, TAA just switched on)
uniform float u_Feedback;       // weight of the new frame (0.1 = 10%)
uniform int   u_ShowVelocity;   // debug view: motion vectors as colour
uniform int   u_Upscale;        // 1: this frame is smaller than the history (render scale)
uniform vec2  u_JitterPx;       // this frame's jitter in frame pixels (the image moved by it)

const float kNoVelocity = 5000.0;   // Framebuffer::kNoVelocity is 10000; anything above this means "not written"

float Luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
// Blend in a compressed space (Karis): a single very bright pixel can't dominate its neighbourhood or flicker
vec3 Compress(vec3 c)   { return c / (1.0 + Luma(c)); }
vec3 Uncompress(vec3 c) { return c / max(1.0 - Luma(c), 1e-4); }
vec3 ToYCoCg(vec3 c)   { return vec3(dot(c, vec3(0.25, 0.5, 0.25)), dot(c, vec3(0.5, 0.0, -0.5)), dot(c, vec3(-0.25, 0.5, -0.25))); }
vec3 FromYCoCg(vec3 c) { return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

// Catmull-Rom filtered history from 5 bilinear taps (sharper than one bilinear tap, which blurs over time)
vec3 SampleHistory(vec2 uv, vec2 size) {
    vec2 pos = uv * size;
    vec2 tc = floor(pos - 0.5) + 0.5;
    vec2 f = pos - tc;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 tc0 = (tc - 1.0) / size, tc3 = (tc + 2.0) / size, tc12 = (tc + w2 / w12) / size;
    vec3 c = texture(u_History, vec2(tc12.x, tc0.y)).rgb * (w12.x * w0.y)
           + texture(u_History, vec2(tc0.x, tc12.y)).rgb * (w0.x * w12.y)
           + texture(u_History, tc12).rgb * (w12.x * w12.y)
           + texture(u_History, vec2(tc3.x, tc12.y)).rgb * (w3.x * w12.y)
           + texture(u_History, vec2(tc12.x, tc3.y)).rgb * (w12.x * w3.y);
    float w = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(c / w, vec3(0.0));
}

void main() {
    // Upscaling (render scale < 1): this frame (u_Current, depth, motion) is smaller than the history and the output.
    // Each output pixel then gathers the 3 x 3 frame samples round it, weighted by how near each sample's true position
    // (texel centre minus the jitter) falls, and takes more of this frame when one lands close to it (FSR 2's idea:
    // over the jitter phases every output pixel is hit by a near sample).
    ivec2 size = textureSize(u_Current, 0);              // the frame's (render) size
    vec2 outSize = vec2(textureSize(u_History, 0));      // the history's = the output's
    vec2 uv = gl_FragCoord.xy / outSize;
    vec2 rp = uv * vec2(size);                            // this output pixel in frame pixels
    // upscaling: the frame sample nearest this pixel (texel i holds the point i + 0.5 - jitter), so neighbouring output
    // pixels gather (and clip to) differently centred neighbourhoods: from floor(rp) a 2 x 2 block shared one box,
    // and clipped history came out in blocks
    ivec2 p = u_Upscale == 1 ? clamp(ivec2(floor(rp + u_JitterPx)), ivec2(0), size - 1) : ivec2(gl_FragCoord.xy);
    vec2 texel = 1.0 / vec2(size);

    // The closest surface in the 3x3 neighbourhood gives the motion (edges move with the object in front)
    float bestDepth = 1.0;
    ivec2 bp = p;
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++) {
            ivec2 q = clamp(p + ivec2(x, y), ivec2(0), size - 1);
            float d = texelFetch(u_Depth, q, 0).r;
            if (d < bestDepth) { bestDepth = d; bp = q; }
        }
    vec2 velocity = texelFetch(u_Velocity, bp, 0).rg;
    if (velocity.x > kNoVelocity) {
        // Nothing wrote a motion vector (the sky, see-through parts): the camera's motion, from the depth
        vec2 buv = (vec2(bp) + 0.5) * texel;
        vec4 world = u_InvViewProj * vec4(buv * 2.0 - 1.0, bestDepth * 2.0 - 1.0, 1.0);
        world /= world.w;
        vec4 cur = u_CurViewProj * world, prev = u_PrevViewProj * world;
        velocity = (cur.xy / cur.w - prev.xy / prev.w) * 0.5;
    }
    if (any(isnan(velocity)) || any(isinf(velocity))) velocity = vec2(0.0);

    if (u_ShowVelocity == 1) {
        vec2 px = velocity * vec2(size);              // pixels moved since last frame: 16 px = full colour
        FragColor = vec4(min(abs(px) / 16.0, vec2(1.0)), 0.0, 1.0);
        return;
    }

    // This frame's colour here, and the colour range of the neighbourhood (mean and spread, in compressed YCoCg)
    vec3 current = vec3(0.0);
    float closeness = 1.0;                            // upscaling: how near the nearest sample is (1 = on the pixel)
    vec3 m1 = vec3(0.0), m2 = vec3(0.0), lo = vec3(1e9), hi = vec3(-1e9);
    vec3 wide = vec3(0.0);                            // upscaling: a softer reconstruction, for where history is lost
    float wideSum = 0.0;
    float wsum = 0.0, nearest = 1e9;
    vec2 toOut = outSize / vec2(size);
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++) {
            ivec2 q = clamp(p + ivec2(x, y), ivec2(0), size - 1);
            vec3 raw = max(texelFetch(u_Current, q, 0).rgb, vec3(0.0));
            vec3 c = ToYCoCg(Compress(raw));
            m1 += c;
            lo = min(lo, c);
            hi = max(hi, c);
            m2 += c * c;
            if (u_Upscale == 1) {
                // weighed by the distance in output pixels (Blackman-Harris as a Gaussian, like FSR 2 / TAAU): only
                // samples that really fall near this pixel count; the sum is how much this frame knows here
                vec2 dOut = ((vec2(p + ivec2(x, y)) + 0.5 - u_JitterPx) - rp) * toOut;
                float w = exp(-2.29 * dot(dOut, dOut));
                current += Compress(raw) * w;
                wsum += w;
                float ww = exp(-0.55 * dot(dOut, dOut));
                wide += Compress(raw) * ww;
                wideSum += ww;
            }
        }
    if (u_Upscale == 1) {
        wide = wide / max(wideSum, 1e-6);
        current = Uncompress(current / max(wsum, 1e-6));
        closeness = min(wsum, 1.0);
    }
    else current = texelFetch(u_Current, p, 0).rgb;
    m1 /= 9.0;
    vec3 sigma = sqrt(max(m2 / 9.0 - m1 * m1, vec3(0.0)));
    vec3 boxMin = m1 - 1.1 * sigma, boxMax = m1 + 1.1 * sigma;
    // upscaling: the 3 x 3 frame samples span 6 x 6 output pixels and move with the jitter, so a mean-and-spread box
    // would clip the history differently every frame (thin detail flickers): their min / max instead
    if (u_Upscale == 1) { boxMin = lo; boxMax = hi; }

    vec2 prevUV = uv - velocity;
    vec3 cur = ToYCoCg(Compress(current));
    if (u_HistoryValid == 0 || any(lessThan(prevUV, vec2(0.0))) || any(greaterThan(prevUV, vec2(1.0)))) {
        // nothing to blend with (first frame, or it came on screen); upscaling keeps how much this frame knew here
        FragColor = u_Upscale == 1 ? vec4(Uncompress(wide), closeness) : vec4(current, 1.0);
        return;
    }
    vec3 hist = ToYCoCg(Compress(SampleHistory(prevUV, outSize)));

    // Clip the history towards the neighbourhood's mean until it fits the box (keeps its hue, unlike clamping)
    vec3 centre = 0.5 * (boxMax + boxMin), extent = 0.5 * (boxMax - boxMin) + 1e-5;
    // upscaling: a min / max box of grey surfaces is almost flat in Co / Cg, and the slightest colour noise then reads
    // as a far clip that pulls the history to the box's middle brightness (fine bars went grey): pad the chroma
    if (u_Upscale == 1) extent += vec3(0.002, 0.01, 0.01);
    vec3 offset = hist - centre;
    vec3 units = abs(offset / extent);
    float m = max(units.x, max(units.y, units.z));
    if (m > 1.0) hist = centre + offset / m;

    // A little more of the new frame where things move fast: less smearing, the clip does the rest. Upscaling takes
    // more of a frame whose sample lands near this pixel, less of one whose samples are all far
    float speed = length(velocity * outSize);
    if (u_Upscale == 1) {
        // Accumulate by weight (the history's alpha = the sample weight gathered so far, capped): this frame counts as
        // much as its samples here are worth. History that had to be clipped is trusted less (ghosts fade at once).
        float histW = texture(u_History, prevUV).a;
        // (measured against a padded box: in flat areas the box is a hair wide, and noise would read as a far clip)
        vec3 unitsW = abs(offset / (extent + 0.02 + 0.05 * abs(centre)));
        histW *= clamp(1.0 / max(max(unitsW.x, max(unitsW.y, unitsW.z)), 1.0), 0.1, 1.0);
        float maxW = mix(1.0 / u_Feedback, 3.0, clamp(speed / 30.0, 0.0, 1.0));
        histW = min(histW, maxW);
        // little history here (it moved, swayed or just appeared): this frame alone, through a wider kernel, so it isn't
        // blocky (the near-sample one is close to nearest-neighbour); with history the sharp one refines it
        vec3 fresh = mix(ToYCoCg(wide), cur, clamp(histW / maxW, 0.0, 1.0));
        float total = histW + closeness;
        vec3 upscaled = Uncompress(FromYCoCg((hist * histW + fresh * closeness) / max(total, 1e-5)));
        if (any(isnan(upscaled)) || any(isinf(upscaled))) upscaled = current;
        FragColor = vec4(max(upscaled, vec3(0.0)), min(total, maxW));
        return;
    }
    float alpha = mix(u_Feedback, 0.25, clamp(speed / 30.0, 0.0, 1.0));
    vec3 result = Uncompress(FromYCoCg(mix(hist, cur, clamp(alpha, 0.0, 1.0))));
    if (any(isnan(result)) || any(isinf(result))) result = current;
    FragColor = vec4(max(result, vec3(0.0)), 1.0);
}
