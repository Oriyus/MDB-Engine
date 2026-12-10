#include "Scene/Fracture.h"
#include "Renderer/Material.h"
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/norm.hpp>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>
#include <unordered_map>

namespace Engine {

    namespace {

        struct Tri { Vertex V[3]; uint32_t Part = 0; };
        struct Seg { glm::vec3 A, B; };

        bool Less(const glm::vec3& a, const glm::vec3& b) {
            if (a.x != b.x) return a.x < b.x;
            if (a.y != b.y) return a.y < b.y;
            return a.z < b.z;
        }

        Vertex Lerp(const Vertex& a, const Vertex& b, float t) {
            Vertex v = a;
            v.Position = glm::mix(a.Position, b.Position, t);
            const glm::vec3 n = glm::mix(a.Normal, b.Normal, t);
            const float l = glm::length(n);
            v.Normal = l > 1e-8f ? n / l : a.Normal;
            v.TexCoord = glm::mix(a.TexCoord, b.TexCoord, t);
            v.Wind = 0;
            return v;
        }

        // Where the plane crosses the edge u-w (sides su, sw). Worked out from the lower endpoint, so the two triangles
        // sharing an edge get the very same point (their cut edges then join into loops exactly)
        Vertex Cross(const Vertex& u, const Vertex& w, float su, float sw) {
            if (Less(w.Position, u.Position)) return Lerp(w, u, std::clamp(sw / (sw - su), 0.0f, 1.0f));
            return Lerp(u, w, std::clamp(su / (su - sw), 0.0f, 1.0f));
        }

        // Keep the side dot(n, p) - d <= eps. Each cut triangle adds its cut edge to segs, from where the edges walked
        // in the triangle's order come back in to where they leave: round a closed piece these run counter-clockwise
        // about n (seen from outside the cap)
        void Clip(const std::vector<Tri>& in, const glm::vec3& n, float d, float eps, std::vector<Tri>& out, std::vector<Seg>& segs) {
            out.clear();
            for (const Tri& t : in) {
                float s[3];
                int inside = 0;
                for (int i = 0; i < 3; i++) {
                    s[i] = glm::dot(n, t.V[i].Position) - d;
                    if (s[i] <= eps) inside++;
                }
                if (inside == 3) { out.push_back(t); continue; }
                if (inside == 0) continue;
                Vertex poly[4];
                int np = 0;
                glm::vec3 entry{ 0.0f }, exit{ 0.0f };
                bool hasEntry = false, hasExit = false;
                for (int i = 0; i < 3; i++) {
                    const int j = (i + 1) % 3;
                    const bool ui = s[i] <= eps, wi = s[j] <= eps;
                    if (ui) poly[np++] = t.V[i];
                    if (ui != wi) {
                        const Vertex x = Cross(t.V[i], t.V[j], s[i], s[j]);
                        poly[np++] = x;
                        if (ui) { exit = x.Position; hasExit = true; }
                        else { entry = x.Position; hasEntry = true; }
                    }
                }
                for (int k = 1; k + 1 < np; k++) {
                    Tri o;
                    o.V[0] = poly[0]; o.V[1] = poly[k]; o.V[2] = poly[k + 1];
                    o.Part = t.Part;
                    out.push_back(o);
                }
                if (hasEntry && hasExit && glm::distance2(entry, exit) > eps * eps) segs.push_back({ entry, exit });
            }
        }

        uint64_t KeyOf(const glm::vec3& p, float q) {
            const glm::ivec3 c = glm::ivec3(glm::round(p / q));
            return (uint64_t(uint32_t(c.x) & 0x1FFFFF) << 42) | (uint64_t(uint32_t(c.y) & 0x1FFFFF) << 21) | uint64_t(uint32_t(c.z) & 0x1FFFFF);
        }

        float Cross2(const glm::vec2& a, const glm::vec2& b) { return a.x * b.y - a.y * b.x; }

        bool InTriangle(const glm::vec2& p, const glm::vec2& a, const glm::vec2& b, const glm::vec2& c) {
            return Cross2(b - a, p - a) > 0.0f && Cross2(c - b, p - b) > 0.0f && Cross2(a - c, p - c) > 0.0f;
        }

        // Join the cut edges into loops and fill each (ear clipping in the plane): the cap of one cut. Loops running the
        // other way round are holes (a cut through a ring): left unfilled. closed = false when a loop doesn't close.
        void Cap(const std::vector<Seg>& segs, const glm::vec3& n, float q, uint32_t part, float uvScale, std::vector<Tri>& out, bool& closed) {
            if (segs.empty()) return;
            std::unordered_multimap<uint64_t, size_t> byStart;
            for (size_t i = 0; i < segs.size(); i++) byStart.emplace(KeyOf(segs[i].A, q), i);
            std::vector<char> used(segs.size(), 0);
            const glm::vec3 helper = std::abs(n.x) < 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
            const glm::vec3 u = glm::normalize(glm::cross(helper, n));
            const glm::vec3 w = glm::cross(n, u);

            for (size_t first = 0; first < segs.size(); first++) {
                if (used[first]) continue;
                std::vector<glm::vec3> pts;
                const uint64_t startKey = KeyOf(segs[first].A, q);
                size_t cur = first;
                bool ok = false;
                while (pts.size() <= segs.size()) {
                    used[cur] = 1;
                    pts.push_back(segs[cur].A);
                    const uint64_t k = KeyOf(segs[cur].B, q);
                    if (k == startKey) { ok = true; break; }
                    size_t next = SIZE_MAX;
                    auto range = byStart.equal_range(k);
                    for (auto it = range.first; it != range.second; ++it) if (!used[it->second]) { next = it->second; break; }
                    if (next == SIZE_MAX) break;
                    cur = next;
                }
                if (!ok) { closed = false; continue; }

                // In the plane; drop repeated and straight-through points
                std::vector<glm::vec3> p3;
                std::vector<glm::vec2> p2;
                for (const glm::vec3& p : pts) {
                    const glm::vec2 v(glm::dot(p, u), glm::dot(p, w));
                    if (!p2.empty() && glm::distance2(p2.back(), v) <= q * q) continue;
                    p2.push_back(v);
                    p3.push_back(p);
                }
                if (p2.size() > 1 && glm::distance2(p2.front(), p2.back()) <= q * q) { p2.pop_back(); p3.pop_back(); }
                if (p2.size() < 3) continue;
                double area = 0.0;
                for (size_t i = 0; i < p2.size(); i++) area += Cross2(p2[i], p2[(i + 1) % p2.size()]);
                if (area <= 0.0) continue;           // a hole (or nothing)

                auto emit = [&](int a, int b, int c) {
                    Tri t;
                    const int ids[3] = { a, b, c };
                    for (int k = 0; k < 3; k++) {
                        Vertex& v = t.V[k];
                        v.Position = p3[ids[k]];
                        v.Normal = n;
                        v.TexCoord = p2[ids[k]] * uvScale;
                        v.Color = 0xFFFFFFFFu;
                        v.Wind = 0;
                    }
                    t.Part = part;
                    out.push_back(t);
                };
                std::vector<int> idx(p2.size());
                std::iota(idx.begin(), idx.end(), 0);
                const float tiny = q * q * 1e-3f;
                int guard = 0;
                while (idx.size() > 3 && guard++ < 100000) {
                    bool cut = false;
                    const size_t m = idx.size();
                    for (size_t i = 0; i < m; i++) {
                        const int a = idx[(i + m - 1) % m], b = idx[i], c = idx[(i + 1) % m];
                        const float cr = Cross2(p2[b] - p2[a], p2[c] - p2[b]);
                        if (std::abs(cr) <= tiny) { idx.erase(idx.begin() + i); cut = true; break; }   // straight through
                        if (cr < 0.0f) continue;                                                       // reflex
                        bool empty = true;
                        for (int o : idx) {
                            if (o == a || o == b || o == c) continue;
                            if (InTriangle(p2[o], p2[a], p2[b], p2[c])) { empty = false; break; }
                        }
                        if (!empty) continue;
                        emit(a, b, c);
                        idx.erase(idx.begin() + i);
                        cut = true;
                        break;
                    }
                    if (!cut) break;                         // no ear (a self-touching loop): fan what is left
                }
                for (size_t k = 1; k + 1 < idx.size(); k++) emit(idx[0], idx[k], idx[k + 1]);
            }
        }

        // Inside a closed mesh: an odd number of crossings along a ray (tilted off the axes, so it misses edges)
        bool Inside(const FractureSource& src, const glm::vec3& p) {
            const glm::vec3 dir = glm::normalize(glm::vec3(1.0f, 0.0137f, 0.0071f));
            int hits = 0;
            for (size_t i = 0; i + 2 < src.Indices.size(); i += 3) {
                const glm::vec3 a = src.Vertices[src.Indices[i]].Position;
                const glm::vec3 b = src.Vertices[src.Indices[i + 1]].Position;
                const glm::vec3 c = src.Vertices[src.Indices[i + 2]].Position;
                const glm::vec3 e1 = b - a, e2 = c - a;
                const glm::vec3 h = glm::cross(dir, e2);
                const float det = glm::dot(e1, h);
                if (std::abs(det) < 1e-12f) continue;
                const float f = 1.0f / det;
                const glm::vec3 s = p - a;
                const float uu = f * glm::dot(s, h);
                if (uu < 0.0f || uu > 1.0f) continue;
                const glm::vec3 qq = glm::cross(s, e1);
                const float vv = f * glm::dot(dir, qq);
                if (vv < 0.0f || uu + vv > 1.0f) continue;
                if (f * glm::dot(e2, qq) > 0.0f) hits++;
            }
            return (hits & 1) != 0;
        }

    } // namespace

    std::vector<FracturePiece> FractureGeometry(const FractureSource& src, const FractureOptions& opt) {
        std::vector<FracturePiece> pieces;
        if (src.Vertices.empty() || src.Indices.size() < 3) return pieces;

        glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
        for (const Vertex& v : src.Vertices) { mn = glm::min(mn, v.Position); mx = glm::max(mx, v.Position); }
        const float size = std::max(glm::length(mx - mn), 1e-6f);
        const float eps = size * 1e-6f;
        const float q = size * 1e-6f;

        // The seeds: inside the mesh (when it is closed), spread over its box, pulled towards the focus
        const int count = std::clamp(opt.Pieces, 1, 64);
        std::mt19937 rng(opt.Seed * 2654435761u + 0x9E3779B9u);
        std::uniform_real_distribution<float> uni(0.0f, 1.0f);
        const glm::vec3 focus = glm::clamp(opt.Focus, mn, mx);
        const float conc = std::clamp(opt.Concentrate, 0.0f, 1.0f);
        bool parity = true;
        int outsideRun = 0;
        std::vector<glm::vec3> seeds;
        for (int i = 0; i < count; i++) {
            glm::vec3 p(0.0f);
            for (int attempt = 0; attempt < 30; attempt++) {
                p = mn + (mx - mn) * glm::vec3(uni(rng), uni(rng), uni(rng));
                const float r = uni(rng);
                if (conc > 0.0f) p = focus + (p - focus) * glm::mix(1.0f, r * r, conc);
                if (!parity) break;
                if (Inside(src, p)) { outsideRun = 0; break; }
                if (++outsideRun >= 24) { parity = false; break; }   // nothing is ever inside: an open mesh
            }
            seeds.push_back(p);
        }

        // The source as triangles
        std::vector<Tri> whole;
        // Weld positions closer than 1e-5 of the size into one (copies along UV seams: a sphere's seam computed with
        // sin / cos of 0 and 2 pi lands a hair apart, so the cut edges on either side wouldn't meet)
        std::vector<glm::vec3> welded(src.Vertices.size());
        {
            const float cell = size * 1e-5f;
            std::unordered_map<uint64_t, std::vector<uint32_t>> grid;
            for (size_t i = 0; i < src.Vertices.size(); i++) {
                const glm::vec3 p = src.Vertices[i].Position;
                const glm::ivec3 c = glm::ivec3(glm::floor(p / cell));
                bool found = false;
                for (int dz = -1; dz <= 1 && !found; dz++)
                    for (int dy = -1; dy <= 1 && !found; dy++)
                        for (int dx = -1; dx <= 1 && !found; dx++) {
                            auto it = grid.find(KeyOf(glm::vec3(c + glm::ivec3(dx, dy, dz)), 1.0f));
                            if (it == grid.end()) continue;
                            for (uint32_t j : it->second)
                                if (glm::distance2(welded[j], p) <= cell * cell) { welded[i] = welded[j]; found = true; break; }
                        }
                if (!found) {
                    welded[i] = p;
                    grid[KeyOf(glm::vec3(c), 1.0f)].push_back((uint32_t)i);
                }
            }
        }
        whole.reserve(src.Indices.size() / 3);
        for (size_t i = 0; i + 2 < src.Indices.size(); i += 3) {
            Tri t;
            for (int k = 0; k < 3; k++) {
                t.V[k] = src.Vertices[src.Indices[i + k]];
                t.V[k].Position = welded[src.Indices[i + k]];
            }
            t.Part = i / 3 < src.PartOf.size() ? src.PartOf[i / 3] : 0;
            whole.push_back(t);
        }

        const uint32_t inner = src.Parts;
        std::vector<Tri> cur, next;
        std::vector<Seg> segs;
        double total = 0.0;
        for (int i = 0; i < count; i++) {
            // the other seeds, nearest first (their planes cut the most away)
            std::vector<int> order;
            for (int j = 0; j < count; j++) if (j != i && glm::distance2(seeds[i], seeds[j]) > eps * eps) order.push_back(j);
            std::sort(order.begin(), order.end(), [&](int a, int b) { return glm::distance2(seeds[i], seeds[a]) < glm::distance2(seeds[i], seeds[b]); });
            cur = whole;
            bool closed = true;
            for (int j : order) {
                const glm::vec3 n = glm::normalize(seeds[j] - seeds[i]);
                float d = glm::dot(n, 0.5f * (seeds[i] + seeds[j]));
                // A vertex (almost) on the plane would make cut edges that don't meet (a crossing a hair from the
                // vertex on one side, none on the other): move the plane off every vertex by a hair (neighbouring
                // cells may then meet with a gap or overlap of 1/10000 of the size at most)
                float smax = -FLT_MAX, smin = FLT_MAX;
                for (int attempt = 0; attempt < 8; attempt++) {
                    float nearest = FLT_MAX;
                    smax = -FLT_MAX; smin = FLT_MAX;
                    for (const Tri& t : cur)
                        for (const Vertex& v : t.V) {
                            const float s = glm::dot(n, v.Position) - d;
                            smax = std::max(smax, s); smin = std::min(smin, s);
                            nearest = std::min(nearest, std::abs(s));
                        }
                    if (nearest > 4.0f * eps) break;
                    d += size * 1.3e-5f * (float)(attempt + 1) * ((attempt & 1) ? -1.0f : 1.0f);
                }
                if (smax <= 0.0f) continue;          // the plane misses it
                if (smin > 0.0f) { cur.clear(); break; }
                segs.clear();
                Clip(cur, n, d, 0.0f, next, segs);
                Cap(segs, n, q, inner, opt.InnerUVScale, next, closed);
                cur.swap(next);
                if (cur.empty()) break;
            }
            if (cur.empty()) continue;

            FracturePiece piece;
            piece.Closed = closed;
            glm::vec3 bmn(FLT_MAX), bmx(-FLT_MAX);
            double vol = 0.0;
            glm::dvec3 acc(0.0);
            for (const Tri& t : cur) {
                for (const Vertex& v : t.V) { bmn = glm::min(bmn, v.Position); bmx = glm::max(bmx, v.Position); }
                const glm::dvec3 a(t.V[0].Position), b(t.V[1].Position), c(t.V[2].Position);
                const double v6 = glm::dot(a, glm::cross(b, c)) / 6.0;
                vol += v6;
                acc += v6 * (a + b + c) / 4.0;
            }
            const glm::vec3 boxSize = bmx - bmn;
            if (closed && vol > 1e-12) {
                piece.Volume = (float)vol;
                piece.Center = glm::vec3(acc / vol);
            }
            else {
                piece.Volume = std::max(boxSize.x, 1e-4f * size) * std::max(boxSize.y, 1e-4f * size) * std::max(boxSize.z, 1e-4f * size);
                piece.Center = 0.5f * (bmn + bmx);
            }
            piece.Min = bmn - piece.Center;
            piece.Max = bmx - piece.Center;
            piece.PartIndices.resize(inner + 1);
            piece.Vertices.reserve(cur.size() * 3);
            for (const Tri& t : cur) {
                auto& list = piece.PartIndices[std::min(t.Part, inner)];
                for (const Vertex& v : t.V) {
                    Vertex o = v;
                    o.Position -= piece.Center;
                    list.push_back((uint32_t)piece.Vertices.size());
                    piece.Vertices.push_back(o);
                }
            }
            total += piece.Volume;
            pieces.push_back(std::move(piece));
        }

        // slivers go
        if (total > 0.0 && opt.MinShare > 0.0f)
            pieces.erase(std::remove_if(pieces.begin(), pieces.end(), [&](const FracturePiece& p) { return p.Volume < total * opt.MinShare; }), pieces.end());
        return pieces;
    }

    std::shared_ptr<Mesh> MakePieceMesh(const FracturePiece& piece, const std::vector<Material>* materials) {
        std::vector<uint32_t> indices;
        std::vector<Mesh::Part> parts;
        for (const auto& list : piece.PartIndices) {
            parts.push_back({ (uint32_t)indices.size(), (uint32_t)list.size() });
            indices.insert(indices.end(), list.begin(), list.end());
        }
        auto mesh = std::make_shared<Mesh>(piece.Vertices, indices);
        std::shared_ptr<const std::vector<Material>> mats;
        if (materials) mats = std::make_shared<const std::vector<Material>>(*materials);
        mesh->SetParts(std::move(parts), std::move(mats));
        return mesh;
    }

} // namespace Engine
