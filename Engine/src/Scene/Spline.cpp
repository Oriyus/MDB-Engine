#include "Scene/Spline.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scene/Terrain.h"
#include "Renderer/Mesh.h"
#include "Core/Log.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Engine {

    namespace {
        uint64_t Fnv(uint64_t h, const void* data, size_t n) {
            const auto* p = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
            return h;
        }
        template <class T> uint64_t FnvOf(uint64_t h, const T& v) { return Fnv(h, &v, sizeof(T)); }

        // Centripetal Catmull-Rom (Barry-Goldman pyramid), alpha 0.5, between p1 and p2 at u (0..1)
        glm::vec3 CatmullRom(const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2, const glm::vec3& p3, float u) {
            auto knot = [](float t, const glm::vec3& a, const glm::vec3& b) {
                return t + std::max(std::sqrt(glm::length(b - a)), 1e-3f);
            };
            const float t0 = 0.0f, t1 = knot(t0, p0, p1), t2 = knot(t1, p1, p2), t3 = knot(t2, p2, p3);
            const float t = t1 + (t2 - t1) * u;
            const glm::vec3 a1 = (t1 - t) / (t1 - t0) * p0 + (t - t0) / (t1 - t0) * p1;
            const glm::vec3 a2 = (t2 - t) / (t2 - t1) * p1 + (t - t1) / (t2 - t1) * p2;
            const glm::vec3 a3 = (t3 - t) / (t3 - t2) * p2 + (t - t2) / (t3 - t2) * p3;
            const glm::vec3 b1 = (t2 - t) / (t2 - t0) * a1 + (t - t0) / (t2 - t0) * a2;
            const glm::vec3 b2 = (t3 - t) / (t3 - t1) * a2 + (t - t1) / (t3 - t1) * a3;
            return (t2 - t) / (t2 - t1) * b1 + (t - t1) / (t2 - t1) * b2;
        }

        // Distances and tangents of a polyline whose positions are filled in
        void Finish(SplineCurve& c) {
            auto& s = c.Samples;
            c.Length = 0.0f;
            c.Min = glm::vec3(1e30f); c.Max = glm::vec3(-1e30f);
            for (size_t i = 0; i < s.size(); i++) {
                if (i > 0) c.Length += glm::length(s[i].Position - s[i - 1].Position);
                s[i].Distance = c.Length;
                c.Min = glm::min(c.Min, s[i].Position);
                c.Max = glm::max(c.Max, s[i].Position);
            }
            if (s.empty()) { c.Min = c.Max = glm::vec3(0.0f); return; }
            for (size_t i = 0; i < s.size(); i++) {
                size_t a = i > 0 ? i - 1 : (c.Closed && s.size() > 2 ? s.size() - 2 : 0);
                size_t b = i + 1 < s.size() ? i + 1 : (c.Closed && s.size() > 2 ? 1 : s.size() - 1);
                glm::vec3 d = s[b].Position - s[a].Position;
                if (glm::dot(d, d) < 1e-12f) d = i > 0 ? s[i].Position - s[i - 1].Position : glm::vec3(0.0f, 0.0f, 1.0f);
                s[i].Tangent = glm::dot(d, d) > 1e-12f ? glm::normalize(d) : glm::vec3(0.0f, 0.0f, 1.0f);
            }
        }

        bool ClosestOnSegment(const glm::vec3& a, const glm::vec3& b, const glm::vec3& p, bool horizontal, float& t, float& gap2) {
            glm::vec3 ab = b - a, ap = p - a;
            if (horizontal) { ab.y = 0.0f; ap.y = 0.0f; }
            const float len2 = glm::dot(ab, ab);
            t = len2 > 1e-12f ? glm::clamp(glm::dot(ap, ab) / len2, 0.0f, 1.0f) : 0.0f;
            const glm::vec3 d = ap - ab * t;
            gap2 = glm::dot(d, d);
            return true;
        }
    }

    uint64_t SplineHash(const SplineComponent& s) {
        uint64_t h = 1469598103934665603ull;
        h = FnvOf(h, s.Closed);
        if (!s.Points.empty()) h = Fnv(h, s.Points.data(), s.Points.size() * sizeof(glm::vec3));
        return FnvOf(h, s.Points.size());
    }

    const SplineCurve& SplineCurveOf(SplineComponent& sc) {
        const uint64_t h = SplineHash(sc);
        if (sc.Curve && sc.CurveHash == h) return *sc.Curve;
        auto c = std::make_shared<SplineCurve>();
        c->Closed = sc.Closed && sc.Points.size() >= 3;
        const auto& P = sc.Points;
        const int n = (int)P.size();
        if (n == 1) c->Samples.push_back({ P[0] });
        else if (n >= 2) {
            auto point = [&](int i) -> glm::vec3 {
                if (c->Closed) return P[((i % n) + n) % n];
                if (i < 0) return 2.0f * P[0] - P[1];               // phantom ends: the curve leaves straight
                if (i >= n) return 2.0f * P[n - 1] - P[n - 2];
                return P[i];
            };
            const int segments = c->Closed ? n : n - 1;
            for (int i = 0; i < segments; i++) {
                const glm::vec3 p0 = point(i - 1), p1 = point(i), p2 = point(i + 1), p3 = point(i + 2);
                const int steps = std::clamp((int)std::ceil(glm::length(p2 - p1) / 0.25f), 4, 64);
                for (int k = 0; k < steps; k++) c->Samples.push_back({ CatmullRom(p0, p1, p2, p3, (float)k / steps) });
            }
            c->Samples.push_back({ c->Closed ? P[0] : P[n - 1] });
        }
        Finish(*c);
        sc.Curve = c;
        sc.CurveHash = h;
        return *c;
    }

    SplineCurve SplineInWorld(const SplineCurve& local, const glm::mat4& world) {
        SplineCurve c;
        c.Closed = local.Closed;
        c.Samples.reserve(local.Samples.size());
        for (const SplineSample& s : local.Samples) c.Samples.push_back({ glm::vec3(world * glm::vec4(s.Position, 1.0f)) });
        Finish(c);
        return c;
    }

    const SplineCurve& SplineWorldCurve(Scene& scene, entt::entity e) {
        static const SplineCurve kEmpty;
        auto* sc = scene.Registry().try_get<SplineComponent>(e);
        if (!sc) return kEmpty;
        const SplineCurve& local = SplineCurveOf(*sc);
        const glm::mat4 M = scene.GetWorldMatrix(e);
        uint64_t h = sc->CurveHash ^ 0x9e3779b97f4a7c15ull;
        const float* f = &M[0][0];
        for (int i = 0; i < 16; i++) {
            uint32_t bits;
            std::memcpy(&bits, f + i, 4);
            h = (h ^ bits) * 1099511628211ull;
        }
        if (!sc->WorldCurve || sc->WorldHash != h) {
            sc->WorldCurve = std::make_shared<const SplineCurve>(SplineInWorld(local, M));
            sc->WorldHash = h;
        }
        return *sc->WorldCurve;
    }

    SplineSample SplineAt(const SplineCurve& c, float d) {
        const auto& s = c.Samples;
        if (s.empty()) return {};
        if (s.size() == 1 || c.Length <= 0.0f) return s[0];
        if (c.Closed) { d = std::fmod(d, c.Length); if (d < 0.0f) d += c.Length; }
        else d = std::clamp(d, 0.0f, c.Length);
        // the first sample past d
        auto it = std::upper_bound(s.begin(), s.end(), d, [](float v, const SplineSample& x) { return v < x.Distance; });
        if (it == s.begin()) return s.front();
        if (it == s.end()) return s.back();
        const SplineSample& b = *it;
        const SplineSample& a = *(it - 1);
        const float seg = b.Distance - a.Distance;
        const float t = seg > 1e-6f ? (d - a.Distance) / seg : 0.0f;
        SplineSample r;
        r.Position = glm::mix(a.Position, b.Position, t);
        const glm::vec3 tg = glm::mix(a.Tangent, b.Tangent, t);
        r.Tangent = glm::dot(tg, tg) > 1e-12f ? glm::normalize(tg) : a.Tangent;
        r.Distance = d;
        return r;
    }

    glm::vec3 SplineRight(const glm::vec3& tangent) {
        glm::vec3 t(tangent.x, 0.0f, tangent.z);
        if (glm::dot(t, t) < 1e-10f) return glm::vec3(-1.0f, 0.0f, 0.0f);
        t = glm::normalize(t);
        return glm::cross(t, glm::vec3(0.0f, 1.0f, 0.0f));
    }

    bool SplineClosest(const SplineCurve& c, const glm::vec3& p, SplineHit& out, bool horizontal) {
        const auto& s = c.Samples;
        if (s.empty()) return false;
        if (s.size() == 1) {
            glm::vec3 d = p - s[0].Position;
            if (horizontal) d.y = 0.0f;
            out = { 0.0f, s[0].Position, s[0].Tangent, glm::length(d), 0.0f };
            return true;
        }
        float best = 1e30f, bestT = 0.0f;
        size_t bestI = 0;
        for (size_t i = 0; i + 1 < s.size(); i++) {
            float t, g2;
            ClosestOnSegment(s[i].Position, s[i + 1].Position, p, horizontal, t, g2);
            if (g2 < best) { best = g2; bestI = i; bestT = t; }
        }
        const SplineSample& a = s[bestI];
        const SplineSample& b = s[bestI + 1];
        out.Point = glm::mix(a.Position, b.Position, bestT);
        out.Distance = glm::mix(a.Distance, b.Distance, bestT);
        const glm::vec3 tg = b.Position - a.Position;
        out.Tangent = glm::dot(tg, tg) > 1e-12f ? glm::normalize(tg) : a.Tangent;
        out.Gap = std::sqrt(best);
        glm::vec3 d = p - out.Point;
        d.y = 0.0f;
        out.Offset = glm::dot(d, SplineRight(out.Tangent));
        return true;
    }

    const char* RoadKindName(RoadKind k) { return k == RoadKind::River ? "river" : "road"; }
    bool RoadKindFromName(const std::string& n, RoadKind& out) {
        if (n == "road") out = RoadKind::Road;
        else if (n == "river") out = RoadKind::River;
        else return false;
        return true;
    }

    bool RiverAt(Scene& scene, entt::entity e, const glm::vec3& p, float above, bool anyHeight,
                 float& surfaceY, float& bottomY, glm::vec3& current, float& area) {
        auto& reg = scene.Registry();
        const auto* road = reg.try_get<RoadComponent>(e);
        auto* sc = reg.try_get<SplineComponent>(e);
        if (!road || road->Kind != RoadKind::River || !sc) return false;
        const SplineCurve& c = SplineWorldCurve(scene, e);
        if (c.Samples.size() < 2) return false;
        const float half = road->Width * 0.5f;
        if (p.x < c.Min.x - half || p.x > c.Max.x + half || p.z < c.Min.z - half || p.z > c.Max.z + half) return false;
        SplineHit h;
        if (!SplineClosest(c, p, h, true) || std::abs(h.Offset) > half || h.Gap > half + 1e-3f) return false;
        surfaceY = h.Point.y;
        bottomY = surfaceY - road->Depth;
        if (!anyHeight && (p.y > surfaceY + above || p.y < bottomY)) return false;
        glm::vec3 t(h.Tangent.x, 0.0f, h.Tangent.z);
        t = glm::dot(t, t) > 1e-10f ? glm::normalize(t) : glm::vec3(0.0f);
        current = t * road->Flow;
        area = c.Length * road->Width;
        return true;
    }

    int CarveTerrain(Scene& scene, entt::entity roadE, entt::entity only) {
        auto& reg = scene.Registry();
        const auto* road = reg.try_get<RoadComponent>(roadE);
        if (!road || !reg.all_of<SplineComponent>(roadE)) return 0;
        const SplineCurve& c = SplineWorldCurve(scene, roadE);
        if (c.Samples.size() < 2) return 0;
        const bool river = road->Kind == RoadKind::River;
        const float half = road->Width * 0.5f;
        const float shoulder = river ? 0.0f : 0.3f;            // a road's ground is flat a little past its edge
        const float bank = 0.25f;                               // a river's banks stand this much over its surface
        const float falloff = std::max(road->Falloff, 0.0f);
        const float reach = half + shoulder + falloff;
        int changed = 0;
        for (auto [te, t] : reg.view<TerrainComponent>().each()) {
            if (only != entt::null && te != only) continue;
            if (!t.Data) continue;
            const glm::mat4 M = scene.GetWorldMatrix(te);
            const glm::mat4 inv = glm::inverse(M);
            const int res = (int)t.Data->Resolution();
            // the terrain's samples under the curve's bounds (the bounds' corners into its space)
            glm::vec2 lo(1e30f), hi(-1e30f);
            for (int k = 0; k < 4; k++) {
                const glm::vec3 w((k & 1) ? c.Max.x + reach : c.Min.x - reach, c.Min.y, (k & 2) ? c.Max.z + reach : c.Min.z - reach);
                const glm::vec3 l = glm::vec3(inv * glm::vec4(w, 1.0f));
                lo = glm::min(lo, glm::vec2(l.x, l.z)); hi = glm::max(hi, glm::vec2(l.x, l.z));
            }
            auto toGrid = [&](float v, float size) { return (v / size + 0.5f) * (float)(res - 1); };
            const int x0 = std::max(0, (int)std::floor(toGrid(lo.x, t.Size.x))), x1 = std::min(res - 1, (int)std::ceil(toGrid(hi.x, t.Size.x)));
            const int z0 = std::max(0, (int)std::floor(toGrid(lo.y, t.Size.y))), z1 = std::min(res - 1, (int)std::ceil(toGrid(hi.y, t.Size.y)));
            if (x1 < x0 || z1 < z0) continue;
            TerrainData* data = nullptr;
            for (int z = z0; z <= z1; z++) {
                for (int x = x0; x <= x1; x++) {
                    const float lx = ((float)x / (res - 1) - 0.5f) * t.Size.x;
                    const float lz = ((float)z / (res - 1) - 0.5f) * t.Size.y;
                    const float lh = t.Data->At(x, z);
                    const glm::vec3 w = glm::vec3(M * glm::vec4(lx, lh, lz, 1.0f));
                    SplineHit h;
                    if (!SplineClosest(c, w, h, true) || h.Gap > reach) continue;
                    const float d = h.Gap;
                    float target, weight;
                    if (river) {
                        // a bowl from Depth under the surface in the middle to `bank` over it at the edge
                        const float r = std::min(d / std::max(half, 1e-3f), 1.0f);
                        target = h.Point.y + bank - (road->Depth + bank) * (1.0f - r * r);
                        weight = d <= half ? 1.0f : 1.0f - glm::smoothstep(0.0f, std::max(falloff, 1e-3f), d - half);
                    }
                    else {
                        target = h.Point.y;
                        weight = d <= half + shoulder ? 1.0f : 1.0f - glm::smoothstep(0.0f, std::max(falloff, 1e-3f), d - half - shoulder);
                    }
                    if (weight <= 0.0f) continue;
                    const float wy = glm::mix(w.y, target, weight);
                    const float ny = glm::vec3(inv * glm::vec4(w.x, wy, w.z, 1.0f)).y;
                    if (std::abs(ny - lh) < 1e-4f) continue;
                    if (!data) {
                        if (t.Data.use_count() > 1) t.Data = std::make_shared<TerrainData>(*t.Data);
                        data = t.Data.get();
                    }
                    data->Set(x, z, ny);
                    changed++;
                }
            }
        }
        return changed;
    }

    // Each road / river's strip, made again when its curve, settings, placement or (conforming) the ground changes
    void Scene::UpdateRoads() {
        auto view = m_Registry.view<RoadComponent, SplineComponent>();
        if (view.begin() == view.end()) return;
        uint64_t terrains = 0;
        bool terrainsKnown = false;
        for (auto [e, road, sc] : view.each()) {
            const glm::mat4 M = GetWorldMatrix(e);
            const bool conform = road.Kind == RoadKind::Road && road.Conform;
            if (conform && !terrainsKnown) { terrains = TerrainsHash(*this); terrainsKnown = true; }
            uint64_t h = SplineHash(sc);
            h = FnvOf(h, road.Kind); h = FnvOf(h, road.Width); h = FnvOf(h, road.Lift); h = FnvOf(h, road.Conform);
            h = FnvOf(h, road.Step); h = FnvOf(h, road.UVLength); h = FnvOf(h, M);
            if (conform) h = FnvOf(h, terrains);
            auto* mr = m_Registry.try_get<MeshRendererComponent>(e);
            if (road.Built && road.BuiltHash == h) {
                if (mr && mr->Geometry != road.Built) mr->Geometry = road.Built;
                continue;
            }
            road.BuiltHash = h;
            const SplineCurve c = SplineInWorld(SplineCurveOf(sc), M);
            road.Built.reset();
            road.Triangles = 0;
            if (c.Samples.size() < 2 || c.Length < 1e-3f || road.Width <= 0.0f) { if (mr) mr->Geometry.reset(); continue; }
            const glm::mat4 inv = glm::inverse(M);
            const bool river = road.Kind == RoadKind::River;
            const float step = std::clamp(road.Step, 0.25f, 10.0f);
            const int rows = std::max(1, (int)std::ceil(c.Length / step));
            const int cols = river || conform ? std::max(2, (int)std::ceil(road.Width / std::min(step, 1.0f))) : 1;
            const float uvLen = std::max(road.UVLength, 0.01f);
            std::vector<Vertex> verts;
            std::vector<uint32_t> idx;
            verts.reserve((size_t)(rows + 1) * (cols + 1));
            for (int i = 0; i <= rows; i++) {
                const float d = c.Length * (float)i / rows;
                const SplineSample s = SplineAt(c, c.Closed && i == rows ? 0.0f : d);
                const glm::vec3 right = SplineRight(s.Tangent);
                for (int j = 0; j <= cols; j++) {
                    const float a = (float)j / cols - 0.5f;
                    glm::vec3 p = s.Position + right * (a * road.Width);
                    if (river) {}
                    else if (conform) {
                        float y;
                        p.y = (TerrainSurfaceAt(*this, p.x, p.z, y) ? y : s.Position.y) + road.Lift;
                    }
                    else p.y += road.Lift;
                    Vertex v;
                    v.Position = glm::vec3(inv * glm::vec4(p, 1.0f));
                    v.Normal = glm::vec3(0.0f);
                    v.TexCoord = river ? glm::vec2(a * road.Width / uvLen, d / uvLen) : glm::vec2((float)j / cols, d / uvLen);
                    verts.push_back(v);
                }
            }
            for (int i = 0; i < rows; i++)
                for (int j = 0; j < cols; j++) {
                    const uint32_t A = i * (cols + 1) + j, B = A + 1, C = A + (cols + 1), D = C + 1;
                    idx.insert(idx.end(), { A, B, C, B, D, C });
                }
            // smooth normals from the faces (entity space), pointing up
            for (size_t k = 0; k + 2 < idx.size(); k += 3) {
                Vertex& a = verts[idx[k]]; Vertex& b = verts[idx[k + 1]]; Vertex& cc = verts[idx[k + 2]];
                glm::vec3 n = glm::cross(b.Position - a.Position, cc.Position - a.Position);
                a.Normal += n; b.Normal += n; cc.Normal += n;
            }
            const glm::vec3 up = glm::normalize(glm::vec3(glm::transpose(M) * glm::vec4(0.0f, 1.0f, 0.0f, 0.0f)));
            for (Vertex& v : verts) {
                if (glm::dot(v.Normal, up) < 0.0f) v.Normal = -v.Normal;
                v.Normal = glm::dot(v.Normal, v.Normal) > 1e-12f ? glm::normalize(v.Normal) : up;
            }
            road.Built = std::make_shared<Mesh>(verts, idx);
            road.Triangles = (uint32_t)(idx.size() / 3);
            if (mr) mr->Geometry = road.Built;
        }
    }

} // namespace Engine
