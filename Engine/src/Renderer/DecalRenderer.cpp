#include "Renderer/DecalRenderer.h"
#include "Renderer/Camera.h"
#include "Renderer/Shader.h"
#include "Renderer/Texture.h"
#include "Renderer/RenderStats.h"

#include "RHI/Gfx.h"
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <numeric>

namespace Engine {

    namespace {
        // Matches DecalData in decal.vert / decal.frag (std430)
        struct GpuDecal {
            glm::mat4 Model;
            glm::mat4 InvModel;
            glm::vec4 Color;
            glm::vec4 Params;
            glm::vec4 Extra;
        };
        static_assert(sizeof(GpuDecal) == 176, "GpuDecal must match the std430 layout");
    }

    DecalRenderer::DecalRenderer() {
        m_Buffer = Gfx::CreateBuffer(sizeof(GpuDecal), nullptr, Gfx::BufferStorage);
        m_Capacity = sizeof(GpuDecal);
        m_VAO = Gfx::CreateVertexArray();      // box corners come from gl_VertexID: no attributes
    }

    DecalRenderer::~DecalRenderer() {
        Gfx::DeleteBuffer(m_Buffer);
        Gfx::DeleteVertexArray(m_VAO);
    }

    void DecalRenderer::Render(const std::vector<Decal>& decals, const Camera& camera, uint32_t depthCopy,
        uint32_t width, uint32_t height, Shader& shader, const Light& light, uint32_t opaqueDepth) {
        if (decals.empty()) return;

        // Untextured decals first (one draw), then one draw per texture and normal map pair
        std::vector<size_t> order(decals.size());
        std::iota(order.begin(), order.end(), size_t(0));
        auto key = [&](size_t i) { return std::make_pair(decals[i].Texture.get(), decals[i].NormalMap.get()); };
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return key(a) < key(b); });

        std::vector<GpuDecal> gpu;
        gpu.reserve(decals.size());
        for (size_t i : order) {
            const Decal& d = decals[i];
            const glm::vec3 size = glm::max(d.Size, glm::vec3(0.001f));
            glm::mat4 m = glm::translate(glm::mat4(1.0f), d.Position);
            m = glm::rotate(m, d.Yaw, glm::vec3(0.0f, 1.0f, 0.0f));
            m = glm::scale(m, size);
            if (d.Box[3][3] == 1.0f) m = d.Box;          // a Decal component: its entity's placement
            const int shape = d.Kind == Decal::Shape::Square ? 1 : (d.Kind == Decal::Shape::Texture && d.Texture) ? 2 : 0;
            gpu.push_back({ m, glm::inverse(m), glm::vec4(d.Color, d.Alpha),
                            glm::vec4((float)shape, d.Thickness, d.Fill, d.Softness), glm::vec4(d.Emission, d.NormalMap ? d.NormalStrength : 0.0f, 0, 0) });
        }
        const size_t bytes = gpu.size() * sizeof(GpuDecal);
        if (bytes > m_Capacity) m_Capacity = std::max(bytes, m_Capacity * 2);
        Gfx::BufferData(m_Buffer, m_Capacity, nullptr);   // orphan, then fill
        Gfx::BufferSubData(m_Buffer, 0, bytes, gpu.data());

        shader.Bind();
        shader.SetMat4("u_ViewProjection", camera.GetViewProjection());
        shader.SetMat4("u_InvViewProjection", glm::inverse(camera.GetViewProjection()));
        shader.SetVec2("u_ViewSize", glm::vec2((float)width, (float)height));
        shader.SetInt("u_Depth", 0);
        shader.SetInt("u_Texture", 1);                 // its own unit, even when unused
        shader.SetInt("u_NormalMap", 2);
        shader.SetInt("u_OpaqueDepth", 3);
        shader.SetInt("u_GlassPass", opaqueDepth ? 1 : 0);
        shader.SetVec3("u_SunDir", -glm::normalize(light.SunDir));   // towards the sun
        shader.SetFloat("u_SunLight", light.Sun);
        Gfx::BindTexture(0, depthCopy);
        if (opaqueDepth) Gfx::BindTexture(3, opaqueDepth);

        // Premultiplied, and the destination scaled by 1 - alpha: a relief factor goes into alpha (the HDR target is
        // floating point, so it may pass 1 or go below 0: brighter or darker than the surface was)
        Gfx::BlendState pre;
        pre.On = true;
        pre.Src = pre.SrcA = Gfx::BlendFactor::One;
        pre.Dst = pre.DstA = Gfx::BlendFactor::OneMinusSrcAlpha;
        Gfx::SetBlend(0, pre);
        Gfx::SetColorMask(1, false, false, false, false);   // not clickable: leave the entity IDs alone
        Gfx::SetDepthWrite(false);
        Gfx::SetDepthTest(false);                      // the shader compares against the depth itself
        Gfx::SetCull(Gfx::Cull::Front);                // back faces: works with the camera inside a box
        Gfx::BindVertexArray(m_VAO);
        Gfx::BindStorageBuffer(3, m_Buffer);

        size_t start = 0;
        while (start < order.size()) {
            const auto k = key(order[start]);
            const Texture2D* tex = k.first;
            size_t end = start + 1;
            while (end < order.size() && key(order[end]) == k) end++;
            shader.SetInt("u_UseTexture", tex ? 1 : 0);
            if (tex) tex->Bind(1);
            shader.SetInt("u_UseNormal", k.second ? 1 : 0);
            if (k.second) k.second->Bind(2);
            shader.SetInt("u_Base", (int)start);
            Gfx::DrawArrays(Gfx::Primitive::Triangles, 0, 36, (uint32_t)(end - start));
            RenderStats::DrawCalls++;
            start = end;
        }
        if (opaqueDepth) RenderStats::DecalsOnGlass += (uint32_t)decals.size();
        else RenderStats::Decals += (uint32_t)decals.size();

        Gfx::BindVertexArray(0);
        Gfx::SetCull(Gfx::Cull::Back);
        Gfx::SetDepthTest(true);
        Gfx::SetDepthWrite(true);
        Gfx::SetColorMask(1, true, true, true, true);
        Gfx::SetBlend(-1, Gfx::BlendState{});
    }

} // namespace Engine
