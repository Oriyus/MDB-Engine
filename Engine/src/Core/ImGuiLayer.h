#pragma once

struct GLFWwindow;

namespace Engine {

    class ImGuiLayer {
    public:
        // viewports: panels may be dragged out of the main window into OS windows of their own (OpenGL, Vulkan)
        explicit ImGuiLayer(GLFWwindow* window, bool viewports = false);
        ~ImGuiLayer();

        ImGuiLayer(const ImGuiLayer&) = delete;
        ImGuiLayer& operator=(const ImGuiLayer&) = delete;

        void Begin();   // start a UI frame
        void End();     // render the UI on top of the scene (and the torn-off panels' own windows)
        // Torn-off windows: maximize / restore them (true = something changed). Their button calls it; tests too.
        static bool ToggleMaximized(unsigned int viewportId);
        static bool IsMaximized(unsigned int viewportId);
    private:
        void DrawWindowButtons();   // a maximize / restore button on each torn-off window's title or tab bar
        bool m_Viewports = false;
    };

} // namespace Engine