#pragma once
// Dear ImGui drawn through the RHI (used on Vulkan; OpenGL keeps imgui_impl_opengl3). Core/ImGuiLayer picks it.
struct ImDrawData;

namespace Engine::ImGuiRHI {
    bool Init();
    void Shutdown();
    void NewFrame();               // makes the font texture when the atlas changed
    void Render(ImDrawData* data); // into framebuffer 0 (the window)
    void EnableViewports();        // torn-off panels: each OS window gets a window target (Gfx::CreateWindowTarget)
}
