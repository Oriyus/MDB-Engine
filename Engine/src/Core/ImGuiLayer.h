#pragma once

struct GLFWwindow;

namespace Engine {

    class ImGuiLayer {
    public:
        // viewports: panels may be dragged out of the main window into OS windows of their own (OpenGL)
        explicit ImGuiLayer(GLFWwindow* window, bool viewports = false);
        ~ImGuiLayer();

        ImGuiLayer(const ImGuiLayer&) = delete;
        ImGuiLayer& operator=(const ImGuiLayer&) = delete;

        void Begin();   // start a UI frame
        void End();     // render the UI on top of the scene (and the torn-off panels' own windows)
    private:
        bool m_Viewports = false;
    };

} // namespace Engine