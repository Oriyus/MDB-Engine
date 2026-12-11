#include "Core/ImGuiLayer.h"
#include "RHI/Gfx.h"
#include "RHI/ImGuiRenderer.h"
#include "Core/Input.h"
#include "Core/Log.h"
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <cstdio>
#include <cmath>
#include <unordered_map>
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

    // Maximizing goes through ImGui, not the OS: ImGui owns a platform window's rectangle and puts its own back (an
    // OS maximize left the panel at its old size in a monitor-sized black window). The panel's window (or dock node
    // host) is set to the monitor's work area, and its rectangle before that is kept to go back to.
    struct Maximized { ImVec2 Pos, Size, WorkPos, WorkSize; int Frame = 0; };   // (Frame: when it was maximized)
    static std::unordered_map<ImGuiID, Maximized> g_Maximized;   // by host window

    static ImGuiWindow* HostOf(unsigned int id, ImGuiViewportP** out = nullptr) {
        ImGuiViewportP* vp = (ImGuiViewportP*)ImGui::FindViewportByID(id);
        if (!vp || vp == ImGui::GetMainViewport() || !vp->Window) return nullptr;
        if (out) *out = vp;
        return vp->Window;
    }

    bool ImGuiLayer::IsMaximized(unsigned int id) {
        ImGuiWindow* host = HostOf(id);
        if (!host) return false;
        auto it = g_Maximized.find(host->ID);
        if (it == g_Maximized.end()) return false;
        if (ImGui::GetFrameCount() - it->second.Frame < 3) return true;   // (the new size lands a frame or two later)
        const Maximized& m = it->second;   // moved or resized by hand since: not maximized any more
        if (std::abs(host->Pos.x - m.WorkPos.x) > 1.0f || std::abs(host->Pos.y - m.WorkPos.y) > 1.0f ||
            std::abs(host->Size.x - m.WorkSize.x) > 1.0f || std::abs(host->Size.y - m.WorkSize.y) > 1.0f) {
            g_Maximized.erase(it);
            return false;
        }
        return true;
    }

    bool ImGuiLayer::ToggleMaximized(unsigned int id) {
        ImGuiViewportP* vp = nullptr;
        ImGuiWindow* host = HostOf(id, &vp);
        if (!host) return false;
        if (IsMaximized(id)) {
            const Maximized m = g_Maximized[host->ID];
            g_Maximized.erase(host->ID);
            ImGui::SetWindowPos(host, m.Pos);
            ImGui::SetWindowSize(host, m.Size);
            return true;
        }
        const ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
        if (vp->PlatformMonitor < 0 || vp->PlatformMonitor >= pio.Monitors.Size) return false;
        const ImGuiPlatformMonitor& mon = pio.Monitors[vp->PlatformMonitor];
        g_Maximized[host->ID] = { host->Pos, host->Size, mon.WorkPos, mon.WorkSize, ImGui::GetFrameCount() };
        ImGui::SetWindowPos(host, mon.WorkPos);
        ImGui::SetWindowSize(host, mon.WorkSize);
        return true;
    }

    // ImGui's platform windows have no OS frame (their title / tab bar is ImGui's), so no OS maximize button either:
    // a small one is drawn left of the bar's close button, in a borderless window kept in front of the panel. The
    // platform backend sees the OS window change size and ImGui resizes the panel to it.
    void ImGuiLayer::DrawWindowButtons() {
        ImGuiContext& g = *GImGui;
        const ImGuiStyle& st = ImGui::GetStyle();
        const float size = g.FontSize, barH = ImGui::GetFrameHeight();
        for (ImGuiViewportP* vp : g.Viewports) {
            if (vp == g.Viewports[0] || !vp->PlatformHandle || !vp->Window || vp->Size.x < size * 8.0f) continue;
            ImGuiWindow* host = vp->Window;
            if (host->Collapsed || (host->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_ChildMenu))) continue;
            if (host->DockNodeAsHost) {          // a dock node: its tab bar (none when hidden)
                if (host->DockNodeAsHost->IsHiddenTabBar() || host->DockNodeAsHost->IsNoTabBar()) continue;
            }
            else if (host->Flags & ImGuiWindowFlags_NoTitleBar) continue;
            const ImVec2 pos(vp->Pos.x + vp->Size.x - st.FramePadding.x - size * 2.0f - st.ItemInnerSpacing.x * 2.0f,
                             vp->Pos.y + (barH - size) * 0.5f);
            char name[48];
            std::snprintf(name, sizeof(name), "##maximize%08X", vp->ID);
            ImGui::SetNextWindowViewport(vp->ID);
            ImGui::SetNextWindowPos(pos);
            ImGui::SetNextWindowSize(ImVec2(size, size));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
            const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove;
            if (ImGui::Begin(name, nullptr, flags)) {
                ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());   // over the bar it sits on
                const bool maximized = IsMaximized(vp->ID);
                if (ImGui::InvisibleButton("##toggle", ImVec2(size, size))) ToggleMaximized(vp->ID);
                const bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                if (hovered) dl->AddRectFilled(a, b, ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered), size * 0.5f);
                const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
                const float m = size * 0.27f, t = std::max(1.0f, size * 0.07f);
                if (maximized) {                 // restore: two overlapping squares
                    const float o = size * 0.12f;
                    dl->AddRect(ImVec2(a.x + m + o, a.y + m - o * 0.5f), ImVec2(b.x - m + o * 0.5f, b.y - m - o), col, 0.0f, 0, t);
                    dl->AddRectFilled(ImVec2(a.x + m - o * 0.5f, a.y + m + o * 0.5f), ImVec2(b.x - m - o, b.y - m + o * 0.5f),
                                      ImGui::GetColorU32(ImGuiCol_TitleBgActive));
                    dl->AddRect(ImVec2(a.x + m - o * 0.5f, a.y + m + o * 0.5f), ImVec2(b.x - m - o, b.y - m + o * 0.5f), col, 0.0f, 0, t);
                }
                else dl->AddRect(ImVec2(a.x + m, a.y + m), ImVec2(b.x - m, b.y - m), col, 0.0f, 0, t);   // maximize: a square
                if (hovered) ImGui::SetTooltip(maximized ? "Restore the window" : "Maximize the window");
            }
            ImGui::End();
            ImGui::PopStyleVar(3);
        }
    }

    void ImGuiLayer::End() {
#ifndef __EMSCRIPTEN__
        if (m_Viewports) DrawWindowButtons();
#endif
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
