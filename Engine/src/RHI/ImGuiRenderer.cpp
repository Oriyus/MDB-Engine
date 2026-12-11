// Dear ImGui drawn through the RHI (the Vulkan backend; OpenGL keeps imgui_impl_opengl3). An ImTextureID is an RHI
// texture handle, as it is a GL texture name on OpenGL, so `(ImTextureID)(intptr_t)texture->GetID()` works on both.
#include "RHI/ImGuiRenderer.h"
#include "RHI/Gfx.h"
#include "Core/Log.h"
#include <imgui.h>
#include <glm/gtc/matrix_transform.hpp>
#include <vector>

namespace Engine::ImGuiRHI {

    namespace {
        uint32_t g_Program = 0, g_Font = 0, g_VAO = 0, g_VB = 0, g_IB = 0;
        size_t g_VBSize = 0, g_IBSize = 0;
        std::vector<uint32_t> g_Indices;

        const char* kVertex = R"(#version 450 core
layout(location = 0) in vec2 a_Pos;
layout(location = 1) in vec2 a_UV;
layout(location = 2) in vec4 a_Color;
uniform mat4 u_Proj;
layout(location = 0) out vec2 v_UV;
layout(location = 1) out vec4 v_Color;
void main() { v_UV = a_UV; v_Color = a_Color; gl_Position = u_Proj * vec4(a_Pos, 0.0, 1.0); }
)";
        const char* kFragment = R"(#version 450 core
layout(location = 0) in vec2 v_UV;
layout(location = 1) in vec4 v_Color;
layout(binding = 0) uniform sampler2D u_Texture;
uniform int u_Grey;             // a depth texture (debug views): its depth as grey, as GL's R,R,R,1 swizzled view shows it
layout(location = 0) out vec4 o_Color;
void main() {
    vec4 t = texture(u_Texture, v_UV);
    o_Color = v_Color * (u_Grey != 0 ? vec4(t.rrr, 1.0) : t);
}
)";

        void MakeFont() {
            ImGuiIO& io = ImGui::GetIO();
            unsigned char* px = nullptr;
            int w = 0, h = 0;
            io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
            if (g_Font) Gfx::DeleteTexture(g_Font);
            Gfx::TextureDesc d;
            d.Width = (uint32_t)w;
            d.Height = (uint32_t)h;
            g_Font = Gfx::CreateTexture(d);
            Gfx::UploadTexture(g_Font, 0, 0, 0, 0, (uint32_t)w, (uint32_t)h, 1, Gfx::Format::RGBA8, px, size_t(w) * h * 4);
            Gfx::SamplerDesc s;
            s.Mipmaps = false;
            s.U = s.V = Gfx::Wrap::Clamp;
            Gfx::SetSampler(g_Font, s);
            io.Fonts->SetTexID((ImTextureID)(intptr_t)g_Font);
        }
    }

    bool Init() {
        Gfx::ProgramSource src;
        src.Vertex = kVertex;
        src.Fragment = kFragment;
        src.VertexPath = "imgui.vert";
        src.FragmentPath = "imgui.frag";
        std::string error;
        g_Program = Gfx::CreateProgram(src, error);
        if (!g_Program) { ENGINE_ERROR("ImGui shaders: {}", error); return false; }
        g_VAO = Gfx::CreateVertexArray();
        ImGui::GetIO().BackendRendererName = "mdb_rhi";
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
        return true;
    }

    void Shutdown() {
        if (g_Font) Gfx::DeleteTexture(g_Font);
        if (g_VB) Gfx::DeleteBuffer(g_VB);
        if (g_IB) Gfx::DeleteBuffer(g_IB);
        if (g_VAO) Gfx::DeleteVertexArray(g_VAO);
        if (g_Program) Gfx::DeleteProgram(g_Program);
        g_Font = g_VB = g_IB = g_VAO = g_Program = 0;
        g_VBSize = g_IBSize = 0;
    }

    void NewFrame() {
        ImGuiIO& io = ImGui::GetIO();
        if (!g_Font || !io.Fonts->IsBuilt() || io.Fonts->TexID != (ImTextureID)(intptr_t)g_Font) MakeFont();
    }

    void Render(ImDrawData* dd) {
        const int fbW = (int)(dd->DisplaySize.x * dd->FramebufferScale.x), fbH = (int)(dd->DisplaySize.y * dd->FramebufferScale.y);
        if (fbW <= 0 || fbH <= 0 || dd->TotalVtxCount == 0) return;
        // one vertex and one index buffer for the frame (indices widened to 32 bits)
        const size_t vbytes = size_t(dd->TotalVtxCount) * sizeof(ImDrawVert);
        std::vector<ImDrawVert> verts;
        verts.reserve((size_t)dd->TotalVtxCount);
        g_Indices.clear();
        g_Indices.reserve((size_t)dd->TotalIdxCount);
        for (int n = 0; n < dd->CmdListsCount; n++) {
            const ImDrawList* l = dd->CmdLists[n];
            verts.insert(verts.end(), l->VtxBuffer.begin(), l->VtxBuffer.end());
            for (ImDrawIdx i : l->IdxBuffer) g_Indices.push_back(i);
        }
        const size_t ibytes = g_Indices.size() * 4;
        if (vbytes > g_VBSize) { if (g_VB) Gfx::DeleteBuffer(g_VB); g_VBSize = vbytes * 2; g_VB = Gfx::CreateBuffer(g_VBSize, nullptr, Gfx::BufferVertex); }
        if (ibytes > g_IBSize) { if (g_IB) Gfx::DeleteBuffer(g_IB); g_IBSize = ibytes * 2; g_IB = Gfx::CreateBuffer(g_IBSize, nullptr, Gfx::BufferIndex); }
        Gfx::BufferSubData(g_VB, 0, vbytes, verts.data());
        Gfx::BufferSubData(g_IB, 0, ibytes, g_Indices.data());
        Gfx::VertexArrayBuffer(g_VAO, 0, g_VB, sizeof(ImDrawVert));
        Gfx::VertexArrayAttrib(g_VAO, 0, 0, Gfx::AttribType::Float2, offsetof(ImDrawVert, pos));
        Gfx::VertexArrayAttrib(g_VAO, 1, 0, Gfx::AttribType::Float2, offsetof(ImDrawVert, uv));
        Gfx::VertexArrayAttrib(g_VAO, 2, 0, Gfx::AttribType::UByte4Norm, offsetof(ImDrawVert, col));
        Gfx::VertexArrayIndexBuffer(g_VAO, g_IB);

        Gfx::BindFramebuffer(0);
        Gfx::Viewport(0, 0, fbW, fbH);
        Gfx::BlendState b;
        b.On = true;
        b.Src = Gfx::BlendFactor::SrcAlpha; b.Dst = Gfx::BlendFactor::OneMinusSrcAlpha;
        b.SrcA = Gfx::BlendFactor::One; b.DstA = Gfx::BlendFactor::OneMinusSrcAlpha;
        Gfx::SetBlend(-1, b);
        Gfx::SetColorMask(-1, true, true, true, true);
        Gfx::SetCull(Gfx::Cull::None);
        Gfx::SetDepthTest(false);
        Gfx::SetPolygonOffset(false);
        Gfx::SetWireframe(false);
        Gfx::UseProgram(g_Program);
        const float L = dd->DisplayPos.x, R = dd->DisplayPos.x + dd->DisplaySize.x, T = dd->DisplayPos.y, B = dd->DisplayPos.y + dd->DisplaySize.y;
        const glm::mat4 proj = glm::ortho(L, R, B, T);   // GL convention: the RHI flips the window
        Gfx::SetUniform(g_Program, "u_Proj", Gfx::UniformType::Mat4, &proj);
        Gfx::BindVertexArray(g_VAO);
        const ImVec2 clipOff = dd->DisplayPos, scale = dd->FramebufferScale;
        uint32_t vtxBase = 0, idxBase = 0;
        int lastGrey = 0;
        Gfx::SetUniform(g_Program, "u_Grey", Gfx::UniformType::Int, &lastGrey);
        for (int n = 0; n < dd->CmdListsCount; n++) {
            const ImDrawList* l = dd->CmdLists[n];
            for (const ImDrawCmd& c : l->CmdBuffer) {
                if (c.UserCallback) { if (c.UserCallback != ImDrawCallback_ResetRenderState) c.UserCallback(l, &c); continue; }
                const float x0 = (c.ClipRect.x - clipOff.x) * scale.x, y0 = (c.ClipRect.y - clipOff.y) * scale.y;
                const float x1 = (c.ClipRect.z - clipOff.x) * scale.x, y1 = (c.ClipRect.w - clipOff.y) * scale.y;
                if (x1 <= x0 || y1 <= y0) continue;
                Gfx::Scissor(true, (int)x0, (int)((float)fbH - y1), (int)(x1 - x0), (int)(y1 - y0));
                const uint32_t tex = (uint32_t)(intptr_t)c.GetTexID();
                const Gfx::Format f = Gfx::DescribeTexture(tex).Fmt;
                const int grey = f == Gfx::Format::Depth16 || f == Gfx::Format::Depth24S8 || f == Gfx::Format::Depth32F;
                if (grey != lastGrey) { Gfx::SetUniform(g_Program, "u_Grey", Gfx::UniformType::Int, &grey); lastGrey = grey; }
                Gfx::BindTexture(0, tex);
                Gfx::DrawElements(Gfx::Primitive::Triangles, c.ElemCount, idxBase + c.IdxOffset, 1, (int)(vtxBase + c.VtxOffset), 0);
            }
            vtxBase += (uint32_t)l->VtxBuffer.Size;
            idxBase += (uint32_t)l->IdxBuffer.Size;
        }
        Gfx::Scissor(false);
        Gfx::SetBlend(-1, Gfx::BlendState{});
        Gfx::SetDepthTest(true);              // the engine's defaults back (as imgui_impl_opengl3 restores what it found)
        Gfx::SetCull(Gfx::Cull::Back);
    }

    // A torn-off panel's OS window: its own window target (a swapchain on Vulkan), drawn after the main window and
    // presented with it by Gfx::EndFrame
    void EnableViewports() {
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasViewports;
        ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
        pio.Renderer_CreateWindow = [](ImGuiViewport* vp) {
            vp->RendererUserData = (void*)(intptr_t)Gfx::CreateWindowTarget(vp->PlatformHandle);
        };
        pio.Renderer_DestroyWindow = [](ImGuiViewport* vp) {
            if (vp->RendererUserData) Gfx::DestroyWindowTarget((uint32_t)(intptr_t)vp->RendererUserData);
            vp->RendererUserData = nullptr;
        };
        pio.Renderer_SetWindowSize = [](ImGuiViewport*, ImVec2) {};   // (the swapchain follows its window's size)
        pio.Renderer_RenderWindow = [](ImGuiViewport* vp, void*) {
            const uint32_t id = (uint32_t)(intptr_t)vp->RendererUserData;
            if (!id || !Gfx::BeginWindowTarget(id)) return;
            Gfx::BindFramebuffer(0);
            if (!(vp->Flags & ImGuiViewportFlags_NoRendererClear)) {
                Gfx::Scissor(false);
                Gfx::ClearColor(0, glm::vec4(0, 0, 0, 1));
            }
            Render(vp->DrawData);
            Gfx::EndWindowTarget();
        };
        pio.Renderer_SwapBuffers = [](ImGuiViewport*, void*) {};      // (presented at Gfx::EndFrame)
    }

} // namespace Engine::ImGuiRHI
