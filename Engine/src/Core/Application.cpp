#include "Core/Application.h"
#include "Core/Profiler.h"
#include "Core/Log.h"
#include "Core/CrashHandler.h"
#include "Core/Input.h"
#include "Core/Rumble.h"
#include "Runtime/Online.h"
#include "Core/SplashScreen.h"
#include "Renderer/Impostor.h"
#include "Renderer/RenderStats.h"
#include "Renderer/Texture.h"
#include "RHI/Gfx.h"
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace Engine {

    Application::Application(const std::string& name) : Application([&] { WindowProps p; p.Title = name; return p; }()) {}

    Application::Application(const WindowProps& props) : m_Name(props.Title) {
        Profiler::SetThreadName("Main");   // the frame's thread: its scopes make the profiler's tree
        s_Instance = this;

        WindowProps wp = props;
        {   // the renderer: Vulkan when asked for and allowed (RHI/Gfx.h), else OpenGL
            std::vector<char*> argv;
            for (auto& a : s_Args) argv.push_back(const_cast<char*>(a.c_str()));
            const Gfx::Backend wanted = Gfx::ChooseBackend((int)argv.size(), argv.data(),
                props.PreferVulkan ? Gfx::Backend::Vulkan : Gfx::Backend::OpenGL);
            if (wanted == Gfx::Backend::Vulkan && !props.AllowVulkan) ENGINE_WARN("Vulkan was asked for, but this app draws with OpenGL only so far");
            Gfx::SetBackend(props.AllowVulkan ? wanted : Gfx::Backend::OpenGL);
        }
        if (props.Splash) {
            // The splash first, so something shows at once; the main window waits, hidden, until the first frame
            Splash::Show(props.SplashTitle.empty() ? props.Title : props.SplashTitle, props.SplashSubtitle);
            Splash::Report(0.02f, "Starting the graphics device");
            wp.StartHidden = true;
        }
        m_Window = std::make_unique<Window>(wp);
        Splash::Report(0.06f, "Starting the interface");
        m_ImGui = std::make_unique<ImGuiLayer>(m_Window->GetNativeWindow(), props.ImGuiViewports);
        Splash::Report(0.08f, "Loading");
    }

    Application::~Application() {
        Splash::Close();      // if the app ended before its first frame
        m_ImGui.reset();      // must go before the window: it needs the GL context
        m_Window.reset();
        s_Instance = nullptr;
    }

    void Application::SetCommandLineArgs(int argc, char** argv) { s_Args.assign(argv, argv + argc); }
    const std::vector<std::string>& Application::GetCommandLineArgs() { return s_Args; }

    void Application::SetTitle(const std::string& title) {
        m_Name = title;
        m_Window->SetTitle(title);
    }

    void Application::Run() {
        OnStart();
        Splash::Report(0.80f, "Preparing the first frame");   // the sky bake and the first draw: about a fifth of a start
        m_LastTime = glfwGetTime();
#ifdef __EMSCRIPTEN__
        // A browser calls us once per display frame (requestAnimationFrame); Run never returns, so the
        // application object must stay alive (EntryPoint.h keeps it)
        emscripten_set_main_loop_arg([](void* self) {
            Application* app = static_cast<Application*>(self);
            if (!app->Frame()) {
                app->Finish();
                emscripten_cancel_main_loop();
                ENGINE_INFO("The game has ended");
            }
        }, this, 0, true);
#else
        while (Frame()) {}
        Finish();
#endif
    }

    void Application::Finish() {
        if (m_Finished) return;
        m_Finished = true;
        OnShutdown();
        Online::Shutdown();            // pending stats stored, Steam shut down
        // Impostor bakes live in a static cache: let them go now, while the graphics device is up. Left to static
        // destruction, a bake's std::async future waited on a thread pool that is gone at exit (the Vulkan Game hung there)
        Impostors::Clear();
    }

    bool Application::ModalFrame(const std::function<void()>& ui) {
        if (m_Window->ShouldClose()) return false;
        Gfx::BeginFrame();
        Gfx::BindFramebuffer(0);
        Gfx::Viewport(0, 0, (int)m_Window->GetWidth(), (int)m_Window->GetHeight());
        ClearWindow();
        Input::BeginTextFrame();
        m_ImGui->Begin();
        ui();
        m_ImGui->End();
        Gfx::EndFrame();
        m_Window->OnUpdate();
        CrashHandler::Heartbeat();       // a paused script debugger is not a hang
        if (!m_Window->IsVisible()) { m_Window->Show(); Splash::Close(); }   // a pause in the very first frame
        return true;
    }

    bool Application::Frame() {
        if (!m_Running) return false;
        if (m_Window->ShouldClose()) {
            if (OnCloseRequested()) return false;
            m_Window->SetShouldClose(false);   // the app said no (it may ask the user first)
        }
        double now = glfwGetTime();
        float dt = (float)(now - m_LastTime);
        m_LastTime = now;

        // FPS counter in the title bar
        m_FpsTimer += dt;
        m_FrameCount++;
        if (m_FpsTimer >= 1.0 && m_ShowFpsInTitle) {
            m_Window->SetTitle(m_Name + " | " + std::to_string(m_FrameCount) + " FPS");
            m_FpsTimer = 0.0;
            m_FrameCount = 0;
        }

        RenderStats::Reset();
        Gfx::BeginFrame();             // (Vulkan: the window's image, this frame's command buffer)
        ClearWindow();

        Input::PollGamepads();         // one gamepad snapshot per frame for the app and its scripts
        Rumble::Update(dt);            // effects count down, the active pad's motors follow
        Online::Update(dt);            // Steam callbacks (the overlay), stats sent, achievement toasts age
        Input::BeginTextFrame();       // this frame's typing (text fields)
        { PROFILE_SCOPE("Update"); OnUpdate(dt); }

        {
            PROFILE_SCOPE("UI");
            m_ImGui->Begin();
            { PROFILE_SCOPE("Build"); OnImGui(); }
            { PROFILE_SCOPE("Draw"); m_ImGui->End(); }
        }

        { PROFILE_SCOPE("Swap"); Gfx::EndFrame(); m_Window->OnUpdate(); }
        Texture2D::EndFrame();
        if (!m_Window->IsVisible()) {   // the first frame is drawn: now the window can appear, and the splash go
            Splash::Report(1.0f, "Ready");
            m_Window->Show();
            Splash::Close();
        }
        if (!m_LoggedTextures) {        // after the first frame: what the start-up loaded
            m_LoggedTextures = true;
            ENGINE_INFO("Textures: {:.1f} MB on the GPU ({:.1f} MB of it compressed), {:.0f} ms making them", Texture2D::GpuBytes() / 1048576.0,
                Texture2D::CompressedBytes() / 1048576.0, Texture2D::LoadSeconds() * 1000.0);
        }
        Profiler::EndFrame();
        CrashHandler::Heartbeat();      // the hang watchdog sees the frame finish
        return m_Running;
    }

} // namespace Engine
namespace Engine {
    // The window cleared (OpenGL: colour and depth of the default framebuffer; Vulkan: its image)
    void Application::ClearWindow() {
        if (Gfx::IsGL()) { glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); return; }
        Gfx::BindFramebuffer(0);
        Gfx::Viewport(0, 0, (int)m_Window->GetWidth(), (int)m_Window->GetHeight());
        Gfx::ClearColor(0, glm::vec4(0.02f, 0.02f, 0.03f, 1.0f));
    }
}
