#pragma once
#include <atomic>
#include <cstdint>
#include <glm/glm.hpp>
#include <vector>

namespace Engine {

    struct Material;
    struct Vertex;

    // One part as a single indexed draw (GPU occlusion culling draws it with glDrawElementsIndirect, the instance count
    // coming from the GPU): its vertex array, index count and first index (32-bit indices, base vertex 0)
    struct IndexedDraw { uint32_t Vao = 0, Count = 0, FirstIndex = 0; };

    class Renderable {
    public:
        virtual ~Renderable() = default;
        // A number of its own, never reused in the process (caches keyed by geometry use it: an address comes back once
        // the geometry is freed, as fracture pieces are)
        uint64_t Serial() const { return m_Serial; }
        virtual void Draw() const = 0;

        // Axis-aligned box in the renderable's own space
        virtual void GetLocalBounds(glm::vec3& mn, glm::vec3& mx) const {
            mn = glm::vec3(-0.5f);
            mx = glm::vec3(0.5f);
        }

        // Renderables made of several parts, each with its own material (models).
        // Simple meshes keep these defaults: one part, no material.
        virtual uint32_t SubmeshCount() const { return 1; }
        virtual void DrawSubmesh(uint32_t) const { Draw(); }
        // Instanced: count copies, each reading its own per-instance data (see DrawList)
        virtual void DrawInstanced(uint32_t count) const = 0;
        virtual void DrawSubmeshInstanced(uint32_t, uint32_t count) const { DrawInstanced(count); }
        virtual const Material* GetSubmeshMaterial(uint32_t) const { return nullptr; }

        // Triangles in the renderable's own space, for physics (convex hull and mesh colliders).
        // Appends to the vectors; indices count from the positions already there.
        virtual void GetCollisionGeometry(std::vector<glm::vec3>& positions, std::vector<uint32_t>& indices) const {}
        virtual uint32_t TriangleCount() const { return 0; }

        // Full vertices (position, normal, uv) of one part (-1: all of them), for static mesh merging.
        // Appends; indices count from the vertices already there. False if not available (skinned).
        virtual bool GetPartVertices(int32_t part, std::vector<Vertex>& vertices, std::vector<uint32_t>& indices) const { return false; }

        // True when the vertices carry wind weights (Vertex::Wind, from a vegetation model's COLOR_0): lit.vert and
        // shadow.vert then sway by them instead of by height (InstanceData::Info.w)
        virtual bool HasVertexWind() const { return false; }

        // A part (-1: all of it) as one indexed draw; false if it takes several draws or can't say (then it is never
        // occlusion-culled: Renderer/OcclusionCulling)
        virtual bool GetIndexedDraw(int32_t part, IndexedDraw& out) const { return false; }
        // Right before any draw of it, also an indirect one through GetIndexedDraw's vertex array (terrain chunks set
        // their geomorph values as constant vertex attributes here)
        virtual void BeforeDraw() const {}
        // A key of what it was made from, stable across runs, for disk caches (a model file: its name and contents, see
        // DiskCache::FileKey; its generated levels mix in their percentage). 0 = none: nothing about it is cached.
        virtual uint64_t CacheKey() const { return 0; }
        virtual uint64_t CacheSource() const { return 0; }   // the source file's key (DiskCache::FileKey) it was made from
    private:
        static uint64_t NextSerial() { static std::atomic<uint64_t> n{ 0 }; return ++n; }
        uint64_t m_Serial = NextSerial();
    };

} // namespace Engine