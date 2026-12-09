#include "LightmapTracer.h"

#include <algorithm>
#include <cmath>
#include <thread>

namespace Engine::Bake {

    namespace {
        constexpr float kPi = 3.14159265358979f;

        // Face of a cube map for a direction, and the uv on it (GL's table: +X -X +Y -Y +Z -Z)
        int CubeFace(const glm::vec3& d, glm::vec2& uv) {
            const glm::vec3 a = glm::abs(d);
            float sc, tc, ma;
            int face;
            if (a.x >= a.y && a.x >= a.z) { ma = a.x; if (d.x > 0) { face = 0; sc = -d.z; tc = -d.y; } else { face = 1; sc = d.z; tc = -d.y; } }
            else if (a.y >= a.z)           { ma = a.y; if (d.y > 0) { face = 2; sc = d.x; tc = d.z; } else { face = 3; sc = d.x; tc = -d.z; } }
            else                           { ma = a.z; if (d.z > 0) { face = 4; sc = d.x; tc = -d.y; } else { face = 5; sc = -d.x; tc = -d.y; } }
            uv = glm::vec2(sc / ma, tc / ma) * 0.5f + 0.5f;
            return face;
        }

        // A frame round n: t, b, n
        void Basis(const glm::vec3& n, glm::vec3& t, glm::vec3& b) {
            const float s = n.z >= 0.0f ? 1.0f : -1.0f;              // Duff et al. 2017
            const float a = -1.0f / (s + n.z), c = n.x * n.y * a;
            t = glm::vec3(1.0f + s * n.x * n.x * a, s * c, -s * n.x);
            b = glm::vec3(c, s + n.y * n.y * a, -n.y);
        }
        glm::vec3 CosineDir(const glm::vec3& n, float u1, float u2) {
            glm::vec3 t, b;
            Basis(n, t, b);
            const float r = std::sqrt(u1), phi = 2.0f * kPi * u2;
            return glm::normalize(t * (r * std::cos(phi)) + b * (r * std::sin(phi)) + n * std::sqrt(std::max(0.0f, 1.0f - u1)));
        }

        // Small fast random numbers (PCG-style hash), one stream per texel
        struct Rng {
            uint32_t s;
            explicit Rng(uint32_t seed) : s(seed * 747796405u + 2891336453u) {}
            float Next() {
                s = s * 747796405u + 2891336453u;
                uint32_t w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
                w = (w >> 22u) ^ w;
                return (float)(w >> 8) * (1.0f / 16777216.0f);
            }
        };
        float RadicalInverse(uint32_t i) {
            i = (i << 16u) | (i >> 16u);
            i = ((i & 0x55555555u) << 1u) | ((i & 0xAAAAAAAAu) >> 1u);
            i = ((i & 0x33333333u) << 2u) | ((i & 0xCCCCCCCCu) >> 2u);
            i = ((i & 0x0F0F0F0Fu) << 4u) | ((i & 0xF0F0F0F0u) >> 4u);
            i = ((i & 0x00FF00FFu) << 8u) | ((i & 0xFF00FF00u) >> 8u);
            return (float)i * 2.3283064365386963e-10f;
        }

        float Falloff(float d, float range) {                  // = PointLightFalloff (LightClusters.cpp, lights.glsl)
            if (range <= 0.0f || d >= range) return 0.0f;
            float q = d / range; q *= q; q *= q;
            const float w = std::clamp(1.0f - q, 0.0f, 1.0f);
            return w * w / (1.0f + 0.02f * d * d);
        }
        float SmoothStep(float a, float b, float x) {
            const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        struct Box {
            glm::vec3 Min{ 1e30f }, Max{ -1e30f };
            void Grow(const glm::vec3& p) { Min = glm::min(Min, p); Max = glm::max(Max, p); }
            void Grow(const Box& b) { Min = glm::min(Min, b.Min); Max = glm::max(Max, b.Max); }
            float Area() const { const glm::vec3 e = Max - Min; return e.x < 0 ? 0.0f : 2.0f * (e.x * e.y + e.y * e.z + e.z * e.x); }
        };

        bool HitBox(const glm::vec3& o, const glm::vec3& inv, const glm::vec3& mn, const glm::vec3& mx, float tMax, float& tNear) {
            const glm::vec3 t0 = (mn - o) * inv, t1 = (mx - o) * inv;
            const glm::vec3 lo = glm::min(t0, t1), hi = glm::max(t0, t1);
            tNear = std::max(std::max(lo.x, lo.y), std::max(lo.z, 0.0f));
            const float tFar = std::min(std::min(hi.x, hi.y), std::min(hi.z, tMax));
            return tNear <= tFar;
        }
    }

    glm::vec3 Sky::At(const glm::vec3& dir) const {
        if (Faces.empty() || Size <= 0) return Uniform * Scale;
        const float c = std::cos(Rotation), s = std::sin(Rotation);
        const glm::vec3 d(c * dir.x + s * dir.z, dir.y, -s * dir.x + c * dir.z);   // lit.frag's EnvDir
        glm::vec2 uv;
        const int f = CubeFace(d, uv);
        const int x = std::clamp((int)(uv.x * Size), 0, Size - 1), y = std::clamp((int)(uv.y * Size), 0, Size - 1);
        const float* p = &Faces[((size_t)f * Size * Size + (size_t)y * Size + x) * 3];
        return glm::vec3(p[0], p[1], p[2]) * Scale;
    }

    glm::vec4 Texture::At(const glm::vec2& uv) const {
        if (Width <= 0 || Height <= 0) return glm::vec4(1.0f);
        int x = (int)std::floor(uv.x * Width) % Width, y = (int)std::floor(uv.y * Height) % Height;
        if (x < 0) x += Width;
        if (y < 0) y += Height;
        return Texels[(size_t)y * Width + x];
    }

    // ---------------------------------------------------------------- the hierarchy
    World::World(Scene scene) : m_Scene(std::move(scene)) { Build(); }

    void World::Build() {
        const auto& tris = m_Scene.Triangles;
        const size_t n = tris.size();
        m_Order.resize(n);
        m_E1.resize(n); m_E2.resize(n);
        std::vector<Box> boxes(n);
        std::vector<glm::vec3> centres(n);
        for (size_t i = 0; i < n; i++) {
            m_Order[i] = (uint32_t)i;
            m_E1[i] = tris[i].P1 - tris[i].P0;
            m_E2[i] = tris[i].P2 - tris[i].P0;
            boxes[i].Grow(tris[i].P0); boxes[i].Grow(tris[i].P1); boxes[i].Grow(tris[i].P2);
            centres[i] = (boxes[i].Min + boxes[i].Max) * 0.5f;
        }
        m_Nodes.clear();
        m_Nodes.reserve(n * 2 + 1);
        if (n == 0) { m_Nodes.push_back(Node{ glm::vec3(0.0f), glm::vec3(-1.0f), 0, 0 }); return; }
        struct Job { uint32_t Node, First, Count; };
        std::vector<Job> stack;
        m_Nodes.push_back({});
        stack.push_back({ 0, 0, (uint32_t)n });
        constexpr int kBins = 16;
        while (!stack.empty()) {
            const Job j = stack.back();
            stack.pop_back();
            Box bounds, cbounds;
            for (uint32_t k = j.First; k < j.First + j.Count; k++) { bounds.Grow(boxes[m_Order[k]]); cbounds.Grow(centres[m_Order[k]]); }
            m_Nodes[j.Node].Min = bounds.Min;
            m_Nodes[j.Node].Max = bounds.Max;
            if (j.Count <= 4) { m_Nodes[j.Node].Left = j.First; m_Nodes[j.Node].Count = j.Count; continue; }
            // Binned SAH over the widest centre axis
            const glm::vec3 ext = cbounds.Max - cbounds.Min;
            const int axis = ext.x > ext.y && ext.x > ext.z ? 0 : (ext.y > ext.z ? 1 : 2);
            uint32_t mid = j.First + j.Count / 2;
            if (ext[axis] > 1e-9f) {
                Box bin[kBins];
                uint32_t cnt[kBins] = {};
                const float scale = kBins / ext[axis];
                auto binOf = [&](uint32_t t) { return std::min(kBins - 1, (int)((centres[t][axis] - cbounds.Min[axis]) * scale)); };
                for (uint32_t k = j.First; k < j.First + j.Count; k++) { const int b = binOf(m_Order[k]); bin[b].Grow(boxes[m_Order[k]]); cnt[b]++; }
                float best = 1e30f;
                int split = -1;
                for (int s = 1; s < kBins; s++) {
                    Box l, r; uint32_t nl = 0, nr = 0;
                    for (int b = 0; b < s; b++) { l.Grow(bin[b]); nl += cnt[b]; }
                    for (int b = s; b < kBins; b++) { r.Grow(bin[b]); nr += cnt[b]; }
                    if (nl == 0 || nr == 0) continue;
                    const float cost = l.Area() * nl + r.Area() * nr;
                    if (cost < best) { best = cost; split = s; }
                }
                if (split > 0) {
                    auto it = std::partition(m_Order.begin() + j.First, m_Order.begin() + j.First + j.Count,
                                             [&](uint32_t t) { return binOf(t) < split; });
                    mid = (uint32_t)(it - m_Order.begin());
                }
            }
            if (mid == j.First || mid == j.First + j.Count) mid = j.First + j.Count / 2;   // all centres together: halve
            const uint32_t left = (uint32_t)m_Nodes.size();
            m_Nodes.push_back({}); m_Nodes.push_back({});
            m_Nodes[j.Node].Left = left;
            m_Nodes[j.Node].Count = 0;
            stack.push_back({ left, j.First, mid - j.First });
            stack.push_back({ left + 1, mid, j.First + j.Count - mid });
        }
    }

    int World::Intersect(const glm::vec3& o, const glm::vec3& d, float tMax, float& tOut, bool& back, glm::vec2* bary) const {
        const glm::vec3 inv = 1.0f / glm::vec3(std::abs(d.x) > 1e-12f ? d.x : 1e-12f, std::abs(d.y) > 1e-12f ? d.y : 1e-12f,
                                                std::abs(d.z) > 1e-12f ? d.z : 1e-12f);
        uint32_t stack[64];
        int sp = 0;
        stack[sp++] = 0;
        int hit = -1;
        float best = tMax;
        glm::vec2 hitUv(0.0f);
        while (sp > 0) {
            const Node& nd = m_Nodes[stack[--sp]];
            float tn;
            if (!HitBox(o, inv, nd.Min, nd.Max, best, tn)) continue;
            if (nd.Count > 0) {
                for (uint32_t k = nd.Left; k < nd.Left + nd.Count; k++) {
                    const uint32_t t = m_Order[k];
                    const glm::vec3 p = glm::cross(d, m_E2[t]);
                    const float det = glm::dot(m_E1[t], p);
                    if (std::abs(det) < 1e-12f) continue;
                    const float id = 1.0f / det;
                    const glm::vec3 s = o - m_Scene.Triangles[t].P0;
                    const float u = glm::dot(s, p) * id;
                    if (u < 0.0f || u > 1.0f) continue;
                    const glm::vec3 q = glm::cross(s, m_E1[t]);
                    const float v = glm::dot(d, q) * id;
                    if (v < 0.0f || u + v > 1.0f) continue;
                    const float tt = glm::dot(m_E2[t], q) * id;
                    if (tt > 1e-5f && tt < best) {
                        const Triangle& tr = m_Scene.Triangles[t];
                        if (tr.Cutoff >= 0.0f && tr.Texture >= 0) {          // a cut-out: through where its alpha is low
                            const glm::vec2 uv = tr.Uv0 * (1.0f - u - v) + tr.Uv1 * u + tr.Uv2 * v;
                            if (m_Scene.Textures[(size_t)tr.Texture].At(uv).a < tr.Cutoff) continue;
                        }
                        best = tt; hit = (int)t; back = det < 0.0f; hitUv = glm::vec2(u, v);
                    }
                }
            }
            else if (sp < 62) {
                // Nearer child last (popped first)
                const Node& a = m_Nodes[nd.Left];
                const Node& b = m_Nodes[nd.Left + 1];
                float ta, tb;
                const bool ha = HitBox(o, inv, a.Min, a.Max, best, ta), hb = HitBox(o, inv, b.Min, b.Max, best, tb);
                if (ha && hb) {
                    if (ta < tb) { stack[sp++] = nd.Left + 1; stack[sp++] = nd.Left; }
                    else { stack[sp++] = nd.Left; stack[sp++] = nd.Left + 1; }
                }
                else if (ha) stack[sp++] = nd.Left;
                else if (hb) stack[sp++] = nd.Left + 1;
            }
        }
        tOut = best;
        if (bary) *bary = hitUv;
        return hit;
    }

    bool World::Occluded(const glm::vec3& o, const glm::vec3& d, float tMax) const {
        float t;
        bool back;
        return Intersect(o, d, tMax, t, back) >= 0;     // (any-hit would be a little faster; this is simpler)
    }

    // ---------------------------------------------------------------- tracing
    namespace {
        // Direct light at a surface point (sun and lamps, shadow rays): what it sends back is albedo x this
        glm::vec3 DirectAt(const World& w, const glm::vec3& p, const glm::vec3& n) {
            glm::vec3 sum(0.0f);
            const glm::vec3 o = p + n * 0.002f;
            for (const Light& l : w.Data().Lights) {
                if (l.Sun) {
                    const glm::vec3 L = -l.Dir;
                    const float ndl = glm::dot(n, L);
                    if (ndl <= 0.0f) continue;
                    if (!w.Occluded(o, L, 1e5f)) sum += l.Color * ndl;
                    continue;
                }
                glm::vec3 L = l.Pos - p;
                const float d = glm::length(L);
                if (d < 1e-4f || d >= l.Range) continue;
                L /= d;
                const float ndl = glm::dot(n, L);
                if (ndl <= 0.0f) continue;
                float a = Falloff(d, l.Range);
                if (l.CosOuter > -1.5f) a *= SmoothStep(l.CosOuter, l.CosInner, glm::dot(-L, l.Dir));
                if (a <= 1e-5f) continue;
                if (!w.Occluded(o, L, d - 0.01f)) sum += l.Color * (a * ndl);
            }
            return sum;
        }

        // The radiance arriving along one ray from a texel, a random path of at most `bounces` bounces.
        // backHit: the first hit was a back face (the texel is inside something).
        glm::vec3 Radiance(const World& w, glm::vec3 o, glm::vec3 d, int bounces, Rng& rng, bool& backHit) {
            glm::vec3 total(0.0f), through(1.0f);
            backHit = false;
            for (int b = 0; ; b++) {
                float t;
                bool back = false;
                glm::vec2 bary;
                const int hit = w.Intersect(o, d, 1e5f, t, back, &bary);
                if (hit < 0) { total += through * w.Data().SkyLight.At(d); break; }
                const Triangle& tri = w.Data().Triangles[(size_t)hit];
                if (back && !tri.DoubleSided) { if (b == 0) backHit = true; break; }
                total += through * tri.Emission;
                if (b >= bounces) break;
                const glm::vec3 p = o + d * t;
                glm::vec3 n = glm::normalize(glm::cross(tri.P1 - tri.P0, tri.P2 - tri.P0));
                if (glm::dot(n, d) > 0.0f) n = -n;
                glm::vec3 albedo = tri.Albedo;
                if (tri.Texture >= 0) {                     // the material's texture where the ray landed
                    const glm::vec2 uv = tri.Uv0 * (1.0f - bary.x - bary.y) + tri.Uv1 * bary.x + tri.Uv2 * bary.y;
                    albedo *= glm::vec3(w.Data().Textures[(size_t)tri.Texture].At(uv));
                }
                through *= albedo;
                total += through * DirectAt(w, p, n);
                if (std::max(through.x, std::max(through.y, through.z)) < 0.01f) break;
                o = p + n * 0.002f;
                d = CosineDir(n, rng.Next(), rng.Next());
            }
            return total;
        }

        // The shadowmask of a texel: the share of shadow rays that reach the sun (x) and each mask lamp (y, z, w). Rays to
        // the sun spread over its disc, to a lamp over a ball of its radius. A light the surface faces away from, or out of a
        // lamp's reach, counts as seen (the real-time shading gives nothing there anyway).
        glm::vec4 MaskAt(const World& w, const Texel& tx, const Options& opt, int sun, Rng& rng) {
            glm::vec4 m(1.0f);
            const int n = std::max(opt.MaskSamples, 1);
            const glm::vec3 o = tx.Pos + tx.Normal * 0.003f;
            const auto& lights = w.Data().Lights;
            if (opt.SunMask && sun >= 0) {
                const Light& l = lights[(size_t)sun];
                const glm::vec3 L = -glm::normalize(l.Dir);
                if (glm::dot(tx.Normal, L) > 0.0f) {
                    glm::vec3 t, b;
                    Basis(L, t, b);
                    const float spread = std::tan(std::max(l.Radius, 0.0f));
                    int seen = 0;
                    for (int s = 0; s < n; s++) {
                        const float r = spread * std::sqrt((s + rng.Next()) / n), phi = 2.0f * kPi * RadicalInverse((uint32_t)s);
                        const glm::vec3 d = glm::normalize(L + t * (r * std::cos(phi)) + b * (r * std::sin(phi)));
                        if (!w.Occluded(o, d, 1e5f)) seen++;
                    }
                    m.x = (float)seen / n;
                }
            }
            for (int c = 0; c < 3; c++) {
                int li = -1;                         // the channel's lamp that reaches this texel
                for (int k : opt.MaskLights[c])
                    if (k >= 0 && k < (int)lights.size() && glm::distance(lights[(size_t)k].Pos, tx.Pos) < lights[(size_t)k].Range) { li = k; break; }
                if (li < 0) continue;
                const Light& l = lights[(size_t)li];
                const glm::vec3 toL = l.Pos - tx.Pos;
                const float dist = glm::length(toL);
                if (dist < 1e-4f || glm::dot(tx.Normal, toL) <= 0.0f) continue;
                const float rad = std::min(std::max(l.Radius, 0.02f), dist * 0.5f);
                int seen = 0;
                for (int s = 0; s < n; s++) {
                    // a point in the lamp's ball (cube rejection-free: a direction and a radius)
                    const float z = 1.0f - 2.0f * rng.Next(), phi = 2.0f * kPi * rng.Next(), rr = std::sqrt(std::max(0.0f, 1.0f - z * z));
                    const glm::vec3 p = l.Pos + glm::vec3(rr * std::cos(phi), z, rr * std::sin(phi)) * (rad * std::cbrt(rng.Next()));
                    glm::vec3 d = p - o;
                    const float len = glm::length(d);
                    if (len < 1e-4f) { seen++; continue; }
                    d /= len;
                    if (!w.Occluded(o, d, std::max(len - rad - 0.05f, 0.0f))) seen++;   // (a bulb round the lamp doesn't hide it)
                }
                m[c + 1] = (float)seen / n;
            }
            return m;
        }
    }

    void TraceTexels(const World& world, const std::vector<Texel>& texels, const Options& opt,
                     std::vector<glm::vec3>& out, std::vector<uint8_t>& valid,
                     std::atomic<size_t>* done, const std::atomic<bool>* cancel, std::vector<glm::vec4>* mask, std::vector<glm::vec3>* dirs) {
        out.assign(texels.size(), glm::vec3(0.0f));
        if (mask) mask->assign(texels.size(), glm::vec4(1.0f));
        if (dirs) dirs->assign(texels.size(), glm::vec3(0.0f));
        const bool wantMask = mask && (opt.SunMask || !opt.MaskLights[0].empty() || !opt.MaskLights[1].empty() || !opt.MaskLights[2].empty());
        int sun = -1;
        for (size_t l = 0; l < world.Data().Lights.size(); l++) if (world.Data().Lights[l].Sun) { sun = (int)l; break; }
        valid.assign(texels.size(), 0);
        const int samples = std::max(opt.Samples, 1);
        std::atomic<size_t> next{ 0 };
        constexpr size_t kChunk = 32;
        auto work = [&]() {
            for (;;) {
                if (cancel && cancel->load()) return;
                const size_t first = next.fetch_add(kChunk);
                if (first >= texels.size()) return;
                const size_t last = std::min(first + kChunk, texels.size());
                for (size_t i = first; i < last; i++) {
                    const Texel& tx = texels[i];
                    Rng rng((uint32_t)i * 9781u + 1u);
                    // Hammersley points turned by a random offset per texel (less noise than plain random)
                    const float r1 = rng.Next(), r2 = rng.Next();
                    glm::vec3 sum(0.0f), dsum(0.0f);
                    float lsum = 0.0f;
                    int backs = 0;
                    const glm::vec3 o = tx.Pos + tx.Normal * 0.003f;
                    for (int s = 0; s < samples; s++) {
                        float u1 = (s + 0.5f) / samples + r1, u2 = RadicalInverse((uint32_t)s) + r2;
                        u1 -= std::floor(u1); u2 -= std::floor(u2);
                        bool back;
                        const glm::vec3 dir = CosineDir(tx.Normal, u1, u2);
                        const glm::vec3 L = Radiance(world, o, dir, std::max(opt.Bounces, 0), rng, back);
                        if (back) backs++;
                        else {
                            sum += L;
                            const float lum = 0.2126f * L.x + 0.7152f * L.y + 0.0722f * L.z;
                            dsum += dir * lum; lsum += lum;          // where the light comes from, weighted by brightness
                        }
                    }
                    const int good = samples - backs;
                    // Inside geometry: a quarter of the rays or more hit back faces (a texel under a wall's foot)
                    valid[i] = backs * 4 < samples ? 1 : 0;
                    out[i] = good > 0 ? sum / (float)good : glm::vec3(0.0f);
                    if (wantMask) (*mask)[i] = MaskAt(world, tx, opt, sun, rng);
                    if (dirs && lsum > 0.0f) (*dirs)[i] = dsum / lsum;     // length 0 (light from all round) .. 1 (one way)
                }
                if (done) done->fetch_add(last - first);
            }
        };
        const unsigned threads = std::max(1u, std::thread::hardware_concurrency() > 1 ? std::thread::hardware_concurrency() - 1 : 1u);
        std::vector<std::thread> pool;
        for (unsigned t = 1; t < threads; t++) pool.emplace_back(work);
        work();
        for (auto& t : pool) t.join();
    }

    // ---------------------------------------------------------------- texels
    void RasterizeTexels(const std::vector<UvTriangle>& tris, int x0, int y0, int w, int h, int pageSize,
                         std::vector<Texel>& texels, std::vector<glm::ivec2>& places, std::vector<uint8_t>& covered) {
        // Which triangle each texel of the square takes: its centre inside; else (thin triangles, edges) the nearest
        // triangle within a texel, so chart borders are lit too
        std::vector<float> dist((size_t)w * h, 1e30f);
        std::vector<glm::vec3> pos((size_t)w * h), nrm((size_t)w * h);
        for (const UvTriangle& t : tris) {
            glm::vec2 a = t.Uv[0], b = t.Uv[1], c = t.Uv[2];
            const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
            if (std::abs(area) < 1e-12f) continue;
            const glm::vec2 mn = glm::min(a, glm::min(b, c)) - 1.0f, mx = glm::max(a, glm::max(b, c)) + 1.0f;
            const int ix0 = std::max((int)std::floor(mn.x), x0), iy0 = std::max((int)std::floor(mn.y), y0);
            const int ix1 = std::min((int)std::ceil(mx.x), x0 + w - 1), iy1 = std::min((int)std::ceil(mx.y), y0 + h - 1);
            for (int y = iy0; y <= iy1; y++)
                for (int x = ix0; x <= ix1; x++) {
                    const glm::vec2 p(x + 0.5f, y + 0.5f);
                    float w0 = ((b.x - p.x) * (c.y - p.y) - (c.x - p.x) * (b.y - p.y)) / area;
                    float w1 = ((c.x - p.x) * (a.y - p.y) - (a.x - p.x) * (c.y - p.y)) / area;
                    float w2 = 1.0f - w0 - w1;
                    // Distance outside the triangle, in texels (0 inside), from the barycentrics' worst
                    const float out = std::max(0.0f, -std::min(w0, std::min(w1, w2)));
                    float d = out * std::sqrt(std::abs(area));
                    if (d > 1.0f) continue;
                    const size_t k = (size_t)(y - y0) * w + (x - x0);
                    if (d >= dist[k]) continue;
                    if (out > 0.0f) {                       // clamp onto the triangle
                        w0 = std::max(w0, 0.0f); w1 = std::max(w1, 0.0f); w2 = std::max(w2, 0.0f);
                        const float s = w0 + w1 + w2; w0 /= s; w1 /= s; w2 /= s;
                    }
                    dist[k] = d;
                    pos[k] = t.Pos[0] * w0 + t.Pos[1] * w1 + t.Pos[2] * w2;
                    const glm::vec3 n = t.Normal[0] * w0 + t.Normal[1] * w1 + t.Normal[2] * w2;
                    nrm[k] = glm::length(n) > 1e-6f ? glm::normalize(n) : glm::vec3(0, 1, 0);
                }
        }
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const size_t k = (size_t)y * w + x;
                if (dist[k] > 1.0f) continue;
                texels.push_back({ pos[k], nrm[k] });
                places.push_back({ x0 + x, y0 + y });
                covered[(size_t)(y0 + y) * pageSize + (x0 + x)] = 1;
            }
    }

    void Dilate(std::vector<glm::vec3>& rgb, std::vector<uint8_t>& valid, int size, int rings) {
        std::vector<uint8_t> next;
        std::vector<glm::vec3> add;
        for (int r = 0; r < rings; r++) {
            next = valid;
            bool any = false;
            for (int y = 0; y < size; y++)
                for (int x = 0; x < size; x++) {
                    const size_t k = (size_t)y * size + x;
                    if (valid[k]) continue;
                    glm::vec3 sum(0.0f);
                    int n = 0;
                    for (int dy = -1; dy <= 1; dy++)
                        for (int dx = -1; dx <= 1; dx++) {
                            const int xx = x + dx, yy = y + dy;
                            if (xx < 0 || yy < 0 || xx >= size || yy >= size) continue;
                            const size_t j = (size_t)yy * size + xx;
                            if (valid[j]) { sum += rgb[j]; n++; }
                        }
                    if (n > 0) { rgb[k] = sum / (float)n; next[k] = 1; any = true; }
                }
            valid.swap(next);
            if (!any) break;
        }
    }

    void Smooth(std::vector<glm::vec3>& rgb, const std::vector<uint8_t>& valid, int size) {
        std::vector<glm::vec3> out = rgb;
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++) {
                const size_t k = (size_t)y * size + x;
                if (!valid[k]) continue;
                const float lk = rgb[k].x + rgb[k].y + rgb[k].z;
                glm::vec3 sum(0.0f);
                float wsum = 0.0f;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        const int xx = x + dx, yy = y + dy;
                        if (xx < 0 || yy < 0 || xx >= size || yy >= size) continue;
                        const size_t j = (size_t)yy * size + xx;
                        if (!valid[j]) continue;
                        const float lj = rgb[j].x + rgb[j].y + rgb[j].z;
                        // alike texels count fully, ones far brighter or darker (a shadow's edge) hardly
                        const float diff = std::abs(lj - lk) / (std::max(lj, lk) + 1e-3f);
                        const float wt = (dx == 0 && dy == 0 ? 2.0f : 1.0f) * std::max(0.0f, 1.0f - diff * 2.0f);
                        sum += rgb[j] * wt;
                        wsum += wt;
                    }
                if (wsum > 0.0f) out[k] = sum / wsum;
            }
        rgb.swap(out);
    }

} // namespace Engine::Bake
