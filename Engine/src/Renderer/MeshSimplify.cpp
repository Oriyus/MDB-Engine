#include "Renderer/MeshSimplify.h"
#include <meshoptimizer.h>
#include <algorithm>
#include <cmath>

namespace Engine {

    SimplifyResult SimplifyMesh(const void* vertices, size_t vertexCount, size_t stride, const std::vector<uint32_t>& indices,
                                const SimplifyOptions& o, const float* positions) {
        SimplifyResult r;
        if (indices.size() < 3 || vertexCount == 0) { r.Indices = indices; return r; }
        const float ratio = std::clamp(o.Ratio, 0.0f, 1.0f);
        const size_t target = std::max<size_t>(3, (size_t)(indices.size() / 3 * ratio) * 3);
        if (target >= indices.size()) { r.Indices = indices; return r; }

        // Attributes: normal (3) and UV (2), weighted; the positions straight from the vertices unless given
        std::vector<float> attrs(vertexCount * 5);
        const auto* bytes = static_cast<const unsigned char*>(vertices);
        for (size_t i = 0; i < vertexCount; i++) {
            const float* v = reinterpret_cast<const float*>(bytes + i * stride);
            for (int k = 0; k < 5; k++) attrs[i * 5 + k] = v[3 + k];
        }
        const float weights[5] = { o.NormalWeight, o.NormalWeight, o.NormalWeight, o.UvWeight, o.UvWeight };
        unsigned int options = 0;
        if (o.LockBorder) options |= meshopt_SimplifyLockBorder;
        if (o.Prune) options |= meshopt_SimplifyPrune;

        r.Indices.resize(indices.size());
        float error = 0.0f;
        const float* pos = positions ? positions : static_cast<const float*>(vertices);
        const size_t posStride = positions ? sizeof(float) * 3 : stride;
        const size_t count = meshopt_simplifyWithAttributes(r.Indices.data(), indices.data(), indices.size(), pos, vertexCount,
            posStride, attrs.data(), sizeof(float) * 5, weights, 5, nullptr, target, std::max(o.MaxError, 0.0f), options, &error);
        r.Indices.resize(count);
        r.Error = error;
        // Stopped well short of the target (UV islands: collapses never cross a seam): again, allowing them across
        // seams where the attribute error stays low. Kept if it gets closer.
        if (count > target + target / 4) {
            std::vector<uint32_t> second(indices.size());
            float error2 = 0.0f;
            const size_t count2 = meshopt_simplifyWithAttributes(second.data(), indices.data(), indices.size(), pos, vertexCount,
                posStride, attrs.data(), sizeof(float) * 5, weights, 5, nullptr, target, std::max(o.MaxError, 0.0f),
                options | meshopt_SimplifyPermissive, &error2);
            if (count2 < count) { second.resize(count2); r.Indices = std::move(second); r.Error = error2; r.AcrossSeams = true; }
        }
        // Keep the triangles in the order the GPU's vertex cache likes
        if (!r.Indices.empty()) meshopt_optimizeVertexCache(r.Indices.data(), r.Indices.data(), r.Indices.size(), vertexCount);
        return r;
    }

    std::vector<uint32_t> CompactIndices(std::vector<uint32_t>& indices, size_t vertexCount) {
        std::vector<uint32_t> remap(vertexCount, ~0u), old;
        for (uint32_t& i : indices) {
            if (remap[i] == ~0u) { remap[i] = (uint32_t)old.size(); old.push_back(i); }
            i = remap[i];
        }
        return old;
    }

} // namespace Engine
