#include "Renderer/DrawList.h"
#include "RHI/Gfx.h"
#include <glad/glad.h>
#include <algorithm>
#include <functional>

namespace Engine {

    // Field by field (the order std::tie gave), without building tuples: it runs thousands of times a frame
    bool DrawBatch::operator<(const DrawBatch& o) const {
        if (Graph != o.Graph) return std::less<>()(Graph, o.Graph);    // a graph is a program switch: group them first
        if (Geometry != o.Geometry) return std::less<>()(Geometry, o.Geometry);
        if (Part != o.Part) return Part < o.Part;
        if (Albedo != o.Albedo) return std::less<>()(Albedo, o.Albedo);
        if (Normal != o.Normal) return std::less<>()(Normal, o.Normal);
        if (MetalRough != o.MetalRough) return std::less<>()(MetalRough, o.MetalRough);
        if (Emissive != o.Emissive) return std::less<>()(Emissive, o.Emissive);
        if (Mode != o.Mode) return Mode < o.Mode;
        if (Cutoff != o.Cutoff) return Cutoff < o.Cutoff;
        if (DoubleSided != o.DoubleSided) return DoubleSided < o.DoubleSided;
        if (Terrain != o.Terrain) return std::less<>()(Terrain, o.Terrain);
        return std::less<>()(Bones, o.Bones);
    }

    DrawList::DrawList() { for (uint32_t& b : m_Buffers) b = Gfx::CreateBuffer(256, nullptr, Gfx::BufferStorage); }
    DrawList::~DrawList() { for (uint32_t b : m_Buffers) Gfx::DeleteBuffer(b); }

    void DrawList::Clear() {
        Instances.clear();
        Indices.clear();
        Opaque.clear();
        OpaqueFirst = 0;
        OpaqueBoxes.clear();
        OcclusionCulled = 0;
        Transparent.clear();
        Selected.clear();
        for (auto& v : ShadowViews) v.clear();
        for (auto& v : ShadowBoxes) v.clear();
        ShadowCull.Section = -1;
        Views.clear();
        CascadeSplits = glm::vec4(0.0f);
        CascadeCount = 0;
        Culled = 0;
        ShadowSkipped = 0;
        AreaLights = false;
        Parallax = false;
        LightmapTexture = 0;
        Lightmapped = 0;
        LodReduced = 0;
        LodCulled = 0;
        Lights.clear();
    }

    void DrawList::AddBatches(std::vector<Item>& items, std::vector<DrawBatch>& out, Order order, std::vector<glm::vec4>* boxes) {
        // Stable, so the order inside a batch doesn't flicker from frame to frame. Indices are sorted, not the
        // items themselves (about 80 bytes each: moving them dominated the sort)
        std::vector<uint32_t>& order_ = m_SortOrder;
        order_.resize(items.size());
        for (uint32_t i = 0; i < (uint32_t)order_.size(); i++) order_[i] = i;
        if (order == Order::ByState)
            std::stable_sort(order_.begin(), order_.end(), [&](uint32_t a, uint32_t b) { return items[a].State < items[b].State; });
        else
            std::stable_sort(order_.begin(), order_.end(), [&](uint32_t a, uint32_t b) { return items[a].Distance > items[b].Distance; });

        for (uint32_t i : order_) {
            const Item& it = items[i];
            if (out.empty() || !out.back().SameState(it.State)) {
                out.push_back(it.State);
                out.back().First = (uint32_t)Indices.size();
                out.back().Count = 0;
            }
            Indices.push_back(it.Instance);
            if (boxes) { boxes->push_back(glm::vec4(it.BoxCenter, 0.0f)); boxes->push_back(glm::vec4(it.BoxExtent, 0.0f)); }
            out.back().Count++;
        }
    }

    void DrawList::Upload() {
        auto upload = [this](int i, const void* data, size_t bytes) {
            if (bytes > m_Capacity[i]) m_Capacity[i] = std::max(bytes, m_Capacity[i] * 2);
            if (m_Capacity[i] == 0) m_Capacity[i] = 256;
            // A fresh store every frame (orphaning): the GPU may still be reading last frame's
            Gfx::BufferData(m_Buffers[i], m_Capacity[i], nullptr);
            if (bytes) Gfx::BufferSubData(m_Buffers[i], 0, bytes, data);
        };
        upload(0, Instances.data(), Instances.size() * sizeof(InstanceData));
        upload(1, Indices.data(), Indices.size() * sizeof(uint32_t));
        Clusters.Upload();
    }

    void DrawList::UploadIndices(uint32_t first, uint32_t count) {
        if (count == 0 || size_t(first) + count > Indices.size()) return;
        Gfx::BufferSubData(m_Buffers[1], size_t(first) * sizeof(uint32_t), size_t(count) * sizeof(uint32_t), Indices.data() + first);
    }

    void DrawList::Bind() const {
        Gfx::BindStorageBuffer(0, m_Buffers[0]);
        Gfx::BindStorageBuffer(1, m_Buffers[1]);
    }

} // namespace Engine
