#include "Scene/Cloth.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace Engine {

    uint64_t ClothShapeHash(const ClothComponent& c) {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](const void* p, size_t n) {
            const uint8_t* b = (const uint8_t*)p;
            for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
        };
        mix(&c.Shape, sizeof(c.Shape)); mix(&c.Size, sizeof(c.Size)); mix(&c.Segments, sizeof(c.Segments)); mix(&c.Pin, sizeof(c.Pin));
        return h;
    }

    void ClothNormals(std::vector<Vertex>& v, const std::vector<uint32_t>& idx) {
        for (auto& x : v) x.Normal = glm::vec3(0.0f);
        for (size_t i = 0; i + 2 < idx.size(); i += 3) {
            const glm::vec3 n = glm::cross(v[idx[i + 1]].Position - v[idx[i]].Position, v[idx[i + 2]].Position - v[idx[i]].Position);
            v[idx[i]].Normal += n; v[idx[i + 1]].Normal += n; v[idx[i + 2]].Normal += n;
        }
        for (auto& x : v) {
            const float l = glm::length(x.Normal);
            x.Normal = l > 1e-12f ? x.Normal / l : glm::vec3(0.0f, 0.0f, 1.0f);
        }
    }

    void BuildClothRest(const ClothComponent& c, ClothRest& out) {
        out = {};
        const uint32_t n = std::clamp(c.Segments, 2u, 64u);
        if (c.Shape == ClothShape::Cloth) {
            const float w = std::max(c.Size.x, 0.01f), h = std::max(c.Size.y, 0.01f);
            for (uint32_t y = 0; y <= n; y++)
                for (uint32_t x = 0; x <= n; x++) {
                    Vertex v;
                    const float u = (float)x / n, t = (float)y / n;
                    v.Position = glm::vec3((u - 0.5f) * w, -t * h, 0.0f);
                    v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                    v.TexCoord = glm::vec2(u, t);
                    out.Vertices.push_back(v);
                    bool pin = false;
                    switch (c.Pin) {
                    case ClothPin::Top: pin = y == 0; break;
                    case ClothPin::TopCorners: pin = y == 0 && (x == 0 || x == n); break;
                    case ClothPin::Corners: pin = (y == 0 || y == n) && (x == 0 || x == n); break;
                    case ClothPin::Left: pin = x == 0; break;
                    default: break;
                    }
                    out.Pinned.push_back(pin ? 1 : 0);
                }
            for (uint32_t y = 0; y < n; y++)
                for (uint32_t x = 0; x < n; x++) {
                    const uint32_t a = y * (n + 1) + x, b = a + 1, d = a + n + 1, e = d + 1;
                    // alternate the diagonal so the sheet folds the same both ways; counter-clockwise seen from +Z
                    if ((x + y) % 2 == 0) out.Indices.insert(out.Indices.end(), { a, d, e, a, e, b });
                    else                  out.Indices.insert(out.Indices.end(), { a, d, b, b, d, e });
                }
            return;
        }
        // Ball: an octahedron split into triangles (about n around the middle), pushed out onto the sphere
        const float r = std::max(c.Size.x, 0.02f) * 0.5f;
        const uint32_t k = std::max(1u, n / 4);
        std::map<std::tuple<int, int, int>, uint32_t> welded;     // the same point on two faces is one vertex
        auto vertex = [&](glm::vec3 p) -> uint32_t {
            p = glm::normalize(p);
            const auto key = std::make_tuple((int)std::lround(p.x * 1e5f), (int)std::lround(p.y * 1e5f), (int)std::lround(p.z * 1e5f));
            auto it = welded.find(key);
            if (it != welded.end()) return it->second;
            Vertex v;
            v.Position = p * r;
            v.Normal = p;
            v.TexCoord = glm::vec2(0.5f + std::atan2(p.z, p.x) / 6.2831853f, std::acos(std::clamp(p.y, -1.0f, 1.0f)) / 3.1415927f);
            out.Vertices.push_back(v);
            out.Pinned.push_back(0);
            welded[key] = (uint32_t)out.Vertices.size() - 1;
            return (uint32_t)out.Vertices.size() - 1;
        };
        const glm::vec3 axes[6] = { { 1, 0, 0 }, { 0, 1, 0 }, { -1, 0, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
        const int faces[8][3] = { { 0, 1, 4 }, { 1, 2, 4 }, { 2, 3, 4 }, { 3, 0, 4 }, { 1, 0, 5 }, { 2, 1, 5 }, { 3, 2, 5 }, { 0, 3, 5 } };
        for (const auto& f : faces) {
            const glm::vec3 A = axes[f[0]], B = axes[f[1]], C = axes[f[2]];
            std::vector<std::vector<uint32_t>> rows(k + 1);
            for (uint32_t i = 0; i <= k; i++)
                for (uint32_t j = 0; j <= k - i; j++)
                    rows[i].push_back(vertex(A + (B - A) * ((float)j / k) + (C - A) * ((float)i / k)));
            for (uint32_t i = 0; i < k; i++)
                for (uint32_t j = 0; j < k - i; j++) {
                    // keep the winding outward-facing (counter-clockwise from outside)
                    auto tri = [&](uint32_t a, uint32_t b, uint32_t d) {
                        const glm::vec3 pa = out.Vertices[a].Position, pb = out.Vertices[b].Position, pd = out.Vertices[d].Position;
                        if (glm::dot(glm::cross(pb - pa, pd - pa), pa + pb + pd) < 0.0f) std::swap(b, d);
                        out.Indices.insert(out.Indices.end(), { a, b, d });
                    };
                    tri(rows[i][j], rows[i][j + 1], rows[i + 1][j]);
                    if (j + 1 < k - i) tri(rows[i][j + 1], rows[i + 1][j + 1], rows[i + 1][j]);
                }
        }
    }

    const char* ClothShapeName(ClothShape s) { return s == ClothShape::Ball ? "ball" : "cloth"; }
    const char* ClothPinName(ClothPin p) {
        switch (p) {
        case ClothPin::Top: return "top";
        case ClothPin::TopCorners: return "top_corners";
        case ClothPin::Corners: return "corners";
        case ClothPin::Left: return "left";
        default: return "none";
        }
    }
    bool ClothShapeFromName(const std::string& n, ClothShape& out) {
        if (n == "cloth") out = ClothShape::Cloth;
        else if (n == "ball") out = ClothShape::Ball;
        else return false;
        return true;
    }
    bool ClothPinFromName(const std::string& n, ClothPin& out) {
        for (ClothPin p : { ClothPin::None, ClothPin::Top, ClothPin::TopCorners, ClothPin::Corners, ClothPin::Left })
            if (n == ClothPinName(p)) { out = p; return true; }
        return false;
    }

} // namespace Engine

#include "Scene/Scene.h"
namespace Engine {
    // Outside the simulation a cloth's Mesh Renderer draws its rest shape (made again when the shape settings change)
    void Scene::UpdateCloths() {
        for (auto [e, c] : m_Registry.view<ClothComponent>().each()) {
            auto* mr = m_Registry.try_get<MeshRendererComponent>(e);
            if (c.Active) continue;                   // physics has its live mesh in there
            const uint64_t h = ClothShapeHash(c);
            if (!c.RestMesh || c.RestHash != h) {
                ClothRest rest;
                BuildClothRest(c, rest);
                c.RestMesh = std::make_shared<Mesh>(rest.Vertices, rest.Indices);
                c.RestHash = h;
            }
            if (mr && mr->Geometry != c.RestMesh) mr->Geometry = c.RestMesh;
        }
    }
}
