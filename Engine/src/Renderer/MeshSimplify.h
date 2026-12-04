#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Engine {

    // Mesh simplification for generated levels of detail (meshoptimizer's edge collapse with a quadric error, normals
    // and UVs weighed in, so seams and creases stay where they matter).
    struct SimplifyOptions {
        float Ratio = 0.5f;          // the share of triangles to keep (0..1)
        float MaxError = 0.05f;      // the largest deviation allowed, as a share of the mesh's size (stops short of Ratio)
        bool LockBorder = false;     // open edges stay where they are (models of several parts: no cracks between them)
        bool Prune = false;          // small pieces that would be simplified away entirely are removed
        float NormalWeight = 0.5f;   // how much a normal's change costs against a position's
        float UvWeight = 1.0f;       // the same for UVs
    };

    struct SimplifyResult {
        std::vector<uint32_t> Indices;   // triangles into the same vertex array (keeps only vertices it used)
        float Error = 0.0f;              // the deviation reached, as a share of the mesh's size
        bool AcrossSeams = false;        // the target needed collapses across UV seams (textures may stretch there)
    };

    // `vertices` = vertexCount items of `stride` bytes, each starting with a vec3 position, then a vec3 normal and a
    // vec2 UV (Vertex and SkinnedVertex both do). `positions` (optional, vertexCount vec3s) replaces the positions read
    // from the vertices (a skinned mesh's rest pose).
    SimplifyResult SimplifyMesh(const void* vertices, size_t vertexCount, size_t stride, const std::vector<uint32_t>& indices,
                                const SimplifyOptions& options, const float* positions = nullptr);

    // Drop the vertices no index uses and renumber the indices; returns, for each new vertex, its old index
    std::vector<uint32_t> CompactIndices(std::vector<uint32_t>& indices, size_t vertexCount);

} // namespace Engine
