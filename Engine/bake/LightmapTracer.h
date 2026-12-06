#pragma once
// The CPU side of baking lightmaps (Renderer/LightmapBake.cpp gathers the scene, this traces it). Plain math on glm,
// no engine types, compiled optimised even in Debug (Engine/bake/CMakeLists.txt): the editor usually runs in Debug,
// and a bake is millions of rays.
#include <glm/glm.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

namespace Engine::Bake {

    // A triangle of the static world, in world space. Albedo / emission: linear; lit.frag's conventions (a lit point
    // sends albedo x (light x N.L) back, so a texel's value is the mean radiance arriving: E / pi).
    struct Triangle {
        glm::vec3 P0, P1, P2;
        glm::vec3 Albedo{ 0.5f };
        glm::vec3 Emission{ 0.0f };
        bool DoubleSided = false;
    };

    // A light the bounces see (direct light on the texels themselves stays real-time). Sun: Dir = the way it travels;
    // point / spot: Pos, Color x intensity, Range (PointLightFalloff), a spot's Dir + cone cosines (CosOuter -2 = none).
    struct Light {
        bool Sun = false;
        glm::vec3 Pos{ 0.0f }, Dir{ 0.0f, -1.0f, 0.0f }, Color{ 0.0f };
        float Range = 0.0f, CosOuter = -2.0f, CosInner = -1.0f;
    };

    // The sky: radiance from a direction, from a cube read back from the environment (6 faces of Size x Size RGB in GL
    // face order), turned by Rotation radians about Y (lit.frag's EnvDir), x Scale (ambient intensity). Empty = Uniform.
    struct Sky {
        std::vector<float> Faces;
        int Size = 0;
        float Rotation = 0.0f, Scale = 1.0f;
        glm::vec3 Uniform{ 0.0f };
        glm::vec3 At(const glm::vec3& d) const;
    };

    struct Scene {
        std::vector<Triangle> Triangles;
        std::vector<Light> Lights;
        Sky SkyLight;
    };

    // A texel to light: a point on a surface and its normal (world). Valid false: inside geometry (most of its rays hit
    // back faces): its value comes from its neighbours (Dilate).
    struct Texel { glm::vec3 Pos, Normal; };

    struct Options {
        int Samples = 128;        // rays per texel
        int Bounces = 2;          // surfaces a ray may bounce off (1 = the light that reaches a texel straight from a lit surface)
    };

    // The bounding-volume hierarchy over the triangles (binned SAH, up to 4 triangles a leaf)
    class World {
    public:
        explicit World(Scene scene);
        // Closest hit along d (normalised) up to tMax: triangle index (-1 none), t, and whether its back faced the ray
        int Intersect(const glm::vec3& o, const glm::vec3& d, float tMax, float& t, bool& back) const;
        bool Occluded(const glm::vec3& o, const glm::vec3& d, float tMax) const;
        const Scene& Data() const { return m_Scene; }
        size_t NodeCount() const { return m_Nodes.size(); }
    private:
        struct Node { glm::vec3 Min, Max; uint32_t Left = 0, Count = 0; };   // Count > 0: a leaf of Count triangles from Left
        Scene m_Scene;
        std::vector<Node> m_Nodes;
        std::vector<uint32_t> m_Order;
        std::vector<glm::vec3> m_E1, m_E2;
        void Build();
    };

    // Each texel's light: the mean radiance arriving over its hemisphere (sky through gaps, light bounced off lit surfaces,
    // emissive surfaces), rgb; valid[i] = 0 when most rays hit back faces (inside geometry). Runs on worker threads;
    // `done` counts finished texels, `cancel` stops it early.
    void TraceTexels(const World& world, const std::vector<Texel>& texels, const Options& opt,
                     std::vector<glm::vec3>& out, std::vector<uint8_t>& valid,
                     std::atomic<size_t>* done = nullptr, const std::atomic<bool>* cancel = nullptr);

    // The UV triangles of one object in its square of a page (texel coordinates), with the world positions / normals at their
    // corners: every texel whose centre is inside (or, for thin triangles, nearest) gets a Texel and its place (x, y).
    struct UvTriangle { glm::vec2 Uv[3]; glm::vec3 Pos[3], Normal[3]; };
    void RasterizeTexels(const std::vector<UvTriangle>& tris, int x0, int y0, int w, int h, int pageSize,
                         std::vector<Texel>& texels, std::vector<glm::ivec2>& places, std::vector<uint8_t>& covered);

    // Fill texels nobody lit (outside every chart, or inside geometry) from their lit neighbours, rings at a time, so
    // bilinear filtering at chart edges never reads black. rgb: page x page, valid: 1 = has a value.
    void Dilate(std::vector<glm::vec3>& rgb, std::vector<uint8_t>& valid, int size, int rings);
    // A light denoise inside the charts: a 3 x 3 average of valid texels weighted by how alike they are
    void Smooth(std::vector<glm::vec3>& rgb, const std::vector<uint8_t>& valid, int size);

} // namespace Engine::Bake
