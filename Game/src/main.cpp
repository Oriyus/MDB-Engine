// The standalone game: plays one scene full screen (or in a window) with no editor.
//
// The game is a project (a folder with project.json and Assets/, see Core/Project.h). Settings come from
// project.json, and the command line can override them:
//   Game.exe [--project <folder>] [--scene <file in Assets/Scenes>] [--fullscreen | --windowed] [--width N]
//            [--height N] [--no-vsync] [--quit-after <seconds>] [--save-dir <folder>] [--settings <file>]
// Save slots go to %APPDATA%/<title>/Saves unless --save-dir says otherwise, and the player's settings (volumes)
// to %APPDATA%/<title>/settings.json (with --save-dir: settings.json in that folder; --settings names the file).
// Where things are: a packaged game (File > Build Game in the editor, or the package_game target) has
// project.json, Assets and EngineAssets next to the exe. Otherwise (running from the build) the project is
// --project or the source tree's Examples, and the engine files are the source tree's EngineAssets.
//
// Keys: Esc pauses (a menu with Resume / Settings / Restart / Quit buttons, worked by mouse, arrows + Enter or the
// pad's D-pad / stick + A; Esc, R and Q work too; Settings has an Audio tab, a volume slider and mute per bus,
// and a Controls tab that rebinds the input actions for keyboard / mouse and gamepad; both saved in settings.json),
// F11 or Alt+Enter toggles full screen.
// Everything else belongs to the game's scripts.

#include "Core/Application.h"
#include "Core/Env.h"
#include "Core/Mounts.h"
#include "Core/EntryPoint.h"
#include "Core/Input.h"
#include "Core/Rumble.h"
#include "Core/InputMap.h"
#include "Core/Log.h"
#include "Core/CrashHandler.h"
#include "Core/Profiler.h"
#include "Core/ProfilerOverlay.h"
#include "Core/Project.h"
#include "Renderer/Camera.h"
#include "Renderer/SceneRenderer.h"
#include "Renderer/FlickerMeter.h"
#include "Renderer/Thumbnail.h"
#include "RHI/Gfx.h"
#include "Renderer/MapBake.h"
#include "Scene/Scene.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/SceneSerializer.h"
#include "Physics/PhysicsWorld.h"
#include "Scripting/ScriptEngine.h"
#include "Runtime/ResourceLibrary.h"
#include "Runtime/GameSession.h"
#include "Runtime/GameUI.h"
#include "Runtime/UILayout.h"
#include "Runtime/Localization.h"
#include "Runtime/Subtitles.h"
#include "Runtime/Online.h"
#include "Core/SettingsFile.h"
#include "Audio/AudioEngine.h"

#include <glad/glad.h>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <cstdlib>
#include <string>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace fs = std::filesystem;

namespace {

    struct GameConfig {
        std::string AssetDir;                 // the project's Assets: absolute, with a trailing slash
        std::string EngineDir;                // the engine's files (shaders, Scripts/Lib): the same
        std::string Scene = "main.json";      // in Assets/Scenes
        Engine::WindowProps Window;
        float QuitAfter = 0.0f;               // test hook: close after this many seconds (0 = never)
        std::string SaveDir;                  // save slots: %APPDATA%/<title>/Saves unless --save-dir is given
        std::string SettingsFile;             // the player's settings: %APPDATA%/<title>/settings.json (see the top)
        std::string CrashDir;                 // crash and hang reports: %APPDATA%/<title>/Crashes (Core/CrashHandler)
        Engine::VideoSettings Video;          // the player's video settings (settings.json "video"), window ones applied below
        bool FullscreenArg = false, VSyncArg = false;   // --fullscreen / --windowed / --no-vsync win over saved settings
        std::string FontRegular, FontBold, FontCjk, FontRtl;   // the project's UI fonts (full paths; empty: the engine's)
        Engine::LoadingScreen Loading;        // project.json "loadingScreen"
        Engine::OnlineOptions Online;         // project.json "online" (Steam, cloud saves)
        std::string ProjectRoot;              // the project folder (online.steamDll is relative to it)
        std::string OnlineDir;                // the local online backend: %APPDATA%/<title>/Online
        std::string UserModDir;               // players' mods: %APPDATA%/<title>/Mods (only with project.json "mods")
        bool Mods = false;
        bool Packaged = false;                // project.json is next to the exe (a built game)
    };

    GameConfig LoadConfig() {
        const auto& args = Engine::Application::GetCommandLineArgs();
        GameConfig c;
        c.Window.Title = "MDB Game";
        c.Window.AllowVulkan = true;           // --vulkan / MDB_RENDERER=vulkan (RHI/Gfx.h)

        // The project: --project, else project.json next to the executable (a packaged game), else the
        // source tree's Examples. The engine files: EngineAssets next to the executable, else the source tree's.
        std::error_code ec;
#ifdef __EMSCRIPTEN__
        const fs::path exeDir = "/game";        // the web page unpacks game.pak there (Game/web/shell.html)
#else
        const fs::path exeDir = args.empty() ? fs::current_path(ec) : fs::absolute(args[0], ec).parent_path();
#endif
        std::string projectDir;
        for (size_t i = 1; i + 1 < args.size(); i++) if (args[i] == "--project") projectDir = args[i + 1];
        if (projectDir.empty()) projectDir = Engine::Project::IsProject(Engine::Project::PathString(exeDir)) ? Engine::Project::PathString(exeDir) : std::string(EXAMPLES_DIR);
        c.Packaged = projectDir == Engine::Project::PathString(exeDir);
        Engine::Project project;
        std::string error;
        if (!Engine::Project::Load(projectDir, project, &error)) {
            LOG_WARN("{} - using defaults", error);
            project.Root = Engine::Project::Normalize(projectDir);
        }
        c.AssetDir = project.AssetDir();
        c.EngineDir = fs::is_directory(exeDir / "EngineAssets" / "Shaders", ec) ? Engine::Project::Normalize(Engine::Project::PathString(exeDir / "EngineAssets"))
                                                                                   : std::string(ENGINE_ASSET_DIR);
        c.Window.Title = project.Title;
        c.Scene = project.Scene;
        c.Window.Width = project.Width;
        c.Window.Height = project.Height;
        c.Window.Fullscreen = project.Fullscreen;
        c.Window.VSync = project.VSync;
        c.Loading = project.Loading;
        c.Online = project.Online;
        c.ProjectRoot = project.Root;
        c.Mods = project.Mods;
        if (!project.FontRegular.empty()) c.FontRegular = c.AssetDir + project.FontRegular;   // project.json "fonts"
        if (!project.FontBold.empty()) c.FontBold = c.AssetDir + project.FontBold;
        if (!project.FontCjk.empty()) c.FontCjk = c.AssetDir + project.FontCjk;
        if (!project.FontRtl.empty()) c.FontRtl = c.AssetDir + project.FontRtl;
        LOG_INFO("Project: {} ({})  Engine files: {}", project.Title, project.Root, c.EngineDir);

        for (size_t i = 1; i < args.size(); i++) {
            const std::string& a = args[i];
            const bool hasValue = i + 1 < args.size();
            if (a == "--project" && hasValue) i++;       // read above
            else if (a == "--scene" && hasValue) c.Scene = args[++i];
            else if (a == "--fullscreen") { c.Window.Fullscreen = true; c.FullscreenArg = true; }
            else if (a == "--windowed") { c.Window.Fullscreen = false; c.FullscreenArg = true; }
            else if (a == "--no-vsync") { c.Window.VSync = false; c.VSyncArg = true; }   // uncapped frame rate (benchmarks)
            else if (a == "--width" && hasValue) c.Window.Width = (uint32_t)std::stoul(args[++i]);
            else if (a == "--height" && hasValue) c.Window.Height = (uint32_t)std::stoul(args[++i]);
            else if (a == "--quit-after" && hasValue) c.QuitAfter = std::stof(args[++i]);
            else if (a == "--save-dir" && hasValue) c.SaveDir = args[++i];
            else if (a == "--settings" && hasValue) c.SettingsFile = args[++i];
            else if (a == "--vulkan" || a == "--opengl") {}   // the renderer (Application, Gfx::ChooseBackend)
            else LOG_WARN("Unknown argument '{}'", a);
        }
        // %APPDATA%/<title> (the title without characters Windows refuses in names): saves, settings, crash reports
        std::string title;
        for (char ch : c.Window.Title) if (std::string("<>:\"/\\|?*").find(ch) == std::string::npos) title += ch;
        if (title.empty()) title = "MDB Game";
#ifdef __EMSCRIPTEN__
        const fs::path root = fs::path("/persist") / title;   // IndexedDB, kept by the browser per site
#else
        const std::string userData = Engine::UserDataDir();   // %APPDATA% (Windows), ~/.local/share (Linux)
        const fs::path root = !userData.empty() ? fs::u8path(userData) / title : exeDir;
#endif
        c.CrashDir = (root / "Crashes").generic_string();
        c.OnlineDir = (root / "Online").generic_string();
        c.UserModDir = (root / "Mods").generic_string();
        if (c.SaveDir.empty()) {
            c.SaveDir = (root / "Saves").generic_string();
            if (c.SettingsFile.empty()) c.SettingsFile = (root / "settings.json").generic_string();
        }
        else c.OnlineDir = (fs::path(c.SaveDir) / "Online").generic_string();   // --save-dir: kept apart with the saves
        if (c.SettingsFile.empty()) c.SettingsFile = (fs::path(c.SaveDir) / "settings.json").generic_string();   // --save-dir given

        // The player's video settings, read before the window opens so it opens as they left it. The project's
        // full screen / vsync are the defaults; the command line wins over both (and is not saved unless changed).
        c.Video.Fullscreen = c.Window.Fullscreen;
        c.Video.VSync = c.Window.VSync;
        c.Video.Renderer = project.Renderer;   // project.json "renderer": the default graphics API
        const Engine::VideoSettings fromProject = c.Video;
        if (Engine::LoadVideoSettings(c.SettingsFile, c.Video)) {
            if (c.FullscreenArg) c.Video.Fullscreen = fromProject.Fullscreen;
            if (c.VSyncArg) c.Video.VSync = fromProject.VSync;
            c.Window.Fullscreen = c.Video.Fullscreen;
            c.Window.VSync = c.Video.VSync;
        }
        // The renderer: --vulkan / --opengl / MDB_RENDERER win (Gfx::ChooseBackend), else the player's choice, else the project's
#ifndef __EMSCRIPTEN__
        c.Window.PreferVulkan = c.Video.Renderer == "vulkan";
#endif
        return c;
    }

} // namespace

// The game also hosts video.* for scripts (Engine::VideoHost): an options menu made in Lua changes the window and
// the renderer through it, and the player's choices are saved in settings.json ("video").
class GameApp : public Engine::Application, public Engine::VideoHost {
public:
    explicit GameApp(GameConfig cfg) : Application(cfg.Window), m_Cfg(std::move(cfg)) {
        m_ShowFpsInTitle = false;
    }

    void OnStart() override {
        using namespace Engine;
        ImGui::GetIO().IniFilename = nullptr;    // no imgui.ini next to a shipped game
        CrashHandler::SetReportDir(m_Cfg.CrashDir);
        CrashHandler::SetContext("Game", m_Cfg.Window.Title);
        if (const std::string prev = CrashHandler::PreviousCrash(); !prev.empty())
            LOG_WARN("The game stopped unexpectedly last time; the report is {}", prev);
        glClearColor(0.02f, 0.02f, 0.03f, 1.0f);   // only visible if the scene can't be shown
        m_Fonts = LoadGameFonts(m_Cfg.FontRegular, m_Cfg.FontBold, m_Cfg.AssetDir, m_Cfg.FontCjk, m_Cfg.FontRtl);
        if (const char* v = std::getenv("MDB_PROFILER_OVERLAY"); v && std::string(v) == "1") SetProfilerOverlay(true);

        m_Resources = std::make_unique<ResourceLibrary>(m_Cfg.AssetDir, m_Cfg.EngineDir);
        m_Renderer = std::make_unique<SceneRenderer>(m_Cfg.EngineDir, m_Cfg.AssetDir, GetWindow().GetWidth(), GetWindow().GetHeight());
        m_Renderer->SetGeometryNamer([this](const std::shared_ptr<Renderable>& g) { return m_Resources->Registry().GeometryName(g); });
        m_Session = std::make_unique<GameSession>(m_Scene, m_Cfg.AssetDir, m_Cfg.EngineDir, m_Resources->Registry());
        m_Session->Scripts().SetUIFonts(m_Fonts.Bold, m_Fonts.Regular);   // ui.label measures with them
        m_Session->SetLoadingScreen(m_Cfg.Loading);
        m_Menu.SetFonts(m_Fonts.Bold, m_Fonts.Regular);
        if (LoadAudioMix(m_Cfg.SettingsFile, m_SavedMix)) m_Session->Audio().SetMix(m_SavedMix);   // the player's volumes
        else m_SavedMix = m_Session->Audio().GetMix();
        nlohmann::json bindings;                 // ... and controls (applied when the scripts start)
        if (LoadInputBindings(m_Cfg.SettingsFile, bindings)) m_Session->Scripts().SetInputOverrides(bindings);
        {   // the player's vibration setting (settings.json "rumble")
            nlohmann::json r;
            if (Engine::ReadSettingsSection(m_Cfg.SettingsFile, "rumble", r) && r.is_boolean()) Engine::Rumble::SetEnabled(r.get<bool>());
            m_SavedRumble = Engine::Rumble::Enabled();
        }
        // ... and accessibility (subtitles, colour vision, reduced motion: settings.json "accessibility")
        LoadAccessibility(m_Cfg.SettingsFile, m_SavedAccess);
        m_Session->Scripts().SetAccessibility(m_SavedAccess, false);
        m_Video = m_SavedVideo = m_Cfg.Video;   // ... and video (the window already opened with it)
        // ... the online services (project.json "online", Runtime/Online): Steam when the game asks for it and it starts,
        // else the local backend. Before the language, which follows Steam's when the player hasn't chosen one.
        // Test hooks: MDB_STEAM=1|0, MDB_STEAM_APPID, MDB_STEAM_DLL (fake = the test stand-in), MDB_ONLINE_DIR, MDB_LOCAL_CLOUD=1.
        {
            Online::Options o;
            o.Steam = m_Cfg.Online.Steam;
            if (const char* v = std::getenv("MDB_STEAM")) o.Steam = std::string(v) == "1";
            o.AppId = m_Cfg.Online.AppId;
            if (const char* v = std::getenv("MDB_STEAM_APPID")) o.AppId = (uint32_t)std::strtoul(v, nullptr, 10);
            if (!m_Cfg.Online.SteamDll.empty()) o.Dll = (fs::u8path(m_Cfg.ProjectRoot) / fs::u8path(m_Cfg.Online.SteamDll)).generic_string();
            else o.Dll = m_Cfg.ProjectRoot + "Steam/steam_api64.dll";
            o.RestartViaSteam = m_Cfg.Online.RestartViaSteam && m_Cfg.Packaged;
            o.SetAppIdEnv = !m_Cfg.Packaged;    // a development run has no steam_appid.txt next to Game.exe
            o.LocalDir = m_Cfg.OnlineDir;
            if (const char* v = std::getenv("MDB_ONLINE_DIR"); v && *v) o.LocalDir = v;
            o.LocalCloud = [] { const char* v = std::getenv("MDB_LOCAL_CLOUD"); return v && std::string(v) == "1"; }();
            o.AssetDir = m_Cfg.AssetDir;
            o.Toasts = m_Cfg.Online.Toasts;
            if (Online::Init(o) == Online::InitResult::Restart) {
                m_Error = "Starting through Steam...";
                Close();
                return;
            }
            Online::SetCloudSaves(m_Cfg.Online.CloudSaves);
        }
        // ... DLC and mods (Core/Mounts), before anything is loaded: <game>/DLC/* (a DLC's mod.json may name the Steam
        // app id the player must own), and with project.json "mods" <game>/Mods/* and the player's %APPDATA%/<title>/Mods/*.
        // MDB_MOUNT=<folder>[;...] mounts more (tests; relative = to the project).
        {
            static auto owned = [](uint32_t app) { return Online::DlcInstalled(app); };
            Mounts::MountFolders(m_Cfg.ProjectRoot + "DLC", "dlc", +owned);
            if (m_Cfg.Mods) {
                Mounts::MountFolders(m_Cfg.ProjectRoot + "Mods", "mod");
                Mounts::MountFolders(m_Cfg.UserModDir, "mod");
            }
            if (const char* v = std::getenv("MDB_MOUNT"); v && *v) Mounts::MountList(v, m_Cfg.ProjectRoot);
        }
        // ... and the language (before any script starts): the player's choice, else the system's if the game has it,
        // else the project's default (Runtime/Localization). MDB_LANGUAGE=<code> overrides (tests, screen captures).
        {
            Localization& loc = Localization::Get();
            loc.Load(m_Cfg.AssetDir);
            nlohmann::json j;
            if (ReadSettingsSection(m_Cfg.SettingsFile, "language", j) && j.is_string()) m_SavedLanguage = j.get<std::string>();
            std::string lang = m_SavedLanguage;
            if (const char* e = std::getenv("MDB_LANGUAGE")) lang = e;
            if ((lang.empty() || !loc.Has(lang)) && !Online::LanguageCode().empty()) lang = loc.Match(Online::LanguageCode());   // Steam's
            if (lang.empty() || !loc.Has(lang)) lang = loc.Match(Localization::SystemLocale());
            if (!lang.empty()) loc.SetLanguage(lang);
            m_ChosenLanguage = m_SavedLanguage;
        }
        m_Session->Scripts().SetVideo(this);
        m_Session->Scripts().SetSettingsFile(m_Cfg.SettingsFile);   // prefs.* (the game's own options)

        SceneSettings settings;
        m_Renderer->GatherSettings(settings);    // defaults for anything the file leaves out
        const std::string path = m_Cfg.AssetDir + "Scenes/" + m_Cfg.Scene;
        if (!SceneSerializer(m_Scene, m_Resources->Registry(), &m_Session->Prefabs()).Load(path, &settings)) {
            m_Error = "Could not load Scenes/" + m_Cfg.Scene;
            return;
        }
        ApplyLevelSettings(settings);
        m_Session->Physics().SetGravity(settings.Gravity);

        // Used only if the scene has no Camera entity: the view the level was saved with
        m_FallbackCamera.Position = settings.CameraPosition;
        m_FallbackCamera.FocusDistance = settings.CameraFocusDistance;
        m_FallbackCamera.SetOrientation(settings.CameraYaw, settings.CameraPitch);

        m_Session->SetSaveDirectory(m_Cfg.SaveDir);
        m_Session->SetThumbnailSource([this](std::vector<uint8_t>& px, int& tw, int& th, int maxWidth) {   // save-game thumbnails (320 wide), screen reads
            return m_Renderer && Engine::ReadTextureScaled(m_Renderer->GetOutput(), m_Renderer->GetWidth(), m_Renderer->GetHeight(), maxWidth, px, tw, th);
        });
        m_Session->Scripts().SetMapBaker([this](const std::string& file, const glm::vec2& c, float size, int px) {   // minimap.bake{}
            return m_Renderer ? Engine::BakeLevelMap(*m_Renderer, m_Scene, file, c, size, px) : std::string("no renderer");
        });
        // Test hook MDB_TEST_SCRIPT=Scripts/x.lua: an entity "Test" running that script, as in the editor (on the web,
        // ?MDB_TEST_SCRIPT=... runs the same tests in a browser)
        if (const char* ts = std::getenv("MDB_TEST_SCRIPT"); ts && *ts)
            m_Scene.CreateEntity("Test").Add<Engine::ScriptComponent>().Path = ts;
        m_Session->NewGame(m_Cfg.Scene);       // a restart goes back to this level as it loaded
        m_Session->Start();
        m_SavedInput = m_Session->Scripts().InputOverrides();   // what applied of the file (stale entries dropped)
        m_Running = true;
        // Test hook: start paused on a page of the menu (screen captures of it): pause, audio or controls
        if (const char* page = std::getenv("MDB_PAUSE_MENU")) {
            const std::string p = page;
            m_Paused = true;
            if (p == "audio" || p == "controls" || p == "accessibility" || p == "video") {
                m_MenuPage = MenuPage::Settings;
                m_SettingsTab = p == "controls" ? 1 : p == "accessibility" ? 2 : p == "video" ? 3 : 0;
            }
        }
        LOG_INFO("Playing {} (saves in {})", m_Cfg.Scene, m_Cfg.SaveDir);
    }

    // ---- video settings (Engine::VideoHost, for video.* in scripts)
    Engine::VideoSettings GetVideo() const override { return m_Video; }

    void SetVideo(const Engine::VideoSettings& video) override {
        m_Video = video;
        ApplyVideo();
        m_VideoSaveIn = 1.0f;          // written a second after the last change (a slider being dragged)
    }

    // A level's own render settings go in first, then the player's video settings switch off what they don't want
    void ApplyLevelSettings(const Engine::SceneSettings& s) {
        m_Renderer->ApplySettings(s);
        m_LevelLook = { s.Post.AOEnabled, s.Post.BloomEnabled, s.Shadows.Enabled, s.VolumetricFog.Enabled, s.Post.Exposure };
        ApplyVideo();
    }

    void ApplyVideo() {
        Engine::Window& w = GetWindow();
        if (w.IsFullscreen() != m_Video.Fullscreen) w.SetFullscreen(m_Video.Fullscreen);
        if (w.IsVSync() != m_Video.VSync) w.SetVSync(m_Video.VSync);
        if (!m_Renderer) return;
        Engine::PostSettings& p = m_Renderer->Post;
        p.AOEnabled = m_LevelLook.AO && m_Video.AmbientOcclusion;
        p.BloomEnabled = m_LevelLook.Bloom && m_Video.Bloom;
        p.TAA = m_Video.AntiAliasing == 2;
        p.FXAA = m_Video.AntiAliasing >= 1;        // FXAA is what runs when TAA is off
        p.Exposure = m_LevelLook.Exposure * m_Video.Brightness;
        m_Renderer->Shadows().Enabled = m_LevelLook.Shadows && m_Video.Shadows;
        m_Renderer->VolFog.Enabled = m_LevelLook.Fog && m_Video.VolumetricFog;
        m_Renderer->RenderScale = m_Video.RenderScale;
        m_Renderer->Dynamic.Enabled = m_Video.DynamicResolution;
        m_Renderer->Dynamic.TargetMs = 1000.0f / (float)std::max(m_Video.TargetFps, 1);
        m_Renderer->Dynamic.MaxScale = m_Video.RenderScale;
        m_Renderer->Dynamic.MinScale = std::min(0.6f, m_Renderer->Dynamic.MaxScale);
        // Test hooks (the renderer only: never saved): MDB_RENDER_SCALE=0.5..1, MDB_DYNAMIC_RESOLUTION=<target fps>
        if (const char* v = std::getenv("MDB_RENDER_SCALE")) m_Renderer->RenderScale = m_Renderer->Dynamic.MaxScale = std::clamp((float)std::atof(v), 0.5f, 1.0f);
        if (const char* v = std::getenv("MDB_DYNAMIC_RESOLUTION")) {
            m_Renderer->Dynamic.Enabled = true;
            m_Renderer->Dynamic.TargetMs = 1000.0f / std::clamp((float)std::atof(v), 10.0f, 500.0f);
        }
    }

    void SaveVideo() {
        m_VideoSaveIn = 0.0f;
        if (m_Video != m_SavedVideo && Engine::SaveVideoSettings(m_Cfg.SettingsFile, m_Video)) m_SavedVideo = m_Video;
    }

    void OnUpdate(float dt) override {
        using namespace Engine;
        if (m_VideoSaveIn > 0.0f && (m_VideoSaveIn -= dt) <= 0.0f) SaveVideo();
        CrashHandler::SetContext("Scene", m_Session->CurrentLevel());
        dt = std::min(dt, 0.1f);     // a long hitch (window drag, environment bake) shouldn't fling the game
#ifdef __EMSCRIPTEN__
        if (++m_Frames == 2) EM_ASM({ if (Module.gameReady) Module.gameReady(); });   // a frame is up: hide the loader
#endif
        m_Time += dt;
        if (m_Cfg.QuitAfter > 0.0f && m_Time >= m_Cfg.QuitAfter) Close();
        // Settings > Controls waiting for a key / button: every key goes to it, not to the shell
        const bool binding = UpdateCapture();

        // ---- the few keys the game shell keeps for itself
        const bool alt = Input::IsKeyDown(342) || Input::IsKeyDown(346);   // left / right Alt
        // The gamepad's Start works like Esc, and B backs out of the menu (only while paused: in play B is the game's)
        const GamepadState& pad = Input::Gamepad();
        // Which device was used last decides whether the pause menu shows its focus ring at once
        if (pad.Connected) {
            for (bool b : pad.Buttons) m_PadLast = m_PadLast || b;
            for (int a = 0; a < Pad::LT; a++) m_PadLast = m_PadLast || std::abs(pad.Axes[a]) > 0.5f;
        }
        if (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f) m_PadLast = false;
        const bool start = PadEdge(pad.Connected && pad.Buttons[Pad::Start], m_StartDown);
        const bool back = PadEdge(pad.Connected && pad.Buttons[Pad::B], m_BDown) && m_Paused;
        // A script text field with the keyboard (ui.input) owns Escape: it cancels the typing, not the game
        const bool typing = m_Running && !m_Paused && m_Session->Scripts().WantsKeyboard();
        // ... and a closable script panel (inventory, a shop) takes it as Back (pad Start still pauses)
        const bool uiBack = m_Running && !m_Paused && m_Session->Scripts().WantsBack();
        const bool escKey = Edge(Key::Escape, m_EscDown) && !typing && !uiBack;
        if (escKey && !m_Running) { Close(); return; }   // nothing to pause: the scene did not load
        const bool esc = (escKey || start || back) && !binding;
        if (esc && m_Paused && m_MenuPage == MenuPage::Settings) LeaveSettings();   // Esc: back to the menu
        else if (esc) { m_Paused = !m_Paused; m_MenuPage = MenuPage::Main; }
        if (Edge(Key::F11, m_F11Down) || (alt && Edge(257, m_EnterDown))) {   // F11, Alt+Enter (kept as a video setting)
            m_Video.Fullscreen = !GetWindow().IsFullscreen();
            ApplyVideo();
            SaveVideo();
        }
        if (Edge(Key::F3, m_F3Down)) SetProfilerOverlay(!m_ProfilerOverlay);
        bool r = Edge(Key::R, m_RDown), q = Edge(Key::Q, m_QDown);
        if (m_MenuPage != MenuPage::Main || binding) r = q = false;
        if (m_Paused && q) Close();
        if (!m_Running) return;
        {   // the Steam overlay opening pauses the game (project.json online.pauseOnOverlay); the menu stays when it closes
            const bool overlay = Online::OverlayActive();
            if (overlay && !m_OverlayWas && m_Cfg.Online.PauseOnOverlay && !m_Paused) {
                m_Paused = true;
                m_MenuPage = MenuPage::Main;
                LOG_INFO("The Steam overlay opened: the game is paused");
            }
            m_OverlayWas = overlay;
        }
        if (m_Paused && r) { m_RestartPending = true; m_Paused = false; }
        if (!m_Paused) UpdateReplayKeys(pad);
        if (m_RestartPending) { m_RestartPending = false; m_Session->RequestRestart(); }

        // A save loaded, a level change or a restart (asked for last frame) replaces the scene now,
        // and brings that level's settings
        SceneSettings settings;
        m_Renderer->GatherSettings(settings);
        if (m_Session->ApplyPending(settings)) {
            ApplyLevelSettings(settings);
            m_Renderer->ResetTemporalHistory();   // a new level: a camera cut
            m_FallbackCamera.Position = settings.CameraPosition;
            m_FallbackCamera.FocusDistance = settings.CameraFocusDistance;
            m_FallbackCamera.SetOrientation(settings.CameraYaw, settings.CameraPitch);
        }
        m_LoadAlpha = m_Session->UpdateLoadingScreen(m_Paused ? 0.0f : dt, m_LoadProgress);

        m_Session->SetPaused(m_Paused);
        Engine::Rumble::SetPaused(m_Paused);                 // the pad is still while the menu is open
        m_Session->Scripts().SetMouseLookAllowed(!m_Paused);   // input.lock_mouse: the pause menu gets the cursor back
        if (!m_Paused) {
            // ui.button / ui.mouse: the pointer over the window (ImGui puts it far outside when it's gone)
            const ImGuiIO& io = ImGui::GetIO();
            const ImVec2 d = io.DisplaySize;
            const float px = io.MousePos.x / std::max(d.x, 1.0f), py = io.MousePos.y / std::max(d.y, 1.0f);
            const bool inside = px >= 0.0f && px <= 1.0f && py >= 0.0f && py <= 1.0f;
            m_Session->Scripts().SetPointer(px, py, inside, ImGui::IsMouseDown(ImGuiMouseButton_Left),
                inside ? io.MouseWheel : 0.0f, ImGui::IsMouseDown(ImGuiMouseButton_Right));
            m_Session->Scripts().SetViewAspect(d.x / std::max(d.y, 1.0f));   // for scene.screen_ray

            m_Session->Update(dt);                                            // scene.restart() is handled by the session
            if (m_Session->Scripts().ConsumeQuitRequest()) Close();            // scene.quit()
        }

        const uint32_t w = std::max(GetWindow().GetWidth(), 1u), h = std::max(GetWindow().GetHeight(), 1u);
        const float aspect = (float)w / (float)h;
        if (m_Scene.CameraCuts != m_CameraCuts) { m_CameraCuts = m_Scene.CameraCuts; m_Renderer->ResetTemporalHistory(); }   // a sequence cut cameras
        Camera* view = &m_GameCamera;
        if (!m_Session->UpdateGameCamera(m_GameCamera, aspect)) {
            m_FallbackCamera.SetAspect(aspect);
            m_FallbackCamera.Refresh();
            view = &m_FallbackCamera;
        }
        m_Session->SetListener(*view);
        {   // the player's accessibility settings on the renderer and the menu
            const AccessibilitySettings& acc = m_Session->Scripts().Accessibility();
            m_Renderer->ReduceMotion = acc.ReduceMotion;
            m_Renderer->ColorVision = acc.ColorVision;
            m_Renderer->ColorVisionStrength = acc.ColorVisionStrength;
            m_Menu.SetReduceMotion(acc.ReduceMotion);
        }
        m_Renderer->Render(m_Scene, *view, w, h);
        // Test hook MDB_FLICKER=<folder>: measure frame-to-frame change (FlickerMeter), then close
        if (!m_FlickerChecked) {
            m_FlickerChecked = true;
            if (const char* f = std::getenv("MDB_FLICKER"); f && *f) m_Flicker = std::make_unique<Engine::FlickerMeter>(f);
        }
        if (m_Flicker) { m_Flicker->Frame(m_Renderer->GetOutput(), w, h); if (m_Flicker->Done()) { m_Flicker.reset(); Close(); } }
        Engine::Gfx::Viewport(0, 0, (int)w, (int)h);
    }

    void OnImGui() override {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        Input::SetImeCaret(false);         // (set below while a script text field has the focus)

        if (!m_Error.empty()) {
            std::vector<ScriptUIItem> lines(2);
            lines[0].Text = m_Error;
            lines[0].X = 0.5f; lines[0].Y = 0.42f; lines[0].Size = 36.0f; lines[0].Align = 1;
            lines[0].Color = glm::vec3(1.0f, 0.45f, 0.35f);
            lines[1].Text = "Check project.json or the --scene argument.  Esc quits.";
            lines[1].X = 0.5f; lines[1].Y = 0.52f; lines[1].Size = 24.0f; lines[1].Align = 1;
            lines[1].Color = glm::vec3(0.8f);
            DrawScriptText(dl, m_Fonts.Bold, lines, ImVec2(0, 0), size);
            return;
        }
        if (!m_Running) return;

        // The rendered frame fills the window (GL textures are bottom-up, so flip V)
        dl->AddImage((ImTextureID)(intptr_t)m_Renderer->GetOutput(), ImVec2(0, 0), size, ImVec2(0, 1), ImVec2(1, 0));
        DrawScriptUI(dl, m_Fonts, m_Session->Scripts().UIItems(), ImVec2(0, 0), size, &m_UITextures);
        DrawSubtitles(dl, m_Fonts, m_Session->Scripts().SubtitleLines(), m_Session->Scripts().Accessibility(), ImVec2(0, 0), size);
        {
            float x, y, h;                 // the IME's candidates by the focused field's caret (window pixels)
            if (!m_Paused && m_Session->Scripts().ImeCaret(x, y, h)) Input::SetImeCaret(true, x * size.x, y * size.y, h * size.y);
        }
        if (m_LoadAlpha > 0.0f)       // a level change waiting for its files, or just entered (project.json "loadingScreen")
            DrawLoadingScreen(dl, m_Fonts, m_Session->GetLoadingScreen(), m_LoadAlpha, m_LoadProgress, ImVec2(0, 0), size, &m_UITextures);

        if (!m_Paused) DrawReplayBar(dl, size);
        if (m_Paused) {
            dl->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 150));
            DrawMenu(dl, size);
        }
        else { m_MenuPage = MenuPage::Main; m_MenuOpen = false; }
        DrawAchievementToasts(dl, m_Fonts, Online::Toasts(), ImVec2(0, 0), size, &m_UITextures);   // local backend (Steam draws its own)
        if (m_ProfilerOverlay) DrawProfilerOverlay(ImGui::GetForegroundDrawList(), size, std::max(1.0f, size.y / 1080.0f));
    }

    // Watching a replay: the recorded input runs the game, so the live keys are free for the watcher. Space / pad A
    // pause, Backspace / pad LB held rewinds (let go: plays on from there), C / pad Y the free camera (W A S D, Q / E,
    // Shift, right-drag; the pad's sticks and triggers: GameSession::UpdateFreeCamera)
    void UpdateReplayKeys(const Engine::GamepadState& pad) {
        using namespace Engine;
        const GameSession::ReplayView v = m_Session->GetReplayView();
        const bool space = Edge(Key::Space, m_RpSpace), c = Edge(Key::C, m_RpC);
        const bool a = PadEdge(pad.Connected && pad.Buttons[Pad::A], m_RpPadA), y = PadEdge(pad.Connected && pad.Buttons[Pad::Y], m_RpPadY);
        const bool rewindHeld = Input::IsKeyDown(259) || (pad.Connected && pad.Buttons[Pad::LB]);   // Backspace
        m_RpBack = rewindHeld;
        if (!v.Active || v.Seeking) { m_RpRewinding = false; return; }
        if (space || a) m_Session->ReplayCall("pause", { { "paused", !v.Paused } });
        if (c || y) m_Session->ReplayCall("free_camera", { { "on", !v.FreeCamera } });
        if (rewindHeld != m_RpRewinding) {
            m_RpRewinding = rewindHeld;
            m_Session->ReplayCall("rewind", { { "rewinding", rewindHeld } });
        }
    }

    void DrawReplayBar(ImDrawList* dl, const ImVec2& size) {
        using namespace Engine;
        const GameSession::ReplayView v = m_Session->GetReplayView();
        if (!v.Active) return;
        const float s = std::max(1.0f, size.y / 1080.0f);
        const float x0 = size.x * 0.25f, x1 = size.x * 0.75f, y = size.y - 46.0f * s;
        dl->AddRectFilled(ImVec2(x0 - 12 * s, y - 30 * s), ImVec2(x1 + 12 * s, size.y - 8 * s), IM_COL32(10, 14, 20, 170), 8 * s);
        const float len = (float)std::max(v.Length, 1e-3);
        auto at = [&](double t) { return x0 + (x1 - x0) * (float)std::clamp(t / len, 0.0, 1.0); };
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + 6 * s), IM_COL32(70, 80, 95, 255), 3 * s);
        dl->AddRectFilled(ImVec2(at(v.HistoryFrom), y), ImVec2(at(v.Time), y + 6 * s), IM_COL32(115, 205, 255, 255), 3 * s);
        dl->AddCircleFilled(ImVec2(at(v.Time), y + 3 * s), 7 * s, IM_COL32(230, 240, 255, 255));
        char line[160];
        std::snprintf(line, sizeof(line), "%s  %.1f / %.1f s%s    Space %s   Backspace rewind   C %s camera",
            v.Rewinding ? "<< REWIND" : v.Paused ? "PAUSED" : v.Seeking ? "..." : "REPLAY", v.Time, v.Length,
            v.Speed != 1.0f ? (std::string("  x") + std::to_string(v.Speed).substr(0, 4)).c_str() : "",
            v.Paused ? "plays" : "pauses", v.FreeCamera ? "game" : "free");
        ImFont* f = m_Fonts.Regular ? m_Fonts.Regular : ImGui::GetFont();
        dl->AddText(f, 20.0f * s, ImVec2(x0, y - 26 * s), IM_COL32(200, 225, 255, 255), line);
    }

    // F3: the profiler overlay (Core/ProfilerOverlay). Showing it switches the profiler on, with spike capture (auto
    // threshold) unless a threshold was set (MDB_PROFILE_SPIKES, Lua profiler.spike_threshold); hiding it switches it off.
    void SetProfilerOverlay(bool on) {
        using namespace Engine;
        m_ProfilerOverlay = on;
        Profiler::SetEnabled(on);
        if (on && Profiler::SpikeThreshold() == 0.0f) Profiler::SetSpikeThreshold(Profiler::kAutoSpikes);
    }

    // The player's volumes outlive the run: written when they leave Settings and when the game closes
    void OnShutdown() override {
        SaveMix();
        SaveInput();
        SaveLanguage();
        SaveVideo();
        SaveRumble();
        SaveAccess();
#ifdef __EMSCRIPTEN__
        EM_ASM({ if (Module.gameEnded) Module.gameEnded(); });   // the page writes the saves back and says so
#endif
    }

    // The pause menu is laid-out UI (Runtime/UILayout) of its own, so a mouse, the arrow keys + Enter and a gamepad
    // (D-pad / stick + A) all work it. Esc and the pad's B stay the shell's (resume / back), handled in OnUpdate.
    void DrawMenu(ImDrawList* dl, const ImVec2& size) {
        using namespace Engine;
        if (!m_MenuOpen) { m_Menu.Reset(); m_MenuOpen = true; }   // fresh focus: the first button takes it
        const ImGuiIO& io = ImGui::GetIO();
        UIPointerState p;
        p.X = io.MousePos.x / std::max(size.x, 1.0f);
        p.Y = io.MousePos.y / std::max(size.y, 1.0f);
        p.Inside = p.X >= 0.0f && p.X <= 1.0f && p.Y >= 0.0f && p.Y <= 1.0f;
        p.Down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        UINavInput nav = UINavFromDevices(false);
        nav.Gamepad = m_PadLast;
        // While a binding is being captured (and until everything is let go) the menu gets no input: the key or
        // button pressed is the binding, not a move or a click
        const bool binding = m_Capture.Active() || m_InputWait;
        if (binding) { nav = UINavInput{}; nav.Gamepad = m_PadLast; p.Down = false; }
        m_MenuItems.clear();
        m_Menu.SetTextEvents(binding ? std::vector<TextEvent>{} : Input::TextEvents());   // Tab / Shift+Tab
        m_Menu.SetNav(nav);
        m_Menu.BeginFrame(m_MenuItems, size.x / std::max(size.y, 1.0f), p, io.DeltaTime);
        if (m_MenuPage == MenuPage::Settings) DrawSettingsMenu();
        else DrawPauseMenu();
        m_Menu.EndFrame();
        DrawScriptUI(dl, m_Fonts, m_MenuItems, ImVec2(0, 0), size, nullptr);
    }

    static Engine::UITextOptions MenuLabel(float size, bool muted = false) {
        Engine::UITextOptions t;
        t.Size = size;
        t.Align = 1;
        t.Bold = !muted;
        t.Muted = muted;
        t.Shadow = !muted;
        return t;
    }

    void DrawPauseMenu() {
        using namespace Engine;
        UIPanelOptions po;
        po.X = 0.5f; po.Y = 0.47f; po.W = 380.0f;
        po.Padding = 22.0f;
        po.Anim = "pop";                     // pops in as the menu opens
        po.AnimTime = 0.16f;
        m_Menu.BeginPanel("pause", po);
        m_Menu.Label(Tr("menu.paused", "Paused"), MenuLabel(48.0f));
        m_Menu.Space(6.0f);
        const char* ids[] = { "resume", "settings", "restart", "quit" };
        const std::string labels[] = { Tr("menu.resume", "Resume"), Tr("menu.settings", "Settings"), Tr("menu.restart", "Restart"), Tr("menu.quit", "Quit") };
        int clicked = -1;
        for (int i = 0; i < 4; i++) {
            UIButtonOptions b;
            b.Id = ids[i];                       // (the label changes with the language; the focus mustn't)
            b.Fill = true;
            b.H = 50.0f;
            b.Size = 24.0f;
            if (m_Menu.Button(labels[i], b)) clicked = i;
        }
        m_Menu.Space(4.0f);
        m_Menu.Label(Tr("menu.keys", "Esc resume  \xC2\xB7  R restart  \xC2\xB7  Q quit  \xC2\xB7  F11 full screen"), MenuLabel(15.0f, true));   // UTF-8 middle dots
        m_Menu.EndPanel();

        // Acted on next frame by OnUpdate (or right away for quitting)
        if (clicked == 0) m_Paused = false;
        if (clicked == 1) m_MenuPage = MenuPage::Settings;
        if (clicked == 2) { m_RestartPending = true; m_Paused = false; }
        if (clicked == 3) Close();
    }

    // Settings: Audio (a slider and a mute button for the master volume and every bus) and Controls (bindings)
    void DrawSettingsMenu() {
        using namespace Engine;
        UIPanelOptions po;
        po.X = 0.5f; po.Y = 0.47f; po.W = 760.0f;
        po.Padding = 22.0f;
        po.Anim = "fade";
        po.AnimTime = 0.12f;
        m_Menu.BeginPanel("settings", po);
        m_Menu.Label(Tr("menu.settings", "Settings"), MenuLabel(44.0f));
        std::vector<std::string> tabs = { Tr("menu.audio", "Audio"), Tr("menu.controls", "Controls"), Tr("menu.accessibility", "Accessibility"),
                                          Tr("menu.video", "Video") };
        const bool languages = Engine::Localization::Get().Languages().size() > 1;   // a Language tab when there is a choice
        if (languages) tabs.push_back(Tr("menu.language", "Language"));
        m_SettingsTab = std::min(m_Menu.Tabs("settings_tab", tabs, m_SettingsTab), (int)tabs.size() - 1);
        m_Menu.Space(6.0f);
        if (m_SettingsTab == 1) DrawControlsTab();
        else if (m_SettingsTab == 2) DrawAccessibilityTab();
        else if (m_SettingsTab == 3) DrawVideoTab();
        else if (m_SettingsTab == 4) DrawLanguageTab();
        else DrawAudioTab();

        m_Menu.Space(6.0f);
        UIButtonOptions back;
        back.Fill = true;
        back.H = 50.0f;
        back.Size = 24.0f;
        back.Disabled = m_Capture.Active();
        back.Id = "back";
        const bool leave = m_Menu.Button(Tr("menu.back", "Back"), back);
        m_Menu.Label(Tr("menu.esc_back", "Esc back"), MenuLabel(15.0f, true));
        m_Menu.EndPanel();
        if (leave) LeaveSettings();
    }

    // Video: full screen, vsync and the renderer (the graphics API: OpenGL or Vulkan where the build has it, used from
    // the next start; settings.json "video.renderer", project.json "renderer" the default). Saved with video.* changes.
    void DrawVideoTab() {
        using namespace Engine;
        VideoSettings v = m_Video;
        bool changed = false;
        auto row = [&](const std::string& label) {
            m_Menu.BeginRow(14.0f);
            UITextOptions t;
            t.Size = 20.0f; t.Width = 250.0f; t.Align = 2; t.Bold = true;
            m_Menu.Label(label, t);
        };
        auto toggle = [&](const char* id, const std::string& label, bool& value) {
            row(label);
            UIButtonOptions b;
            b.Id = id; b.W = 140.0f; b.H = 34.0f; b.Size = 19.0f;
            b.HasColor = !value; b.Color = glm::vec3(0.22f, 0.22f, 0.26f);
            if (m_Menu.Button(value ? Tr("menu.on", "On") : Tr("menu.off", "Off"), b)) { value = !value; changed = true; }
            m_Menu.EndRow();
        };
        toggle("video_fullscreen", Tr("menu.fullscreen", "Full screen"), v.Fullscreen);
        toggle("video_vsync", Tr("menu.vsync", "Vertical sync"), v.VSync);
        if (Gfx::VulkanBuilt()) {
            row(Tr("menu.renderer", "Renderer"));
            UIButtonOptions b;
            b.Id = "video_renderer"; b.W = 300.0f; b.H = 34.0f; b.Size = 19.0f;
            const bool vk = v.Renderer == "vulkan";
            if (m_Menu.Button(vk ? Tr("menu.renderer_vulkan", "Vulkan (preview)") : Tr("menu.renderer_opengl", "OpenGL"), b)) {
                v.Renderer = vk ? "opengl" : "vulkan";
                changed = true;
            }
            m_Menu.EndRow();
            if (v.Renderer != (Gfx::IsVulkan() ? "vulkan" : "opengl")) {
                m_Menu.Space(4.0f);
                m_Menu.Label(Tr("menu.renderer_restart", "The renderer changes the next time the game starts."), MenuLabel(17.0f, true));
            }
        }
        if (changed) {
            m_Video = v;
            ApplyVideo();
            SaveVideo();
        }
    }

    // Language: a button per string table (Runtime/Localization); the choice applies at once and is saved with the
    // other settings (scripts get the "language_changed" event)
    void DrawLanguageTab() {
        using namespace Engine;
        Localization& loc = Localization::Get();
        for (const auto& [code, name] : loc.Languages()) {
            UIButtonOptions b;
            b.Id = "lang:" + code;
            b.Fill = true;
            b.H = 42.0f;
            b.Size = 21.0f;
            b.Selected = code == loc.Language();
            if (m_Menu.Button(name, b) && code != loc.Language()) {
                const std::string before = loc.Language();
                loc.SetLanguage(code);
                m_ChosenLanguage = code;
                m_Session->Scripts().EmitEvent("language_changed", { { "language", code }, { "previous", before } });
            }
        }
    }

    // Accessibility: subtitles and sound captions (shown, size, background, speaker names), colour vision (a filter
    // correcting the picture for protanopia / deuteranopia / tritanopia) and reduced motion. Applies at once (scripts
    // get "accessibility_changed"); saved with the other settings (settings.json "accessibility")
    void DrawAccessibilityTab() {
        using namespace Engine;
        AccessibilitySettings a = m_Session->Scripts().Accessibility();
        bool changed = false;
        auto rowLabel = [&](const std::string& text) {
            UITextOptions t;
            t.Size = 20.0f; t.Width = 250.0f; t.Align = 2; t.Bold = true;
            m_Menu.Label(text, t);
        };
        auto toggle = [&](const char* id, const std::string& label, bool& v) {
            m_Menu.BeginRow(14.0f);
            rowLabel(label);
            UIButtonOptions b;
            b.Id = id; b.W = 140.0f; b.H = 34.0f; b.Size = 19.0f;
            b.HasColor = !v; b.Color = glm::vec3(0.22f, 0.22f, 0.26f);
            if (m_Menu.Button(v ? Tr("menu.on", "On") : Tr("menu.off", "Off"), b)) { v = !v; changed = true; }
            m_Menu.EndRow();
        };
        auto slider = [&](const char* id, const std::string& label, float& v, float lo, float hi, const char* fmt, float mul) {
            m_Menu.BeginRow(14.0f);
            rowLabel(label);
            UISliderOptions s;
            s.W = 300.0f; s.H = 26.0f; s.Min = lo; s.Max = hi;
            char text[32];
            std::snprintf(text, sizeof text, fmt, v * mul);
            s.Text = text;
            const UISliderResult r = m_Menu.Slider(id, v, s);
            if (r.Changed) { v = r.Value; changed = true; }
            m_Menu.EndRow();
        };
        m_Menu.BeginScroll("accessibility", 330.0f);
        toggle("acc_subtitles", Tr("menu.subtitles", "Subtitles"), a.Subtitles);
        toggle("acc_captions", Tr("menu.captions", "Sound captions"), a.Captions);
        toggle("acc_names", Tr("menu.speaker_names", "Speaker names"), a.SpeakerNames);
        toggle("acc_direction", Tr("menu.caption_direction", "Show where sounds are"), a.CaptionDirection);
        slider("acc_size", Tr("menu.subtitle_size", "Subtitle size"), a.SubtitleSize, 0.75f, 2.0f, "%.0f%%", 100.0f);
        slider("acc_bg", Tr("menu.subtitle_background", "Subtitle background"), a.SubtitleBackground, 0.0f, 1.0f, "%.0f%%", 100.0f);
        {   // colour vision: a button cycling the filters
            m_Menu.BeginRow(14.0f);
            rowLabel(Tr("menu.color_vision", "Colour filter"));
            const char* keys[] = { "menu.color_off", "menu.protanopia", "menu.deuteranopia", "menu.tritanopia" };
            const char* names[] = { "Off", "Protanopia (red)", "Deuteranopia (green)", "Tritanopia (blue)" };
            UIButtonOptions b;
            b.Id = "acc_color"; b.W = 300.0f; b.H = 34.0f; b.Size = 19.0f;
            if (m_Menu.Button(Tr(keys[a.ColorVision], names[a.ColorVision]), b)) { a.ColorVision = (a.ColorVision + 1) % 4; changed = true; }
            m_Menu.EndRow();
        }
        if (a.ColorVision > 0)
            slider("acc_cvs", Tr("menu.color_strength", "Filter strength"), a.ColorVisionStrength, 0.0f, 1.0f, "%.0f%%", 100.0f);
        toggle("acc_motion", Tr("menu.reduce_motion", "Reduce motion"), a.ReduceMotion);
        m_Menu.EndScroll();
        if (changed) m_Session->Scripts().SetAccessibility(a);
    }

    void SaveLanguage() {
        if (m_ChosenLanguage != m_SavedLanguage && Engine::WriteSettingsSection(m_Cfg.SettingsFile, "language", m_ChosenLanguage))
            m_SavedLanguage = m_ChosenLanguage;
    }

    static std::string Tr(const char* key, const char* english) { return Engine::Localization::Get().Text(key, english); }

    void DrawAudioTab() {
        using namespace Engine;
        AudioEngine& audio = m_Session->Audio();
        AudioMix mix = audio.GetMix();
        m_Menu.Label(Tr("menu.volume", "Volume"), MenuLabel(20.0f, true));
        m_Menu.Space(4.0f);

        bool changed = false;
        for (int r = 0; r < 1 + kAudioBusCount; r++) {
            const bool master = r == 0;
            const int bus = r - 1;
            float& volume = master ? mix.Master : mix.Volume[bus];
            bool& muted = master ? mix.MasterMuted : mix.Muted[bus];
            const std::string name = master ? "Master" : AudioBusLabel((AudioBus)bus);
            const std::string shown = master ? Tr("menu.master", "Master") : Tr(("menu.bus." + std::string(AudioBusName((AudioBus)bus))).c_str(), name.c_str());
            m_Menu.BeginRow(14.0f);
            UITextOptions t;
            t.Size = 20.0f;
            t.Width = 110.0f;
            t.Align = 2;
            t.Bold = true;
            t.Muted = muted;
            m_Menu.Label(shown, t);
            UISliderOptions s;
            s.W = 300.0f;
            s.H = 26.0f;
            char pct[16];
            std::snprintf(pct, sizeof pct, "%d%%", (int)std::lround(volume * 100.0f));
            s.Text = pct;
            if (muted) { s.HasColor = true; s.Color = glm::vec3(0.3f); }
            const UISliderResult v = m_Menu.Slider("vol:" + name, volume, s);
            if (v.Changed) {
                volume = v.Value;
                if (muted && v.Value > 0.0f) muted = false;    // turning it up unmutes
                changed = true;
            }
            UIButtonOptions b;
            b.Id = "mute:" + name;
            b.W = 90.0f;
            b.H = 32.0f;
            b.Size = 18.0f;
            b.HasColor = muted;
            b.Color = glm::vec3(0.35f, 0.16f, 0.16f);
            if (m_Menu.Button(muted ? Tr("menu.muted", "Muted") : Tr("menu.on", "On"), b)) { muted = !muted; changed = true; }
            m_Menu.EndRow();
        }
        {   // binaural 3D sound for headphones (AudioMix::Hrtf, saved with the volumes)
            m_Menu.Space(6.0f);
            UIButtonOptions hb;
            hb.Fill = true;
            hb.H = 40.0f;
            hb.Size = 20.0f;
            hb.Id = "hrtf";
            const std::string text = Tr("menu.headphones", "Headphones (3D sound)") + ": " +
                (mix.Hrtf ? Tr("menu.on", "On") : Tr("menu.off", "Off"));
            if (m_Menu.Button(text, hb)) { mix.Hrtf = !mix.Hrtf; changed = true; }
        }
        if (changed) audio.SetMix(mix);
    }

    // Controls: one row per rebindable action slot ("Jump", "Move up"), a keyboard / mouse cell and a gamepad cell.
    // Choosing a cell waits for the next key or button (InputCapture, run by UpdateCapture), which replaces that
    // device's bindings in that slot. The bindings are overrides on top of the project's input.json, kept in the
    // settings file's "input" key.
    void DrawControlsTab() {
        using namespace Engine;
        const InputMap& map = m_Session->Scripts().InputActions();
        constexpr float kLabelW = 210.0f, kCellW = 240.0f, kRowGap = 12.0f;

        auto header = [&](const std::string& text, float w) {
            UITextOptions t;
            t.Size = 17.0f; t.Width = w; t.Align = 1; t.Muted = true;
            m_Menu.Label(text, t);
        };
        m_Menu.BeginRow(kRowGap);
        header("", kLabelW);
        header(Tr("menu.keyboard_mouse", "Keyboard / mouse"), kCellW);
        header(Tr("menu.gamepad", "Gamepad"), kCellW);
        m_Menu.EndRow();

        int rows = 0;
        m_Menu.BeginScroll("controls", 250.0f);
        for (const InputAction* ap : map.InFileOrder()) {
            const InputAction& a = *ap;
            if (!a.Rebind) continue;
            const int slots = InputSlotCount(a.Type);
            for (int s = 0; s < slots; s++) {
                rows++;
                m_Menu.BeginRow(kRowGap);
                UITextOptions t;
                t.Size = 19.0f; t.Width = kLabelW; t.Align = 2; t.Bold = true;
                {   // string table keys "input.<action>" and "input.<action>.<slot>" translate the rows (Runtime/Localization)
                    const std::string key = "input." + a.Name;
                    const std::string english = slots == 1 ? a.DisplayLabel() : a.DisplayLabel() + " " + InputSlotKey(a.Type, s);
                    m_Menu.Label(slots == 1 ? Tr(key.c_str(), english.c_str()) : Tr((key + "." + InputSlotKey(a.Type, s)).c_str(), english.c_str()), t);
                }
                for (int dev = 0; dev < 2; dev++) {
                    const bool gamepad = dev == 1;
                    const bool capturing = m_Capture.Active() && m_Capture.Gamepad() == gamepad &&
                                           m_CaptureAction == a.Name && m_CaptureSlot == s;
                    std::string text;
                    for (const InputSource& src : a.Slots[s]) {
                        if (src.IsGamepad() != gamepad) continue;
                        if (!text.empty()) text += " / ";
                        text += InputSourceLabel(src);
                    }
                    UIButtonOptions b;
                    b.Id = "bind:" + a.Name + ":" + std::to_string(s) + (gamepad ? ":pad" : ":key");
                    b.W = kCellW; b.H = 34.0f; b.Size = 17.0f;
                    b.Selected = capturing;
                    if (capturing) text = "...";
                    else if (text.empty()) { text = Tr("menu.none", "(none)"); b.HasColor = true; b.Color = glm::vec3(0.16f, 0.17f, 0.2f); }
                    if (m_Menu.Button(text, b) && !m_Capture.Active() && !m_InputWait) {
                        m_Capture.Begin(gamepad);
                        m_CaptureAction = a.Name;
                        m_CaptureSlot = s;
                        m_ControlsNote.clear();
                    }
                }
                m_Menu.EndRow();
            }
        }
        if (rows == 0) m_Menu.Label(Tr("menu.no_controls", "This game has no controls to change."), MenuLabel(19.0f, true));
        m_Menu.EndScroll();

        // What is going on: the capture's keys, or what the last change did
        std::string note = m_ControlsNote;
        if (m_Capture.Active())
            note = m_Capture.Gamepad() ? Tr("menu.capture_pad", "Press a button or push a stick  \xC2\xB7  Start cancels  \xC2\xB7  Back clears")
                                       : Tr("menu.capture_key", "Press a key or mouse button  \xC2\xB7  Esc cancels  \xC2\xB7  Delete clears");
        m_Menu.Space(4.0f);
        UITextOptions nt = MenuLabel(17.0f, !m_Capture.Active());
        nt.Shadow = false;
        m_Menu.Label(note.empty() ? " " : note, nt);
        m_Menu.Space(2.0f);
        {   // vibration on / off (the game's rumble; saved with the other settings)
            UIButtonOptions vb;
            vb.Fill = true;
            vb.H = 40.0f;
            vb.Size = 20.0f;
            vb.Id = "vibration";
            vb.Disabled = m_Capture.Active();
            const std::string text = Tr("menu.vibration", "Vibration") + ": " +
                (Rumble::Enabled() ? Tr("menu.on", "On") : Tr("menu.off", "Off"));
            if (m_Menu.Button(text, vb)) Rumble::SetEnabled(!Rumble::Enabled());
            m_Menu.Space(2.0f);
        }
        UIButtonOptions reset;
        reset.Fill = true;
        reset.H = 40.0f;
        reset.Size = 20.0f;
        reset.Disabled = m_Capture.Active() || m_Session->Scripts().InputOverrides().empty();
        reset.Id = "reset_controls";
        if (m_Menu.Button(Tr("menu.reset_controls", "Reset to defaults"), reset)) {
            m_Session->Scripts().SetInputOverrides(nlohmann::json::object());
            m_ControlsNote = Tr("menu.controls_reset", "Controls are back to the game's defaults.");
        }
    }

    // The raw devices for capturing a binding (the gamepad with the game's dead zones)
    Engine::InputFrame RawInputFrame() {
        using namespace Engine;
        for (int k = 32; k < kRawKeys; k++) m_RawKeys[k] = Input::IsKeyDown(k);
        for (int b = 0; b < 3; b++) m_RawMouse[b] = Input::IsMouseButtonDown(b);
        m_RawPad = Input::Gamepad();
        const InputMap& map = m_Session->Scripts().InputActions();
        ApplyGamepadDeadZones(m_RawPad, map.StickDeadZone, map.TriggerDeadZone);
        InputFrame f;
        f.Keys = m_RawKeys.data(); f.KeyCount = kRawKeys;
        f.Mouse = m_RawMouse.data(); f.MouseCount = 3;
        f.Pad = &m_RawPad;
        return f;
    }

    // Runs a binding capture; true while one runs or the keys that ended it are still held (the shell ignores keys)
    bool UpdateCapture() {
        using namespace Engine;
        if (!m_Session || (!m_Capture.Active() && !m_InputWait)) return false;
        const InputFrame f = RawInputFrame();
        if (!m_Capture.Active()) { m_InputWait = InputCapture::AnyHeld(f); return true; }
        InputSource src;
        const InputCapture::Result r = m_Capture.Update(f, src);
        if (r == InputCapture::Result::Waiting) return true;
        m_InputWait = true;
        if (r == InputCapture::Result::Cancelled) { m_ControlsNote.clear(); return true; }

        ScriptEngine& scripts = m_Session->Scripts();
        InputMap map = scripts.InputActions();
        const bool captured = r == InputCapture::Result::Captured;
        map.Rebind(m_CaptureAction, m_CaptureSlot, m_Capture.Gamepad(), captured ? &src : nullptr);
        scripts.SetInputOverrides(map.OverridesFrom(scripts.DefaultInputActions()));
        m_ControlsNote.clear();
        if (captured) {
            const std::vector<std::string> users = map.UsersOf(src, m_CaptureAction, m_CaptureSlot);
            if (!users.empty()) {
                m_ControlsNote = InputSourceLabel(src) + " is also used for ";
                for (size_t i = 0; i < users.size(); i++) m_ControlsNote += (i ? ", " : "") + users[i];
            }
        }
        return true;
    }

    void LeaveSettings() {
        m_MenuPage = MenuPage::Main;
        m_Capture.Cancel();
        m_ControlsNote.clear();
        SaveMix();
        SaveInput();
        SaveLanguage();
        SaveRumble();
        SaveAccess();
    }

    void SaveAccess() {
        if (!m_Session) return;
        const Engine::AccessibilitySettings& a = m_Session->Scripts().Accessibility();
        if (!(a == m_SavedAccess) && Engine::SaveAccessibility(m_Cfg.SettingsFile, a)) m_SavedAccess = a;
    }

    void SaveRumble() {
        if (Engine::Rumble::Enabled() != m_SavedRumble && Engine::WriteSettingsSection(m_Cfg.SettingsFile, "rumble", Engine::Rumble::Enabled()))
            m_SavedRumble = Engine::Rumble::Enabled();
    }

    void SaveInput() {
        if (!m_Session) return;
        const nlohmann::json& now = m_Session->Scripts().InputOverrides();
        if (now != m_SavedInput && Engine::SaveInputBindings(m_Cfg.SettingsFile, now)) m_SavedInput = now;
    }

    void SaveMix() {
        if (!m_Session) return;
        const Engine::AudioMix mix = m_Session->Audio().GetMix();
        if (mix != m_SavedMix && Engine::SaveAudioMix(m_Cfg.SettingsFile, mix)) m_SavedMix = mix;
    }

    static Engine::ScriptUIItem MenuText(const std::string& text, float x, float y, float size, int align,
                                         const glm::vec3& color = glm::vec3(1.0f)) {
        Engine::ScriptUIItem t;
        t.Text = text;
        t.X = x; t.Y = y; t.Size = size; t.Align = align; t.Color = color;
        return t;
    }

private:
    enum class MenuPage { Main, Settings };
    static bool Edge(int key, bool& wasDown) {
        const bool down = Engine::Input::IsKeyDown(key);
        const bool pressed = down && !wasDown;
        wasDown = down;
        return pressed;
    }
    static bool PadEdge(bool down, bool& wasDown) {
        const bool pressed = down && !wasDown;
        wasDown = down;
        return pressed;
    }

    GameConfig m_Cfg;
    // Declaration order: the scene and resources must outlive the session that uses them
    Engine::Scene m_Scene;
    std::unique_ptr<Engine::ResourceLibrary> m_Resources;
    std::unique_ptr<Engine::SceneRenderer> m_Renderer;
    std::unique_ptr<Engine::FlickerMeter> m_Flicker;      // MDB_FLICKER test hook
    bool m_FlickerChecked = false;
    uint32_t m_CameraCuts = 0;               // Scene::CameraCuts seen (a new value = a camera cut: TAA starts over)
    std::unique_ptr<Engine::GameSession> m_Session;
    Engine::Camera m_GameCamera, m_FallbackCamera;
    Engine::UIFonts m_Fonts;                 // script UI and the pause menu
    float m_LoadAlpha = 0.0f, m_LoadProgress = 0.0f;   // the loading screen this frame
    Engine::UITextureCache m_UITextures{ m_Cfg.AssetDir };   // images for ui.image (declared after m_Cfg)
    std::string m_Error;

    Engine::AudioMix m_SavedMix;             // what the settings file holds
    Engine::VideoSettings m_Video, m_SavedVideo;   // the player's video settings, and what the file holds
    float m_VideoSaveIn = 0.0f;              // seconds until a changed video setting is written (0 = nothing pending)
    struct LevelLook { bool AO = true, Bloom = true, Shadows = true, Fog = false; float Exposure = 1.0f; };
    LevelLook m_LevelLook;                   // the level's own render switches, before the player's video settings
    bool m_SavedRumble = true;                                // the vibration setting as in the file
    Engine::AccessibilitySettings m_SavedAccess;              // the accessibility settings as in the file
    nlohmann::json m_SavedInput = nlohmann::json::object();   // the same for the binding overrides
    int m_SettingsTab = 0;                   // Audio, Controls, Accessibility, Language (when the game has more than one)
    std::string m_SavedLanguage, m_ChosenLanguage;   // the settings file's "language" ("" = none: the system's), and the menu's choice
    Engine::InputCapture m_Capture;          // Controls: waiting for the key / button to bind
    std::string m_CaptureAction;
    int m_CaptureSlot = 0;
    bool m_InputWait = false;                // a capture ended: keys stay away from the menu and shell until let go
    std::string m_ControlsNote;              // under the list: a clash, or "reset"
    static constexpr int kRawKeys = 349;     // GLFW_KEY_LAST + 1
    std::array<bool, kRawKeys> m_RawKeys{};
    std::array<bool, 3> m_RawMouse{};
    Engine::GamepadState m_RawPad;
    MenuPage m_MenuPage = MenuPage::Main;
    Engine::UIContext m_Menu;                // the pause menu (its own laid-out UI)
    std::vector<Engine::ScriptUIItem> m_MenuItems;
    bool m_MenuOpen = false;                 // drawn last frame (reopening starts the focus afresh)
    bool m_PadLast = false;                  // the gamepad was used last (the menu shows its focus at once)
    bool m_Running = false, m_Paused = false, m_RestartPending = false;
    bool m_OverlayWas = false;           // the Steam overlay was open last frame
    bool m_ProfilerOverlay = false, m_F3Down = false;
    bool m_RpSpace = false, m_RpBack = false, m_RpC = false, m_RpPadA = false, m_RpPadY = false, m_RpRewinding = false;
    bool m_EscDown = false, m_F11Down = false, m_EnterDown = false, m_RDown = false, m_QDown = false;
    bool m_StartDown = false, m_BDown = false;
    float m_Time = 0.0f;
    int m_Frames = 0;
};

std::unique_ptr<Engine::Application> Engine::CreateApplication() {
    return std::make_unique<GameApp>(LoadConfig());
}
