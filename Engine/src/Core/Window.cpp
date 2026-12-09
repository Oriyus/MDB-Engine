#include "Core/Window.h"
#include "Core/Log.h"
#include "RHI/Gfx.h"
#include "Core/CrashHandler.h"
#include "Core/Input.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <set>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <imm.h>
#pragma comment(lib, "imm32")
#endif
#include <glad/glad.h>      // must come before GLFW
#include <GLFW/glfw3.h>
#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif
#ifdef __EMSCRIPTEN__
#include <GLFW/emscripten_glfw3.h>
#include <emscripten/html5.h>
#endif

namespace Engine {
#ifndef __EMSCRIPTEN__
    namespace {
        bool GlDebugWanted() { const char* e = std::getenv("MDB_GL_DEBUG"); return e && *e && *e != '0'; }
        // The driver's messages: errors, warnings and performance notes (not the notifications), each text once
        void APIENTRY OnGlDebug(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei, const GLchar* message, const void*) {
            (void)source;
            if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) return;
            static std::set<std::string> seen;
            static std::mutex lock;
            std::lock_guard<std::mutex> g(lock);
            if (seen.size() > 500 || !seen.insert(message).second) return;
            const char* kind = type == GL_DEBUG_TYPE_ERROR ? "error" : type == GL_DEBUG_TYPE_PERFORMANCE ? "performance"
                             : type == GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR ? "undefined behaviour" : type == GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR ? "deprecated" : "note";
            if (type == GL_DEBUG_TYPE_ERROR || severity == GL_DEBUG_SEVERITY_HIGH) ENGINE_ERROR("GL {} ({}): {}", kind, id, message);
            else ENGINE_WARN("GL {} ({}): {}", kind, id, message);
        }
    }
#endif

#ifdef _WIN32
    // IME composition for game text fields (Input::SetImeCaret): while one wants it, the composition is read here and
    // handed to Input::SetPreedit (the field draws it), what is committed goes in as characters, and the system's
    // own composition window stays hidden. Otherwise every message goes on as usual (ImGui's text boxes).
    namespace {
        WNDPROC g_PrevProc = nullptr;
        std::u32string FromUtf16(const std::wstring& w) {
            std::u32string out;
            for (size_t i = 0; i < w.size(); i++) {
                uint32_t c = w[i];
                if (c >= 0xD800 && c < 0xDC00 && i + 1 < w.size()) { c = 0x10000 + ((c - 0xD800) << 10) + (w[i + 1] - 0xDC00); i++; }
                out.push_back(c);
            }
            return out;
        }
        std::string ToUtf8(const std::u32string& cps) {
            std::string s;
            for (char32_t c : cps) {
                if (c < 0x80) s += (char)c;
                else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 0x3F)); }
                else if (c < 0x10000) { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
                else { s += (char)(0xF0 | (c >> 18)); s += (char)(0x80 | ((c >> 12) & 0x3F)); s += (char)(0x80 | ((c >> 6) & 0x3F)); s += (char)(0x80 | (c & 0x3F)); }
            }
            return s;
        }
        std::wstring CompString(HIMC himc, DWORD which) {
            const LONG bytes = ImmGetCompositionStringW(himc, which, nullptr, 0);
            if (bytes <= 0) return {};
            std::wstring w((size_t)bytes / sizeof(wchar_t), L'\0');
            ImmGetCompositionStringW(himc, which, w.data(), (DWORD)bytes);
            return w;
        }
        LRESULT CALLBACK ImeProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
            float x, y, h;
            if (Input::ImeCaret(x, y, h)) {
                switch (msg) {
                case WM_IME_STARTCOMPOSITION: return 0;           // (no system composition window)
                case WM_IME_COMPOSITION: {
                    if (HIMC himc = ImmGetContext(hwnd)) {
                        if (lp & GCS_RESULTSTR) {
                            for (char32_t c : FromUtf16(CompString(himc, GCS_RESULTSTR)))
                                if (c >= 32) Input::QueueTextEvent(TextEvent{ (uint32_t)c, 0, 0 });
                            Input::SetPreedit("", 0);
                        }
                        if (lp & GCS_COMPSTR) {
                            const std::wstring comp = CompString(himc, GCS_COMPSTR);
                            const LONG cursor16 = (lp & GCS_CURSORPOS) ? ImmGetCompositionStringW(himc, GCS_CURSORPOS, nullptr, 0) : (LONG)comp.size();
                            const std::u32string cps = FromUtf16(comp.substr(0, (size_t)std::clamp<LONG>(cursor16, 0, (LONG)comp.size())));
                            Input::SetPreedit(ToUtf8(FromUtf16(comp)), (int)cps.size());
                        }
                        ImmReleaseContext(hwnd, himc);
                    }
                    return 0;
                }
                case WM_IME_ENDCOMPOSITION: Input::SetPreedit("", 0); return 0;
                case WM_IME_CHAR: return 0;                       // (results are queued above)
                default: break;
                }
            }
            return CallWindowProcW(g_PrevProc, hwnd, msg, wp, lp);
        }
        // the candidate list (and a composition window, should the IME show one anyway) by the caret
        void PlaceIme(GLFWwindow* window) {
            static float lastX = -1e9f, lastY = -1e9f;
            float x, y, h;
            if (!Input::ImeCaret(x, y, h)) { lastX = lastY = -1e9f; return; }
            if (std::abs(x - lastX) < 0.5f && std::abs(y - lastY) < 0.5f) return;
            lastX = x; lastY = y;
            HWND hwnd = glfwGetWin32Window(window);
            if (HIMC himc = ImmGetContext(hwnd)) {
                COMPOSITIONFORM cf = {};
                cf.dwStyle = CFS_FORCE_POSITION;
                cf.ptCurrentPos = POINT{ (LONG)x, (LONG)y };
                ImmSetCompositionWindow(himc, &cf);
                CANDIDATEFORM cand = {};
                cand.dwStyle = CFS_EXCLUDE;
                cand.ptCurrentPos = POINT{ (LONG)x, (LONG)(y + h) };
                cand.rcArea = RECT{ (LONG)x, (LONG)y, (LONG)x + 1, (LONG)(y + h) };
                ImmSetCandidateWindow(himc, &cand);
                ImmReleaseContext(hwnd, himc);
            }
        }
    }
#endif

    static void GLFWErrorCallback(int error, const char* description) {
#ifdef __EMSCRIPTEN__
        if (error == 0) return;      // the browser port's warnings about window features a page doesn't have
#endif
        ENGINE_ERROR("GLFW error ({}): {}", error, description);
    }

    Window::Window(const WindowProps& props) : m_Data(props) {
        ENGINE_INFO("Creating window '{}' ({}x{})", props.Title, props.Width, props.Height);

        glfwSetErrorCallback(GLFWErrorCallback);
        if (!glfwInit()) {
            ENGINE_ERROR("Failed to initialize GLFW");
            std::abort();
        }

#ifdef __EMSCRIPTEN__
        // WebGL2 (OpenGL ES 3.0) on the page's canvas, at the display's pixel density
        // (the WebGL version comes from the link flags: -sMIN/MAX_WEBGL_VERSION=2)
        glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_ES_API);
        glfwWindowHint(GLFW_SCALE_FRAMEBUFFER, GLFW_TRUE);
#endif
        glfwWindowHint(GLFW_VISIBLE, props.StartHidden ? GLFW_FALSE : GLFW_TRUE);

        // Vulkan (RHI/Vulkan): a window without a GL context, the device started on it; OpenGL if that fails
        if (Gfx::IsVulkan()) {
            glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
            m_Window = glfwCreateWindow((int)props.Width, (int)props.Height, props.Title.c_str(), nullptr, nullptr);
            std::string error;
            if (m_Window && Gfx::InitVulkan(m_Window, props.VSync, error)) {
                Gfx::InstallGLStubs();   // code not ported to the RHI yet calls GL: harmless now
                ENGINE_INFO("Renderer: Vulkan ({})", Gfx::DeviceName());
                CrashHandler::SetContext("GPU", Gfx::DeviceName() + ", Vulkan");
            }
            else {
                ENGINE_WARN("Vulkan didn't start ({}): OpenGL instead", error);
                if (m_Window) glfwDestroyWindow(m_Window);
                m_Window = nullptr;
                Gfx::SetBackend(Gfx::Backend::OpenGL);
                glfwDefaultWindowHints();
                glfwWindowHint(GLFW_VISIBLE, props.StartHidden ? GLFW_FALSE : GLFW_TRUE);
            }
        }
#ifndef __EMSCRIPTEN__
        if (Gfx::IsGL()) {
            glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
            glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
            glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
            if (GlDebugWanted()) glfwWindowHint(GLFW_OPENGL_DEBUG_CONTEXT, GLFW_TRUE);
        }
#endif
        if (!m_Window) m_Window = glfwCreateWindow((int)props.Width, (int)props.Height,
            props.Title.c_str(), nullptr, nullptr);
        if (!m_Window) {
            ENGINE_ERROR("Failed to create GLFW window (does your GPU support OpenGL 4.5?)");
            std::abort();
        }

        if (Gfx::IsGL()) glfwMakeContextCurrent(m_Window);
#ifdef __EMSCRIPTEN__
        // The canvas fills the browser window and follows its size (Game/web/shell.html styles it full window)
        emscripten_glfw_make_canvas_resizable(m_Window, "window", nullptr);
#endif

        if (Gfx::IsGL()) {
        if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
            ENGINE_ERROR("Failed to initialize glad");
            std::abort();
        }

        ENGINE_INFO("OpenGL vendor:   {}", (const char*)glGetString(GL_VENDOR));
        ENGINE_INFO("OpenGL renderer: {}", (const char*)glGetString(GL_RENDERER));
        ENGINE_INFO("OpenGL version:  {}", (const char*)glGetString(GL_VERSION));
#ifndef __EMSCRIPTEN__
        if (GlDebugWanted()) {                   // MDB_GL_DEBUG=1: the driver's own errors and warnings, in the log
            glEnable(GL_DEBUG_OUTPUT);
            glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
            glDebugMessageCallback(OnGlDebug, nullptr);
            ENGINE_INFO("OpenGL debug output on (MDB_GL_DEBUG): each message is logged once");
        }
#endif
        CrashHandler::SetContext("GPU", std::string((const char*)glGetString(GL_RENDERER)) + ", OpenGL " + (const char*)glGetString(GL_VERSION));
        }

        // Lets callbacks find our Window object
        glfwSetWindowUserPointer(m_Window, this);

        glfwSetFramebufferSizeCallback(m_Window, [](GLFWwindow* w, int width, int height) {
            auto* self = static_cast<Window*>(glfwGetWindowUserPointer(w));
            self->m_Data.Width = (uint32_t)width;
            self->m_Data.Height = (uint32_t)height;
            if (Gfx::IsGL()) glViewport(0, 0, width, height);
            });

        // Typing for text fields (Input::TextEvents). Installed before ImGui's backend, which calls these too.
        glfwSetCharCallback(m_Window, [](GLFWwindow*, unsigned int codepoint) {
            if (codepoint >= 32 && codepoint != 127) Input::QueueTextEvent(TextEvent{ codepoint, 0, 0 });
            });
        glfwSetKeyCallback(m_Window, [](GLFWwindow*, int key, int, int action, int mods) {
            if (action == GLFW_PRESS || action == GLFW_REPEAT) Input::QueueTextEvent(TextEvent{ 0, key, mods });
            });
#ifdef _WIN32
        // (before ImGui's backend, which hooks the window procedure too and calls this one)
        g_PrevProc = (WNDPROC)SetWindowLongPtrW(glfwGetWin32Window(m_Window), GWLP_WNDPROC, (LONG_PTR)&ImeProc);
#endif

        Gfx::SetDepthTest(true);
        Gfx::SetCull(Gfx::Cull::Back);
        SetVSync(props.VSync);

        // The framebuffer can differ from the requested size (display scaling): use the real one
        int fbw = 0, fbh = 0;
        glfwGetFramebufferSize(m_Window, &fbw, &fbh);
        m_Data.Width = (uint32_t)fbw;
        m_Data.Height = (uint32_t)fbh;
        Gfx::Viewport(0, 0, fbw, fbh);

        // Always created windowed, then switched: that way there is a windowed size to return to
        m_Data.Fullscreen = false;
#ifdef __EMSCRIPTEN__
        return;   // a page fills the browser window already; full screen needs a click or key from the player (F11)
#endif
        if (props.Maximized) glfwMaximizeWindow(m_Window);   // GLFW sizes a hidden window to the work area by hand
        if (props.Fullscreen) {
            if (props.StartHidden) m_PendingFullscreen = true; // switching the monitor would show it
            else SetFullscreen(true);
        }
    }

    void Window::Show() {
        if (IsVisible()) return;
        glfwShowWindow(m_Window);                           // and focuses it (GLFW_FOCUS_ON_SHOW)
        if (m_PendingFullscreen) { m_PendingFullscreen = false; SetFullscreen(true); }
    }

    bool Window::IsVisible() const {
#ifdef __EMSCRIPTEN__
        return true;                                       // the page's canvas
#else
        return glfwGetWindowAttrib(m_Window, GLFW_VISIBLE) != 0;
#endif
    }

    void Window::SetFullscreen(bool fullscreen) {
#ifdef __EMSCRIPTEN__
        // The browser's full screen (it allows it only from a key press or click, which is how F11 / the menu ask)
        m_Data.Fullscreen = emscripten_glfw_is_window_fullscreen(m_Window);
        if (fullscreen == m_Data.Fullscreen) return;
        if (fullscreen) emscripten_glfw_request_fullscreen(m_Window, false, true);
        else emscripten_exit_fullscreen();
        m_Data.Fullscreen = fullscreen;
        return;
#endif
        if (fullscreen == m_Data.Fullscreen) return;
        if (fullscreen) {
            // Remember the normal (restored) rect; a maximized window is maximized again on the way back
            m_WindowedMaximized = glfwGetWindowAttrib(m_Window, GLFW_MAXIMIZED) != 0;
            if (m_WindowedMaximized) glfwRestoreWindow(m_Window);
            glfwGetWindowPos(m_Window, &m_WindowedX, &m_WindowedY);
            glfwGetWindowSize(m_Window, &m_WindowedW, &m_WindowedH);
            GLFWmonitor* monitor = glfwGetPrimaryMonitor();
            const GLFWvidmode* mode = glfwGetVideoMode(monitor);
            glfwSetWindowMonitor(m_Window, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
        }
        else {
            glfwSetWindowMonitor(m_Window, nullptr, m_WindowedX, m_WindowedY, m_WindowedW, m_WindowedH, 0);
            if (m_WindowedMaximized) glfwMaximizeWindow(m_Window);
        }
        m_Data.Fullscreen = fullscreen;
        SetVSync(m_Data.VSync);     // some drivers drop the swap interval on a mode change
    }

    Window::~Window() {
        Gfx::Shutdown();
        glfwDestroyWindow(m_Window);
        glfwTerminate();
    }

    void Window::OnUpdate() {
#ifdef _WIN32
        PlaceIme(m_Window);
#endif
#ifndef __EMSCRIPTEN__
        if (Gfx::IsGL()) glfwSwapBuffers(m_Window);   // (Vulkan presents in Gfx::EndFrame; a browser shows the canvas when the frame callback returns)
#endif
        glfwPollEvents();
    }

    bool Window::ShouldClose() const {
        return glfwWindowShouldClose(m_Window);
    }

    void Window::SetShouldClose(bool close) { glfwSetWindowShouldClose(m_Window, close ? GLFW_TRUE : GLFW_FALSE); }

    void Window::SetTitle(const std::string& title) {
        glfwSetWindowTitle(m_Window, title.c_str());
    }

    void Window::SetVSync(bool enabled) {
        if (Gfx::IsVulkan()) Gfx::SetVSync(enabled);
        else glfwSwapInterval(enabled ? 1 : 0);
        m_Data.VSync = enabled;
    }

} // namespace Engine