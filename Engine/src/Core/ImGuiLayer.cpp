#include "Core/ImGuiLayer.h"
#include "RHI/Gfx.h"
#include "RHI/ImGuiRenderer.h"
#include "Core/Input.h"
#include <vector>

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <GLFW/glfw3.h>
#include <ImGuizmo.h>

namespace Engine {

    ImGuiLayer::ImGuiLayer(GLFWwindow* window, bool viewports) : m_Viewports(viewports) {
#ifdef __EMSCRIPTEN__
        viewports = false;   // (one canvas)
        m_Viewports = false;
#endif
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        // Torn-off panels: windows dragged out of the main one get OS windows of their own (before the backends start:
        // they set up the platform side only when it is on)
        if (viewports) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
        ImGui::GetIO().ConfigWindowsMoveFromTitleBarOnly = true;
        ImGui::StyleColorsDark();

        if (Gfx::IsVulkan()) {   // drawn through the RHI (RHI/ImGuiRenderer)
            ImGui_ImplGlfw_InitForVulkan(window, true);
            ImGuiRHI::Init();
            if (viewports) {
                ImGuiRHI::EnableViewports();
                ImGui_ImplGlfw_SetCallbacksChainForAllWindows(true);
            }
            return;
        }
        ImGui_ImplGlfw_InitForOpenGL(window, true);   // true = install GLFW callbacks
#ifndef __EMSCRIPTEN__
        // typing in a torn-off panel's window reaches the app's own callbacks too (text fields, Input::TextEvents)
        if (viewports) ImGui_ImplGlfw_SetCallbacksChainForAllWindows(true);
#endif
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
#ifndef __EMSCRIPTEN__
        if (m_Viewports) {
            // the torn-off panels' windows: each drawn in its own context (sharing the main one's textures), then the
            // main context back; their GLFW windows count for keys and mouse buttons (Input)
            GLFWwindow* main = glfwGetCurrentContext();
            ImGui::UpdatePlatformWindows();
            ImGui::RenderPlatformWindowsDefault();      // (Vulkan: into their window targets, presented at Gfx::EndFrame)
            if (!Gfx::IsVulkan()) glfwMakeContextCurrent(main);
            std::vector<void*> extra;
            const ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
            for (int i = 1; i < pio.Viewports.Size; i++)
                if (pio.Viewports[i]->PlatformHandle) extra.push_back(pio.Viewports[i]->PlatformHandle);
            Input::SetExtraWindows(extra);
        }
#endif
    }

} // namespace Engine
