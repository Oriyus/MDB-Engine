#include "Core/ImGuiLayer.h"
#include "RHI/Gfx.h"
#include "RHI/ImGuiRenderer.h"

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <GLFW/glfw3.h>
#include <ImGuizmo.h>

namespace Engine {

    ImGuiLayer::ImGuiLayer(GLFWwindow* window) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        ImGui::GetIO().ConfigWindowsMoveFromTitleBarOnly = true;
        ImGui::StyleColorsDark();

        if (Gfx::IsVulkan()) {   // drawn through the RHI (RHI/ImGuiRenderer)
            ImGui_ImplGlfw_InitForVulkan(window, true);
            ImGuiRHI::Init();
            return;
        }
        ImGui_ImplGlfw_InitForOpenGL(window, true);   // true = install GLFW callbacks
#ifdef __EMSCRIPTEN__
        ImGui_ImplOpenGL3_Init("#version 300 es");   // WebGL2
#else
        ImGui_ImplOpenGL3_Init("#version 450");
#endif
    }

    ImGuiLayer::~ImGuiLayer() {
        if (Gfx::IsVulkan()) ImGuiRHI::Shutdown();
        else ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
    }

    void ImGuiLayer::Begin() {
        if (Gfx::IsVulkan()) ImGuiRHI::NewFrame();
        else ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        ImGuizmo::BeginFrame();
    }

    void ImGuiLayer::End() {
        ImGui::Render();
        if (Gfx::IsVulkan()) ImGuiRHI::Render(ImGui::GetDrawData());
        else ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    }

} // namespace Engine
