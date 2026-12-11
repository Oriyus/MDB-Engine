#include "Core/Application.h"
#include "Core/ImGuiLayer.h"
#include "EditorWidgets.h"
#include "Core/Env.h"
#include "Core/SystemFonts.h"
#include "Core/Input.h"
#include "Core/Rumble.h"
#include "Core/Mounts.h"
#include "RHI/Gfx.h"
#include "Core/SettingsFile.h"
#include "Renderer/Thumbnail.h"
#include "Renderer/MapBake.h"
#include "Renderer/ReflectionProbes.h"
#include "Core/Log.h"
#include "Core/CrashHandler.h"
#include "Runtime/Subtitles.h"
#include "Runtime/Online.h"
#include "Core/SplashScreen.h"
#include "Core/EntryPoint.h"
#include "Renderer/Shader.h"
#include "Renderer/Texture.h"
#include "Renderer/Camera.h"
#include "Renderer/LightProbeVolumes.h"
#include "Renderer/LightClusters.h"
#include "Renderer/OcclusionCulling.h"
#include "Renderer/Mesh.h"
#include "Renderer/Model.h"
#include "Renderer/RenderStats.h"
#include "Renderer/Framebuffer.h"
#include "Scene/Scene.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/Water.h"
#include "Scene/Spline.h"
#include "Scene/Fracture.h"
#include "Scene/SceneSerializer.h"
#include "Scene/EntityJson.h"
#include "Renderer/Shadowmap.h"
#include "Renderer/PostProcess.h"
#include "Renderer/Material.h"
#include "Renderer/Environment.h"
#include "Renderer/SSAO.h"
#include "Renderer/Bloom.h"
#include "Physics/PhysicsWorld.h"
#include "Scripting/ScriptEngine.h"
#include "Audio/AudioEngine.h"
#include "Scene/Prefab.h"
#include "Scene/Ragdoll.h"
#include "Scene/Particles.h"
#include "Core/Profiler.h"
#include "Renderer/SceneRenderer.h"
#include "Runtime/ResourceLibrary.h"
#include "Runtime/GameSession.h"
#include "Network/NetSession.h"
#include "Runtime/LevelStreaming.h"
#include "Runtime/GameUI.h"
#include "Runtime/Localization.h"
#include "Navigation/NavGrid.h"
#include "DemoLevels.h"
#include "EditorHistory.h"
#include "AssetBrowser.h"
#include "AssetReferences.h"
#include "Scene/AssetPaths.h"
#include "Core/InputMap.h"
#include "Runtime/GameDatabase.h"
#include "Runtime/Quests.h"
#include "DialogueEditor.h"
#include "Platform.h"
#include "Projects.h"
#include "GameBuilder.h"
#include "TerrainEditor.h"
#include "AnimGraphEditor.h"
#include "BehaviorTreeEditor.h"
#include "DatabaseEditor.h"
#include "QuestEditor.h"
#include "StringTableEditor.h"
#include "ProfilerWindow.h"
#include "ScriptDebuggerWindow.h"
#include "Scripting/ScriptDebugger.h"
#include "ReplayWindow.h"
#include "NetworkWindow.h"
#include "UIEditor.h"
#include "SequenceEditor.h"
#include "MaterialEditor.h"
#include "ShaderGraphEditor.h"
#include "VisualScriptEditor.h"
#include "Renderer/ShaderGraph.h"
#include "Renderer/MaterialAsset.h"
#include "ModelPreview.h"
#include "AssetThumbnails.h"
#include "Runtime/Characters.h"
#include "Animation/AnimGraph.h"

#include <cfloat>
#include <glad/glad.h>
#include <imgui.h>              // must come BEFORE ImGuizmo.h
#include <imgui_internal.h>     // DockBuilder (default layout)
#include <ImGuizmo.h>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <random>
#include <vector>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <bit>
#include <functional>
#include <unordered_map>
#include <unordered_set>

class EditorApp : public Engine::Application {
public:
    // The editor opens as a maximized window; F11 switches to full screen (borderless) and back
    static Engine::WindowProps EditorWindow() {
        Engine::WindowProps p;
        p.Title = "MDB Editor";
        p.Width = 1600;
        p.Height = 900;
        p.Maximized = EnvVar("MDB_WINDOWED") != "1";    // test hook: a plain 1600 x 900 window for screen captures
        p.Splash = true;                                  // a load bar while the editor starts (the window appears when ready)
        p.SplashTitle = "MDB Engine";
        p.SplashSubtitle = "Opening " + Projects::Current().Title;
        p.AllowVulkan = true;                             // --vulkan / MDB_RENDERER=vulkan (RHI/Gfx.h), else Window > Renderer
        p.ImGuiViewports = true;                          // panels dragged out of the window become windows of their own (OpenGL)
        p.PreferVulkan = SavedRenderer() == "vulkan";
        return p;
    }

    // %APPDATA%/MDB Engine/editor.json: the editor's own preferences (so far the renderer, "opengl" / "vulkan")
    static std::string EditorSettingsFile() {
        const std::string app = Engine::UserDataDir();
        return app.empty() ? std::string("editor.json") : app + "/MDB Engine/editor.json";
    }
    static std::string SavedRenderer() {
        nlohmann::json v;
        return Engine::ReadSettingsSection(EditorSettingsFile(), "renderer", v) && v.is_string() ? v.get<std::string>() : std::string("opengl");
    }
    EditorApp() : Application(EditorWindow()) {}

    void OnStart() override {
        using namespace Engine;

        // DLC and mods (Core/Mounts): the project's DLC/* folders always (so their content plays in the editor),
        // Mods/* with project.json "mods", plus MDB_MOUNT=<folder>[;...] (tests)
        {
            const Engine::Project& p = Projects::Current();
            Mounts::MountFolders(p.Root + "DLC", "dlc");
            if (p.Mods) Mounts::MountFolders(p.Root + "Mods", "mod");
            if (auto v = EnvVar("MDB_MOUNT"); !v.empty()) Mounts::MountList(v, p.Root);
        }

        // Shared engine pieces: named resources, the render pipeline, and the play-mode systems
        Splash::Report(0.08f, "Compiling shaders");
        m_Resources = std::make_unique<ResourceLibrary>(Projects::Current().AssetDir(), Projects::EngineDir());
        m_Resources->SetWriteGeneratedMaterials(true);   // older scenes' Mesh Renderer looks become files under Materials/Generated
        m_Renderer = std::make_unique<SceneRenderer>(Projects::EngineDir(), Projects::Current().AssetDir());
        m_Renderer->SetGeometryNamer([this](const std::shared_ptr<Renderable>& g) { return m_Resources->Registry().GeometryName(g); });
        // The Game view: the same scene through its primary camera, as the game draws it. It draws first each frame (wind,
        // GPU particles, probe and light volume bakes move on there); the Scene view's renderer shares those and draws second.
        m_GameRenderer = std::make_unique<SceneRenderer>(Projects::EngineDir(), Projects::Current().AssetDir());
        m_GameRenderer->SetGeometryNamer([this](const std::shared_ptr<Renderable>& g) { return m_Resources->Registry().GeometryName(g); });
        m_Renderer->ShareWorldFrom(*m_GameRenderer);
        Splash::Report(0.10f, "Starting physics, audio and scripting");
        m_Session = std::make_unique<GameSession>(m_Scene, Projects::Current().AssetDir(), Projects::EngineDir(), m_Resources->Registry());
        m_Session->SetLoadingScreen(Projects::Current().Loading);
        // String tables (Play > Language picks one; MDB_LANGUAGE=<code> for tests)
        Localization::Get().Load(Projects::Current().AssetDir());
        if (const char* lang = std::getenv("MDB_LANGUAGE"); lang && !Localization::Get().SetLanguage(lang))
            LOG_WARN("MDB_LANGUAGE: no string table for '{}'", lang);
        m_TerrainEditor.OnEditMaterial = [this](const std::string& path) { m_MaterialEditor.Open(path); m_ShowMaterialEditor = true; };
        {   // online services (Runtime/Online): the local backend, achievements kept in %APPDATA%/MDB Engine/Online/<project>;
            // Steam only with MDB_STEAM=1 (and the Game's other hooks: MDB_STEAM_APPID, MDB_STEAM_DLL, MDB_ONLINE_DIR, MDB_LOCAL_CLOUD)
            const Engine::Project& p = Projects::Current();
            Online::Options o;
            o.Steam = EnvVar("MDB_STEAM") == "1";
            o.AppId = p.Online.AppId ? p.Online.AppId : 480;
            if (const std::string v = EnvVar("MDB_STEAM_APPID"); !v.empty()) o.AppId = (uint32_t)std::strtoul(v.c_str(), nullptr, 10);
            o.Dll = p.Root + (p.Online.SteamDll.empty() ? std::string("Steam/steam_api64.dll") : p.Online.SteamDll);
            o.SetAppIdEnv = true;
            std::string title;
            for (char ch : p.Title) if (std::string("<>:\"/\\|?*").find(ch) == std::string::npos) title += ch;
            const std::string app = Engine::UserDataDir();
            if (!app.empty()) o.LocalDir = (std::filesystem::path(app) / "MDB Engine" / "Online" / std::filesystem::u8path(title.empty() ? "Project" : title)).generic_string();
            if (const std::string v = EnvVar("MDB_SAVE_DIR"); !v.empty()) o.LocalDir = v + "/Online";   // tests: kept with their saves
            if (const std::string v = EnvVar("MDB_ONLINE_DIR"); !v.empty()) o.LocalDir = v;
            o.LocalCloud = EnvVar("MDB_LOCAL_CLOUD") == "1";
            o.AssetDir = p.AssetDir();
            o.Toasts = p.Online.Toasts;
            Online::Init(o);
            Online::SetCloudSaves(p.Online.CloudSaves);
        }
        {   // crash and hang reports: %APPDATA%/MDB Engine/Crashes (Core/CrashHandler); one the last run left is shown
            const std::string app = Engine::UserDataDir();
            if (!app.empty()) CrashHandler::SetReportDir((std::filesystem::path(app) / "MDB Engine" / "Crashes").generic_string());
            if (!app.empty()) {        // Play > Accessibility (the editor's own copy of the player's settings; not in tests)
                m_AccessibilityFile = (std::filesystem::path(app) / "MDB Engine" / "accessibility.json").generic_string();
                Engine::AccessibilitySettings acc;
                if (!std::getenv("MDB_TEST_SCRIPT") && Engine::LoadAccessibility(m_AccessibilityFile, acc)) m_Session->Scripts().SetAccessibility(acc, false);
            }
            m_PreviousCrash = CrashHandler::PreviousCrash();
            if (!m_PreviousCrash.empty()) {
                LOG_WARN("The editor stopped unexpectedly last time; the report is {}", m_PreviousCrash);
                m_OpenCrashNotice = !std::getenv("MDB_TEST_SCRIPT") && !std::getenv("MDB_CRASH_QUIET");
            }
        }
        // Renaming / moving assets: the files' references are rewritten by the Assets panel, the rest is ours
        m_Assets.CanMove = [this](const AssetRefs::Plan& plan) { return CanMoveAssets(plan); };
        m_Assets.OnMoved = [this](const AssetRefs::Plan& plan) { AssetsMoved(plan); };
        m_Assets.OnUndone = [this](const AssetRefs::Undo& u, const AssetRefs::Plan& inverse) {
            if (!u.IdKind.empty()) IdsRenamed(u.IdKind, u.IdTo, u.IdFrom, inverse.ChangedFiles);
            else AssetsMoved(inverse);
        };
        m_TerrainEditor.SetCreateAsset([this](const std::string& path) {
            const Entity e = CreateAsset(path);
            return e ? e.GetHandle() : entt::null;
        });
        {   // save slots while play-testing: MDB_SAVE_DIR, else %APPDATA%/MDB Engine/Editor Saves/<project title>
            std::string dir = EnvVar("MDB_SAVE_DIR");
            if (dir.empty()) {
                const std::string app = Engine::UserDataDir(), title = GameBuilder::SafeName(Projects::Current().Title);
                dir = app.empty() ? std::string("Saves") : app + "/MDB Engine/Editor Saves/" + title;
            }
            m_Session->SetSaveDirectory(dir);
        }
        m_Session->SetThumbnailSource([this](std::vector<uint8_t>& px, int& tw, int& th, int maxWidth) {   // save-game thumbnails (320 wide), screen reads
            const Engine::SceneRenderer* r = m_GameRendered ? m_GameRenderer.get() : m_Renderer.get();   // the game's picture
            return r && Engine::ReadTextureScaled(r->GetOutput(), r->GetWidth(), r->GetHeight(), maxWidth, px, tw, th);
        });
        m_Session->Scripts().SetMapBaker([this](const std::string& file, const glm::vec2& c, float size, int px) {   // minimap.bake{}
            return m_GameRenderer ? Engine::BakeLevelMap(*m_GameRenderer, m_Scene, file, c, size, px) : std::string("no renderer");
        });
        // The editor's own listening levels (Scene Settings > Audio), kept across runs
        if (LoadAudioMix(EditorAudioFile(), m_SavedMix)) m_Session->Audio().SetMix(m_SavedMix);
        else m_SavedMix = m_Session->Audio().GetMix();

        m_Cube = m_Resources->Cube();
        m_Plane = m_Resources->Plane();
        m_Checker = m_Resources->Checker();
        EnsureSphere();

        // The built-in starter scene (floor, cube, the sample model, lights). Built only when no scene file or
        // example level replaces it: the sample model alone takes about 0.7 s to load in Debug.
        auto buildStarterScene = [this]() {
        Splash::Status("Loading the sample model");
        // --- Floor
        {
            auto e = m_Scene.CreateEntity("Floor");
            e.Get<TransformComponent>().Position = glm::vec3(0.0f, -1.0f, 0.0f);
            auto& mr = e.Add<MeshRendererComponent>();
            mr.Geometry = m_Plane;
            SetLook(mr, "Floor", glm::vec3(0.8f), 0.85f, 0.0f, glm::vec3(0.0f), "checker");

            auto& rb = e.Add<RigidBodyComponent>();
            rb.Type = BodyType::Static;
            rb.Size = glm::vec3(12.0f, 1.0f, 12.0f);
            rb.Center = glm::vec3(0.0f, -0.5f, 0.0f);
        }

        // --- Spinning cube
        {
            auto e = m_Scene.CreateEntity("Cube");
            e.Get<TransformComponent>().Position = glm::vec3(-2.5f, -0.5f, 0.0f);
            auto& mr = e.Add<MeshRendererComponent>();
            mr.Geometry = m_Cube;
            SetLook(mr, "Checker", glm::vec3(1.0f), 0.5f, 0.0f, glm::vec3(0.0f), "checker");
            e.Add<SpinComponent>().Speed = glm::vec3(0.0f, 0.6f, 0.0f);
            if (std::filesystem::exists(std::filesystem::u8path(Projects::Current().AssetDir() + "Scripts/bob.lua")))
                e.Add<ScriptComponent>().Path = "Scripts/bob.lua";   // hops up and down while playing (the Examples project)

            auto& rb = e.Add<RigidBodyComponent>();
            rb.Type = BodyType::Kinematic;
        }

        // --- Loaded model
        {
            m_ModelResource = m_Resources->SampleModel();
            auto model = m_ModelResource;
            if (model->IsValid()) {
                auto e = m_Scene.CreateEntity("Model");
                auto& mr = e.Add<MeshRendererComponent>();
                mr.Geometry = model;
                mr.LocalOffset = model->GetNormalizeMatrix(2.0f);
                mr.UseModelMaterials = model->HasTexturedMaterials();
                e.Add<SpinComponent>().Speed = glm::vec3(0.0f, 0.3f, 0.0f);

                auto& rb = e.Add<RigidBodyComponent>();
                rb.Type = BodyType::Kinematic;
                rb.Shape = ColliderShape::ConvexHull;   // wraps the model's real shape
            }
        }

        // --- Orbiting point light (the editor draws a lightbulb for it; nothing is rendered)
        {
            const glm::vec3 lightColor(1.0f, 0.95f, 0.85f);
            auto e = m_Scene.CreateEntity("Light");
            e.Add<PointLightComponent>().Color = lightColor;
            auto& orbit = e.Add<OrbitComponent>();
            orbit.Radius = 3.0f;
            orbit.Height = 1.5f;
            orbit.Speed = 1.0f;
        }

        // --- Second point light: cool blue, slower, orbiting the other way
        {
            const glm::vec3 c(0.4f, 0.6f, 1.0f);
            auto e = m_Scene.CreateEntity("Light 2");
            e.Add<PointLightComponent>().Color = c;
            auto& orbit = e.Add<OrbitComponent>();
            orbit.Radius = 4.5f;
            orbit.Height = 2.5f;
            orbit.Speed = -0.6f;
            orbit.Angle = 3.14f;
        }

        // --- Sun: the light travels along local -Z (the editor draws arrows for it; nothing is rendered)
        {
            auto e = m_Scene.CreateEntity("Sun");
            auto& t = e.Get<TransformComponent>();
            t.Position = glm::vec3(0.0f, 6.0f, 0.0f);
            t.Rotation = glm::vec3(-0.9f, 0.5f, 0.0f);
            e.Add<DirectionalLightComponent>();
        }
        };

        Splash::Report(0.26f, "Loading fonts");
        m_Camera = std::make_unique<Camera>(60.0f, AspectRatio());
        m_GameCamera = std::make_unique<Camera>(60.0f, AspectRatio());
        // Editor look: the layout file, a proper UI font (the first font is the default), a mono font for
        // the Console, and the style. All before the first ImGui frame builds the font atlas.
        {
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = "editor.ini";
            // Latin with its extensions, Greek, Cyrillic, Vietnamese and punctuation: the string tables and dialogues show
            // the project's languages (the game fonts' ranges, Runtime/GameUI)
            static const ImWchar kEditorRanges[] = { 0x0020, 0x00FF, 0x0100, 0x024F, 0x0370, 0x03FF, 0x0400, 0x052F, 0x1E00, 0x1EFF,
                                                     0x2000, 0x206F, 0x20A0, 0x20CF, 0x2100, 0x214F, 0x2190, 0x21FF, 0 };
            std::string uiFont = "C:/Windows/Fonts/segoeui.ttf", monoFont = "C:/Windows/Fonts/consola.ttf";
#ifndef _WIN32
            uiFont = Engine::SystemFont("sans-serif");          // (fontconfig: DejaVu Sans, Noto Sans, ...)
            monoFont = Engine::SystemFont("monospace");
#endif
            if (!uiFont.empty() && std::filesystem::exists(uiFont))
                io.Fonts->AddFontFromFileTTF(uiFont.c_str(), 17.0f, nullptr, kEditorRanges);
            else io.Fonts->AddFontDefault();
            {   // the project's Chinese / Japanese / Korean characters too (String Tables, dialogues, the Console)
                const auto& project = Projects::Current();
                MergeWideGlyphs(FindWideGlyphs(project.AssetDir()), 17.0f, false,
                                project.FontCjk.empty() ? std::string() : project.AssetDir() + project.FontCjk,
                                project.FontRtl.empty() ? std::string() : project.AssetDir() + project.FontRtl);
            }
            if (!monoFont.empty() && std::filesystem::exists(monoFont))
                m_MonoFont = io.Fonts->AddFontFromFileTTF(monoFont.c_str(), 15.0f);
            ApplyEditorStyle();
        }
        {   // the project's UI fonts (project.json "fonts"), else the engine's; before the first ImGui frame builds the atlas
            const auto& project = Projects::Current();
            m_GameFonts = LoadGameFonts(project.FontRegular.empty() ? std::string() : project.AssetDir() + project.FontRegular,
                                        project.FontBold.empty() ? std::string() : project.AssetDir() + project.FontBold,
                                        project.AssetDir(), project.FontCjk.empty() ? std::string() : project.AssetDir() + project.FontCjk,
                                        project.FontRtl.empty() ? std::string() : project.AssetDir() + project.FontRtl);
        }
        m_Session->Scripts().SetUIFonts(m_GameFonts.Bold, m_GameFonts.Regular);   // ui.label measures with them
        m_UIEditor.SetFonts(m_GameFonts);   // the UI Editor previews layouts with the game's fonts
        m_UIEditor.SetTextures(&m_UITextures);
        m_Camera->Position = glm::vec3(0.0f, 1.0f, 6.0f);

        // Test hooks, for running the app unattended:
        //   MDB_DEMO=script|coinrush|tactics|cellar|terrain|roads builds that example level, MDB_AUTOPLAY=1 presses Play, MDB_QUIT_AFTER=<s> closes
        //   MDB_TEST_SCRIPT=Scripts/x.lua adds an entity "Test" running that script
        //   MDB_SCENE=<file> loads Assets/Scenes/<file> first, MDB_SAVE_SCENE=<file> saves after the rest
        // Without test hooks the project's start scene opens (project.json "scene"); if it doesn't exist yet
        // (a new project), the built-in scene above takes its name, so Ctrl+S creates it.
        // The scene is most of the start: its share of the splash bar follows the entities read (and the models
        // they load, which the bar names)
        auto loadFirstScene = [this](const std::string& file) {
            Splash::Range range(0.27f, 0.78f);
            Splash::Report(0.0f, "Opening " + file);
            return LoadScene(file);
        };
        const std::string startScene = Projects::Current().Scene;
        const std::string envScene = EnvVar("MDB_SCENE"), envDemo = EnvVar("MDB_DEMO");
        const bool demoLevel = envDemo == "1" || envDemo == "script" || envDemo == "coinrush" || envDemo == "tactics"
            || envDemo == "cellar" || envDemo == "terrain" || envDemo == "roads";
        bool loaded = false;
        if (envScene.empty() && envDemo.empty() && !startScene.empty()) {
            if (std::filesystem::exists(std::filesystem::u8path(ScenePath(startScene)))) loaded = loadFirstScene(startScene);
            else m_SceneFile = startScene;
        }
        if (!envScene.empty()) loaded = loadFirstScene(envScene) || loaded;
        if (!loaded && !demoLevel) {     // nothing replaces it (or the file failed to load): the starter scene
            Splash::Report(0.27f);
            buildStarterScene();
        }
        if (auto demo = envDemo; demo == "1" || demo == "script") BuildLevel(BuildScriptDemo);
        else if (demo == "coinrush") BuildLevel(BuildCoinRush);
        else if (demo == "tactics") BuildLevel(BuildTacticsTest);
        else if (demo == "cellar") BuildLevel(BuildTacticsCellar);
        else if (demo == "terrain") BuildLevel(BuildTerrainDemo);
        else if (demo == "roads") BuildLevel(BuildRoadsDemo);
        if (auto ts = EnvVar("MDB_TEST_SCRIPT"); !ts.empty())
            m_Scene.CreateEntity("Test").Add<ScriptComponent>().Path = ts;
        // Test hooks: MDB_MOVE_ASSET=<from>|<to>[;<from>|<to>...] moves assets like the Assets panel (references
        // updated, no dialog), before MDB_SAVE_SCENE; MDB_RELINK_ASSET=<missing>|<file> relinks references only;
        // MDB_CHECK_REFERENCES=1 logs every reference to a file that doesn't exist
        if (auto ask = EnvVar("MDB_ASK_MOVE_ASSET"); !ask.empty())    // <from>|<to>: opens the dialog instead
            if (const size_t bar = ask.find('|'); bar != std::string::npos) m_Assets.AskMove({ { ask.substr(0, bar), ask.substr(bar + 1) } });
        for (const char* var : { "MDB_MOVE_ASSET", "MDB_RELINK_ASSET" }) {
            const std::string spec = EnvVar(var);
            if (spec.empty()) continue;
            std::vector<AssetRefs::Move> moves;
            for (size_t start = 0; start < spec.size();) {
                size_t end = spec.find(';', start);
                if (end == std::string::npos) end = spec.size();
                const std::string one = spec.substr(start, end - start);
                if (const size_t bar = one.find('|'); bar != std::string::npos) moves.push_back({ one.substr(0, bar), one.substr(bar + 1) });
                start = end + 1;
            }
            std::string why;
            if (m_Assets.MoveNow(moves, std::string(var) == "MDB_MOVE_ASSET", why)) LOG_INFO("{}: {}", var, m_Assets.Status());
            else LOG_WARN("{}: not done: {}", var, why);
        }
        if (EnvVar("MDB_CHECK_REFERENCES") == "1") {
            const auto missing = AssetRefs::FindMissing(m_Assets.ProjectDir(), m_Assets.Absolute(""));
            LOG_INFO("References to missing files: {}", missing.size());
            for (const auto& m : missing)
                LOG_INFO("  {} ({} uses, first {}:{}){}", m.Target, m.Uses.size(), m.Uses[0].File, m.Uses[0].Line,
                    m.Candidates.empty() ? "" : ", same name: " + m.Candidates[0]);
        }
        if (auto sv = EnvVar("MDB_SAVE_SCENE"); !sv.empty()) SaveScene(sv);
        if (auto dl = EnvVar("MDB_OPEN_DIALOGUE"); !dl.empty()) {     // "Dialogues/x.json" or "Dialogues/x.json#7" (selects node 7)
            const size_t hash = dl.find('#');
            m_Dialogue.Open(dl.substr(0, hash));
            if (hash != std::string::npos) m_Dialogue.Select(std::atoi(dl.c_str() + hash + 1));
            if (EnvVar("MDB_SAVE_DIALOGUE") == "1") m_Dialogue.SaveIfNamed();   // re-save it through the editor
            m_ShowDialogue = true;
        }
        // Every edit in the AnimGraph Editor goes live at once: the animators using that file play the new graph
        // (their states are kept by id), and so does anything that loads it from now on (until saved or discarded). A shared
        // machine file reaches every graph using it: each animator's graph is fetched again (resolved anew if it changed).
        m_AnimGraph.OnChanged = [this](const std::string& path, std::shared_ptr<const Engine::AnimGraph> graph) {
            m_Resources->SetAnimGraph(path, graph);
            for (auto [e, an] : m_Scene.Registry().view<Engine::AnimatorComponent>().each())
                if (!an.Graph.empty())
                    if (auto g = m_Resources->LoadAnimGraph(an.Graph); g && g != an.GraphData) an.GraphData = g;
        };
        // Every edit in the Behavior Tree Editor goes live: entities running that file start the new tree (until saved or discarded)
        m_BehaviorTree.OnChanged = [this](const std::string& path, std::shared_ptr<const Engine::BehaviorTree> tree) {
            m_Session->Scripts().SetBehaviorTreeOverride(path, std::move(tree));
        };
        // The Database window: every edit goes live (a running game reads the new values), and in Edit mode the
        // NPCs placed in the scene take a changed model, height, graph, script or body at once
        m_Database.OnChanged = [this](std::shared_ptr<const Engine::GameDatabase> db) {
            using namespace Engine;
            m_Resources->SetDatabase(db);
            if (m_PlayState == PlayState::Edit && m_LastDb) {
                const auto res = m_Resources->Registry();
                for (auto [e, n] : m_Scene.Registry().view<NpcComponent>().each()) {
                    const NpcDef* now = db->Npc(n.Id);
                    const NpcDef* before = m_LastDb->Npc(n.Id);
                    if (!now || !before) continue;
                    if (now->Model != before->Model || now->Height != before->Height || now->AnimGraph != before->AnimGraph ||
                        now->Script != before->Script || now->Collider != before->Collider || now->Radius != before->Radius)
                        Characters::ApplyLook(m_Scene, e, *now, res);
                }
            }
            m_LastDb = db;
        };
        m_Database.OnOpenDialogue = [this](const std::string& p) { m_Dialogue.Open(p); m_ShowDialogue = true; ImGui::SetWindowFocus("###DialogueEditor"); };
        m_Database.OnOpenAnimGraph = [this](const std::string& p) { m_AnimGraph.Open(p); m_ShowAnimGraph = true; };
        m_Database.OnIdRenamed = [this](const std::string& kind, const std::string& from, const std::string& to) { RenameIdEverywhere(kind, from, to); };
        m_Database.OnPlaceNpc = [this](const std::string& id) { PlaceNpc(id, m_Camera->Position + m_Camera->GetFront() * 4.0f); };
        m_Database.TextureId = [this](const std::string& p) -> uint32_t { auto t = m_Resources->LoadTexture(p); return t ? t->GetID() : 0; };
        m_Strings.OnSaved = [this]() { Engine::Localization::Get().Refresh(); };   // the game's tables follow at once
        if (EnvVar("MDB_OPEN_PROFILER") == "1") m_ShowProfiler = true;
        // The script debugger: a script that hits a breakpoint waits in RunDebugBreak, which draws the editor's paused UI
        m_DebuggerWin.AssetDir = Projects::Current().AssetDir();
        m_DebuggerWin.EngineDir = Projects::EngineDir();
        if (std::filesystem::is_directory(std::filesystem::u8path(Projects::Current().AssetDir() + "Scripts")))
            Projects::WriteLuaConfig(Projects::Current(), false);   // Lua IntelliSense for VS Code (kept if there is one)
        m_DebuggerWin.OnSaved = [this](const std::string& file) {   // saved during Play: scripts reload (as F5)
            if (m_PlayState != PlayState::Edit && m_DebuggerWin.ReloadOnSave) { m_ReloadScripts = true; LOG_INFO("Saved {}: reloading scripts", file); }
        };
        Engine::ScriptDebugger::Get().SetHandler([this](Engine::DebugBreak& b) { return RunDebugBreak(b); });
        // test hooks: MDB_BREAKPOINT=Scripts/x.lua:12[;...], MDB_OPEN_DEBUGGER=1 | Scripts/x.lua, MDB_BREAK_ON_ERROR=1
        std::stringstream bps(EnvVar("MDB_BREAKPOINT"));
        for (std::string bp; std::getline(bps, bp, ';');) {
            const size_t c = bp.rfind(':');
            if (c != std::string::npos && c > 0) {
                Engine::ScriptDebugger::Get().SetBreakpoint(bp.substr(0, c), std::atoi(bp.c_str() + c + 1), true);
                m_DebuggerWin.OpenFile(bp.substr(0, c));
                m_ShowDebugger = true;
            }
        }
        if (auto od = EnvVar("MDB_OPEN_DEBUGGER"); !od.empty()) { m_ShowDebugger = true; if (od != "1") m_DebuggerWin.OpenFile(od); }
        if (EnvVar("MDB_BREAK_ON_ERROR") == "1") Engine::ScriptDebugger::Get().SetBreakOnError(true);
        if (EnvVar("MDB_OPEN_NETWORK") == "1") m_ShowNetwork = true;    // test hook: Window > Network
        if (EnvVar("MDB_OPEN_REPLAYS") == "1") m_ShowReplays = true;   // test hook: Window > Replays   // test hook: the Profiler window (starts recording)
        if (auto os = EnvVar("MDB_OPEN_STRINGS"); !os.empty()) {   // test hook: the String Tables window ("1" or a key)
            m_ShowStrings = true;
            if (os != "1") m_Strings.SelectKey(os);
            if (EnvVar("MDB_SAVE_STRINGS") == "1") m_Strings.Save();   // re-save every table through the editor
        }
        // The Quests window: edits go live; while playing it shows the game's log and its buttons drive it
        m_Quests.OnChanged = [this](std::shared_ptr<const Engine::QuestBook> book) { m_Resources->SetQuests(std::move(book)); };
        m_Quests.OnCommand = [this](const std::string& cmd, const std::string& id) {
            if (!m_Session->Scripts().QuestCommand(cmd, id)) LOG_WARN("Quest {}: can't {} it now", id, cmd);
        };
        if (auto oq = EnvVar("MDB_OPEN_QUESTS"); !oq.empty()) {   // test hook: the Quests window ("1" or a quest id)
            m_ShowQuests = true;
            if (oq != "1") m_Quests.Select(oq);
            if (EnvVar("MDB_SAVE_QUESTS") == "1") m_Quests.Save();   // re-save it through the editor
        }
        if (auto od = EnvVar("MDB_OPEN_DATABASE"); !od.empty()) {   // test hook: the Database window ("1", "npc:<id>", "item:<id>")
            m_ShowDatabase = true;
            if (od.rfind("npc:", 0) == 0) m_Database.SelectNpc(od.substr(4));
            if (od.rfind("item:", 0) == 0) m_Database.SelectItem(od.substr(5));
            if (EnvVar("MDB_SAVE_DATABASE") == "1") m_Database.Save();   // re-save it through the editor
        }
        // The UI Editor: every edit goes live (ui.show draws the new layout at once while playing)
        m_UIEditor.OnChanged = [this](const std::string& path, std::shared_ptr<const Engine::UIDocument> doc) { m_Resources->SetUIDocument(path, doc); };
        m_UIEditor.TextureId = [this](const std::string& p) -> uint32_t { auto t = m_Resources->LoadTexture(p); return t ? t->GetID() : 0; };
        // The Material Editor: every edit goes live on every part and terrain layer using the file
        m_MaterialEditor.SetResources(m_Resources.get());
        m_ShaderGraph.SetResources(m_Resources.get());
        m_ShaderGraph.TextureId = [this](const std::string& p) -> uint32_t { auto t = p == "checker" ? m_Checker : m_Resources->LoadTexture(p); return t ? t->GetID() : 0; };
        if (auto sg = EnvVar("MDB_OPEN_SHADERGRAPH"); !sg.empty()) {   // test hook: "Shaders/x.shadergraph"
            m_ShaderGraph.Open(sg);
            if (auto pr = EnvVar("MDB_SHADERGRAPH_PRESET"); !pr.empty()) m_ShaderGraph.LoadPreset(pr);   // test hook: replace it with a preset
            if (EnvVar("MDB_SAVE_SHADERGRAPH") == "1") m_ShaderGraph.Save();
            m_ShowShaderGraph = true;
        }
        // The Visual Script Editor: saving a graph while playing reloads the scripts (as F5), so the change runs at once
        m_VisualScript.OnSaved = [this](const std::string& file) {
            if (m_PlayState != PlayState::Edit) { m_ReloadScripts = true; LOG_INFO("Saved {}: reloading scripts", file); }
        };
        if (auto vs = EnvVar("MDB_OPEN_VSCRIPT"); !vs.empty()) {   // test hook: "Scripts/x.scriptgraph"
            m_VisualScript.Open(vs);
            if (EnvVar("MDB_SAVE_VSCRIPT") == "1") m_VisualScript.Save();
            m_ShowVisualScript = true;
        }
        if (EnvVar("MDB_VSCRIPT_EDITOR_TEST") == "1") {   // test hook (Scripts/vscript_test.lua): the editor's own checks
            m_VisualScript.SelfTest([](const std::string& name, bool ok, const std::string& detail) {
                LOG_INFO("vscript_test: {} {}{}", ok ? "PASS" : "FAIL", name, detail.empty() ? "" : "  (" + detail + ")");
            });
            std::error_code ec;
            std::filesystem::remove_all(std::filesystem::u8path(Projects::Current().AssetDir() + "Scripts/_vs_editor_test"), ec);
            m_VisualScript.Close();
        }
        m_MaterialEditor.TextureId = [this](const std::string& p) -> uint32_t { auto t = m_Resources->LoadTexture(p); return t ? t->GetID() : 0; };
        m_MaterialEditor.OnEditGraph = [this](const std::string& g) { m_ShaderGraph.Open(g); m_ShowShaderGraph = true; ImGui::SetWindowFocus("###ShaderGraph"); };
        if (auto mf = EnvVar("MDB_OPEN_MATERIAL"); !mf.empty()) {   // test hook: "Materials/x.mat"
            m_MaterialEditor.Open(mf);
            if (EnvVar("MDB_SAVE_MATERIAL") == "1") m_MaterialEditor.Save();   // re-save it through the editor
            m_ShowMaterialEditor = true;
        }
        if (auto sq = EnvVar("MDB_OPEN_SEQUENCE"); !sq.empty()) {   // test hook: "Sequences/x.json"
            m_Sequencer.Open(sq);
            if (EnvVar("MDB_SAVE_SEQUENCE") == "1") m_Sequencer.SaveIfNamed();   // re-save it through the editor
            if (auto t = EnvVar("MDB_SEQUENCE_PREVIEW"); !t.empty()) m_SeqPreviewHook = std::stof(t);   // preview at that time (once the scene is in)
            if (EnvVar("MDB_SEQUENCE_FLOAT") == "1") m_FloatSequencer = 30;
            if (auto c = EnvVar("MDB_SEQUENCE_CURVES"); !c.empty()) {   // the Curves panel on track <n> (1-based)
                m_Sequencer.SetCurveView(true);
                m_Sequencer.SetSelection(std::max(std::atoi(c.c_str()) - 1, 0), 0);
            }
            m_ShowSequencer = true;
        }
        if (auto af = EnvVar("MDB_ASSETS_FOLDER"); !af.empty()) {   // test hook: the Assets panel on that folder, in front
            m_Assets.SetFolder(af == "." ? "" : af);
            m_ShowAssets = true;
            m_FocusAssetsLater = 3;
        }
        if (auto ul = EnvVar("MDB_OPEN_UI"); !ul.empty()) {   // test hook: "UI/x.json[#widget name]"
            const size_t hash = ul.find('#');
            m_UIEditor.Open(ul.substr(0, hash));
            if (hash != std::string::npos) m_UIEditor.SelectName(ul.substr(hash + 1));
            if (EnvVar("MDB_SAVE_UI") == "1") m_UIEditor.SaveIfNamed();   // re-save it through the editor
            m_ShowUIEditor = true;
        }
        if (auto ag = EnvVar("MDB_OPEN_ANIMGRAPH"); !ag.empty()) {   // test hook: "AnimGraphs/x.json" or "...json#State" (selects it)
            const size_t hash = ag.find('#');
            m_AnimGraph.Open(ag.substr(0, hash));
            if (hash != std::string::npos) m_AnimGraph.SelectState(ag.substr(hash + 1));
            if (EnvVar("MDB_SAVE_ANIMGRAPH") == "1") m_AnimGraph.SaveIfNamed();   // re-save it through the editor
            m_ShowAnimGraph = true;
        }
        if (auto bt = EnvVar("MDB_OPEN_BEHAVIOR"); !bt.empty()) {   // test hook: "BehaviorTrees/x.json" or "...json#Node name"
            const size_t hash = bt.find('#');
            m_BehaviorTree.Open(bt.substr(0, hash));
            if (hash != std::string::npos) m_BehaviorTree.SelectNamed(bt.substr(hash + 1));
            if (EnvVar("MDB_SAVE_BEHAVIOR") == "1") m_BehaviorTree.SaveIfNamed();   // re-save it through the editor
            m_ShowBehaviorTree = true;
        }
        if (EnvVar("MDB_TEST_PICK_FOLDER") == "1")                // test hook: the folder picker must show (it once hung)
            LOG_INFO("Picked: '{}'", Platform::PickFolder("Test: pick a folder", Projects::Current().Root));
        if (auto out = EnvVar("MDB_BUILD_GAME"); !out.empty()) {   // File > Build Game into <out> (the editor waits for it on quit)
            // MDB_BUILD_WEB=1: the web build instead (Emscripten; see Tools/build_web.ps1)
            // MDB_BUILD_CHECK=1: only the check before building (logged), no build
            if (EnvVar("MDB_BUILD_WEB") == "1") m_BuildTarget = GameBuilder::Target::Web;
            m_BuildProfile = EnvVar("MDB_BUILD_PROFILE");                // a project.json profile (a demo build)
            m_BuildOutput = out;
            RunBuildCheck();
            LogBuildCheck(*m_BuildCheck);
            if (EnvVar("MDB_BUILD_CHECK") == "1") { m_AskBuild = true; m_BuildCheckOnly = true; }   // shows its window too
            else {
                if (m_BuildCheck->Ok()) m_Builder.Start(BuildProject(), Projects::EngineDir(), out, m_BuildTarget, *m_BuildCheck);
                else LOG_ERROR("Build Game: not built, the check found errors");
            }
            m_ShowBuildGame = true;
        }
        // MDB_GAME_CAMERA=0: Play leaves the Scene view in front (Play > Show the Game View on Play off), so overlays show in captures
        if (EnvVar("MDB_GAME_CAMERA") == "0") m_FocusGameOnPlay = false;
        // MDB_GAME_VIEW=split (the Game view docked right of the Scene view: both draw) | float (torn off: its own OS window
        // beside the editor's), for screen captures and tests
        m_GameViewHook = EnvVar("MDB_GAME_VIEW");
        // Test hooks for the viewport: MDB_VIEW_MODE=wireframe|xray|solid|textured|rendered, MDB_SELECT=<entity name>
        if (auto vm = EnvVar("MDB_VIEW_MODE"); !vm.empty()) {
            if (vm == "wireframe" || vm == "xray") m_ViewMode = ViewMode::Wireframe;
            else if (vm == "solid") m_ViewMode = ViewMode::Solid;
            else if (vm == "textured") m_ViewMode = ViewMode::Textured;
            m_WireXRay = vm == "xray";
        }
        m_PendingSelect = EnvVar("MDB_SELECT");     // selected once the scene has it (loads are queued)
        m_PendingHide = EnvVar("MDB_HIDE");         // hidden in the Viewport once the scene has them (the Hierarchy eye)
        // MDB_TERRAIN_TOOL=raise|smooth|flatten|noise|paint[:layer 1-4]|hole|scatter[:items]: that terrain brush is chosen (with MDB_SELECT=Terrain)
        if (auto tt = EnvVar("MDB_TERRAIN_TOOL"); !tt.empty()) {
            using T = TerrainEditor::Tool;
            const std::string tool = tt.substr(0, tt.find(':'));
            m_TerrainEditor.SetTool(tool == "raise" ? T::Raise : tool == "smooth" ? T::Smooth : tool == "flatten" ? T::Flatten
                                  : tool == "noise" ? T::Noise : tool == "paint" ? T::Paint : tool == "hole" ? T::Hole : tool == "scatter" ? T::Scatter : T::None);
            // scatter:<path>[,<path>...]: the items to scatter
            if (tool == "scatter" && tt.size() > 8) {
                std::stringstream items(tt.substr(8));
                for (std::string p; std::getline(items, p, ',');) m_TerrainEditor.Scatter().Items.push_back({ p, 1.0f, 1.0f });
            }
            if (tool == "paint" && tt.size() > 6) m_TerrainEditor.SetPaintLayer(std::atoi(tt.c_str() + 6) - 1);
        }
        if (EnvVar("MDB_MOTION_VECTORS") == "1") m_Renderer->ShowMotionVectors = true;   // Viewport > Debug > Motion Vectors
        if (EnvVar("MDB_LIGHT_CLUSTERS") == "1") m_Scene.ClusterDebug = true;                // Viewport > Debug > Light Clusters
        if (EnvVar("MDB_AO_DEBUG") == "1") m_Renderer->Post.AODebug = true;                  // Viewport > Debug > Ambient Occlusion Only
        if (EnvVar("MDB_LOD_LEVELS") == "1") m_Scene.TintLodLevels = true;                     // Viewport > Debug > LOD Levels
        if (auto te = EnvVar("MDB_TERRAIN_LOD_ERROR"); !te.empty()) m_Scene.Lod.TerrainError = std::max(0.0f, std::strtof(te.c_str(), nullptr));
        if (EnvVar("MDB_SHADOW_ATLAS") == "1") m_ShowShadowAtlas = true;                    // Viewport > Debug > Shadow Atlas
        if (auto p = EnvVar("MDB_PREVIEW_ASSET"); !p.empty()) m_Preview.SetAsset(p);   // the Inspector's model preview
        HookHistory();
        m_History.Reset(m_Scene, m_Selected, m_Resources->Registry());
        if (EnvVar("MDB_PREFAB_STAGE_TEST") == "1") RunPrefabStageTest();   // before Play (Scripts/prefab_stage_test.lua)
        if (EnvVar("MDB_SEQUENCE_EDITOR_TEST") == "1") RunSequencerSelfTest();   // (Scripts/sequence_record_test.lua)
        if (EnvVar("MDB_REFACTOR_TEST") == "1") RunRefactorSelfTest();   // asset move undo, id renames (Scripts/refactor_test.lua)
        if (EnvVar("MDB_SCRIPT_EDITOR_TEST") == "1") RunScriptEditorSelfTest();   // the Script Editor (Scripts/script_editor_test.lua)
        if (EnvVar("MDB_STRINGS_TEST") == "1")       // the String Tables editor (Scripts/strings_test.lua)
            RunStringTableSelfTest(Projects::Current().Root, Projects::Current().AssetDir());
        if (auto p = EnvVar("MDB_OPEN_PREFAB"); !p.empty()) OpenPrefabStage(p);   // prefab mode on that prefab
        // (with MDB_SCATTER_FILL, Play starts after the fill)
        if (EnvVar("MDB_AUTOPLAY") == "1" && EnvVar("MDB_SCATTER_FILL") != "1") m_PlayCmd = PlayCmd::Play;
        if (auto q = EnvVar("MDB_QUIT_AFTER"); !q.empty()) m_QuitAfter = std::strtof(q.c_str(), nullptr);
        if (EnvVar("MDB_NO_VSYNC") == "1") GetWindow().SetVSync(false);   // test hook: uncapped frame rate, for timing

        // The starting point for undo, unless the scene came straight from its file (LoadScene then read the history
        // kept from the last session, if any)
        if (!(loaded && !demoLevel && EnvVar("MDB_TEST_SCRIPT").empty())) {
            m_History.Reset(m_Scene, m_Selected, m_Resources->Registry());
            m_HistoryFor.clear();
        }
        if (EnvVar("MDB_HISTORY_TEST") == "1") RunHistorySelfTest();   // (Scripts/history_test.lua)
        if (EnvVar("MDB_MULTI_EDIT_TEST") == "1") RunMultiEditSelfTest();   // (Scripts/multi_edit_test.lua)
        if (EnvVar("MDB_EDITOR_QOL_TEST") == "1") StartQolTest();          // (Scripts/editor_qol_test.lua), over frames

        if (Engine::Gfx::IsGL()) glClearColor(0.05f, 0.05f, 0.08f, 1.0f);
        LOG_INFO("Editor ready. Help > Controls lists the shortcuts (Alt+mouse moves the camera, W/E/R the gizmo, Ctrl+P plays).");
    }

    void OnUpdate(float dt) override {
        using namespace Engine;

        if (m_PendingNewScene) { m_PendingNewScene = false; NewScene(); }
        m_Scene.StudioLight.On = !m_Stages.empty() && m_StageStudioLight;   // prefab mode: a sun of its own
        CrashHandler::SetContext("Project", Projects::Current().Title + " (" + Projects::Current().Root + ")");
        CrashHandler::SetContext("Scene", m_SceneFile);
        CrashHandler::SetContext("Mode", !m_Stages.empty() ? "prefab mode" : m_PlayState == PlayState::Edit ? "edit" : "play");
        if (m_PlayState == PlayState::Edit) StepQolTest();
        if (m_ToggleFullscreen) { m_ToggleFullscreen = false; GetWindow().SetFullscreen(!GetWindow().IsFullscreen()); }
        if (!m_PendingSceneLoad.empty()) {   // a requested environment bakes in this frame's Render
            LoadScene(m_PendingSceneLoad);
            m_PendingSceneLoad.clear();
        }
        else if (m_SeqPreviewHook >= 0.0f) { m_Sequencer.PreviewAt(m_Scene, m_SeqPreviewHook); m_SeqPreviewHook = -1.0f; }

        // Undo history: once an interaction is over (nothing held or being edited), record the
        // scene if it changed. A whole drag or typed name becomes one step this way.
        const bool interacting = ImGui::IsAnyItemActive() || m_GizmoBusy
            || ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsMouseDown(ImGuiMouseButton_Right)
            || ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        Engine::Rumble::SetPaused(m_PlayState == PlayState::Paused);   // Pause stills the pad
        if (m_PlayState == PlayState::Edit && m_MaybeChanged && !interacting && !m_Sequencer.Previewing()) {   // (a sequence preview: later)
            PROFILE_SCOPE("Undo history check");
            m_History.Track(m_Scene, m_Selected, m_Resources->Registry());
            m_MaybeChanged = false;
        }
        if (m_PlayState == PlayState::Edit && !interacting) UpdatePrefabStages();
        UpdateTitle();

        dt = std::min(dt, 0.1f);   // a long hitch (like baking an environment) shouldn't fling the simulation

        // Test hook: MDB_QUIT_AFTER=<seconds> closes the app on its own
        m_RunTime += dt;
        if (m_QuitAfter > 0.0f && m_RunTime >= m_QuitAfter) Close();

        switch (m_PlayCmd) {
        case PlayCmd::Play:
            if (m_PlayState == PlayState::Edit && !m_Stages.empty()) LOG_WARN("Leave prefab mode before playing (the scene is put away)");
            else if (m_PlayState == PlayState::Edit) { StartPlay(); m_Session->NewGame(m_SceneFile); m_Session->Start(); }
            break;
        case PlayCmd::Stop:   // the session first: Restore invalidates every entity handle
            if (m_PlayState != PlayState::Edit) {
                m_Sequencer.FinishRecording(m_Session->Scripts());   // a Sequencer recording keeps what it took
                m_Session->Stop();
                if (m_Session->SceneReplaced()) ApplyRenderSettings(m_PlaySettings);   // a level change brought its own
                StopPlay();
            }
            break;
        case PlayCmd::Pause:
            if (m_PlayState == PlayState::Play)        m_PlayState = PlayState::Paused;
            else if (m_PlayState == PlayState::Paused) m_PlayState = PlayState::Play;
            break;
        case PlayCmd::Step:
            if (m_PlayState == PlayState::Paused) m_StepFrame = true;
            break;
        case PlayCmd::Restart:   // the current level again, as it was entered (the session does it next frame)
            if (m_PlayState != PlayState::Edit) m_Session->RequestRestart();
            break;
        default: break;
        }
        m_PlayCmd = PlayCmd::None;
        m_Session->Audio().SetPaused(m_PlayState == PlayState::Paused);
        // input.lock_mouse: only while playing with the Game view focused (Esc stops Play)
        m_Session->Scripts().SetMouseLookAllowed(m_PlayState == PlayState::Play && m_GameFocused && m_GameVisible);
        const bool gameKeys = m_PlayState == PlayState::Play && m_GameFocused;   // the Game view has the keyboard

        if (m_ReloadScripts) {
            m_ReloadScripts = false;
            if (m_PlayState != PlayState::Edit) m_Session->Scripts().Reload(m_Scene);
        }

        // Typing: into an ImGui text box, or into a game text field (ui.input) while playing: shortcuts stay off
        const bool gameTyping = m_PlayState == PlayState::Play && m_Session->Scripts().WantsKeyboard();
        const bool codeTyping = m_ShowDebugger && m_DebuggerWin.IsFocused();   // the Script Editor has the keyboard
        const bool typing = ImGui::GetIO().WantTextInput || gameTyping || codeTyping;

        bool kesc = EdgePressed(Key::Escape, m_EscDown);
        bool kp = EdgePressed(Key::P, m_PDown);
        const bool dialogueKeys = (m_ShowDialogue && m_Dialogue.IsFocused()) || (m_ShowAnimGraph && m_AnimGraph.IsFocused()) || (m_ShowBehaviorTree && m_BehaviorTree.IsFocused()) ||
                                  (m_ShowDatabase && m_Database.IsFocused()) || (m_ShowQuests && m_Quests.IsFocused()) || (m_ShowUIEditor && m_UIEditor.IsFocused()) || (m_ShowSequencer && m_Sequencer.IsFocused()) ||
                                  (m_ShowMaterialEditor && m_MaterialEditor.IsFocused()) || (m_ShowShaderGraph && m_ShaderGraph.IsFocused()) ||
                                  (m_ShowVisualScript && m_VisualScript.IsFocused()) || (m_ShowStrings && m_Strings.IsFocused());   // those editors have their own shortcuts
        // A closable game panel is up (inventory, a menu): Escape is its Back, not Stop
        const bool gameBack = gameKeys && m_Session->Scripts().WantsBack();
        if (!typing && kesc && !dialogueKeys && !gameBack) {
            if (m_PlayState != PlayState::Edit) m_PlayCmd = PlayCmd::Stop;
            else if (!m_Stages.empty()) RequestStageBack(m_Stages.size() - 1);   // prefab mode: Esc goes back one level
            else RequestQuit();
        }

        // Ctrl shortcuts (Edit mode, not while typing or in the middle of a drag)
        const bool ctrl = ImGui::GetIO().KeyCtrl, shift = ImGui::GetIO().KeyShift;
        const bool kz = EdgePressed(Key::Z, m_ZDown), ky = EdgePressed(Key::Y, m_YDown);
        const bool kd = EdgePressed(Key::D, m_DDown), ks = EdgePressed(Key::S, m_SDown);
        const bool kn = EdgePressed(Key::N, m_NDown);
        const bool ka = EdgePressed(Key::A, m_ADown);
        const bool kgGroup = ctrl && Engine::Input::IsKeyDown(Key::G) && !m_GDown;   // Ctrl+G (G's edge is read below)
        SyncSelection();
        if (EdgePressed(Key::F11, m_F11Down)) m_ToggleFullscreen = true;
        if (ctrl && !typing && !interacting && !dialogueKeys && m_PlayState == PlayState::Edit) {
            if (kz && !shift) UndoStep();
            if (ky || (kz && shift)) RedoStep();
            if (kd) DuplicateSelected();
            if (!m_Stages.empty()) { if (ks && !shift) SavePrefabStage(); }   // prefab mode: Ctrl+S writes the prefab
            else if (ks && shift) m_OpenSaveAs = true;
            else if (ks) SaveScene(m_SceneFile);
            if (kn && !shift) RequestNewScene();
            if (kgGroup) GroupSelected();
            if (ka) SelectAll();
        }

        bool f5 = EdgePressed(Key::F5, m_F5Down);
        bool f = EdgePressed(Key::F, m_FDown);
        bool g = EdgePressed(Key::G, m_GDown);
        bool f1 = EdgePressed(Key::F1, m_F1Down);
        bool kw = EdgePressed(Key::W, m_WDown);
        bool ke = EdgePressed(Key::E, m_EDown);
        bool kr = EdgePressed(Key::R, m_RDown);
        bool kq = EdgePressed(Key::Q, m_QDown);
        bool knSpawn = kn && !ctrl;                      // plain N spawns a cube (Ctrl+N is New Scene)
        bool kdel = EdgePressed(Key::Delete, m_DelDown);
        bool kt = EdgePressed(Key::T, m_TDown);
        bool kh = EdgePressed(Key::H, m_HDown);
        const bool kShade[4] = { EdgePressed(Key::Num1, m_Num1Down), EdgePressed(Key::Num2, m_Num2Down),
                                 EdgePressed(Key::Num3, m_Num3Down), EdgePressed(Key::Num4, m_Num4Down) };
        if (kp && ImGui::GetIO().KeyCtrl)
            m_PlayCmd = (m_PlayState == PlayState::Edit) ? PlayCmd::Play : PlayCmd::Stop;

        // The Game view focused while playing: the game owns the keyboard: only Esc, Ctrl+P, F1 and F5 stay
        const bool editorKeys = !typing && !gameKeys && !dialogueKeys;
        if (!editorKeys) knSpawn = f = g = kw = ke = kr = kq = kdel = kt = kh = false;

        if (!typing) {
            if (f5) {
                m_Renderer->ReloadShaders();
                m_GameRenderer->ReloadShaders();
                m_Preview.ReloadShaders();
                m_MaterialEditor.ReloadShaders();
                m_ShaderGraph.ReloadShaders();
                m_Resources->RefreshShaderGraphs([this](const std::string& p) { return m_ShaderGraph.Holds(p); });
                m_Resources->RefreshMaterials([this](const Engine::MaterialAsset& m) { return m_MaterialEditor.Holds(m); });
                if (m_PlayState != PlayState::Edit) m_ReloadScripts = true;   // applied next frame
            }
            if (knSpawn) SpawnCube();
            if (f && !ImGui::GetIO().KeyAlt && !m_Preview.PictureHovered()) FrameSelected();   // over the preview: its own F
            if (kdel) DeleteSelected();
            if (g && !ctrl) DeleteLastSpawned();
            if (f1) m_ShowUI = !m_ShowUI;
            // H: hide the selection in the Viewport (or show it, if all of it is hidden); Alt+H: show everything
            if (kh && !ctrl && m_PlayState == PlayState::Edit) {
                if (ImGui::GetIO().KeyAlt) m_HiddenIDs.clear();
                else ToggleHidden(m_Selection);
            }
            if (!ImGui::GetIO().KeyAlt) {
                if (kq || kw || ke || kr) m_TerrainEditor.SetTool(TerrainEditor::Tool::None);   // back to selecting / the gizmo
                if (kq) m_SelectTool = true;
                if (kw) { m_SelectTool = false; m_GizmoOp = ImGuizmo::TRANSLATE; }
                if (ke) { m_SelectTool = false; m_GizmoOp = ImGuizmo::ROTATE; }
                if (kr) { m_SelectTool = false; m_GizmoOp = ImGuizmo::SCALE; }
            }
            // 1-4: Wireframe / Solid / Textured / Rendered (pressing 1 again in wireframe toggles X-ray)
            if (editorKeys && !ctrl && !ImGui::GetIO().KeyAlt && !shift) {
                for (int i = 0; i < 4; i++) {
                    if (!kShade[i]) continue;
                    if (i == 0 && m_ViewMode == ViewMode::Wireframe) m_WireXRay = !m_WireXRay;
                    m_ViewMode = (ViewMode)i;
                }
            }
            if (kt && m_PlayState == PlayState::Play)
                SpawnBody(true, m_Camera->Position + m_Camera->GetFront() * 1.5f, m_Camera->GetFront() * 14.0f, false);
        }

        // Render at the Scene and Game panels' sizes (from last frame's UI; the Game view takes the Scene's until it shows)
        const uint32_t vw = (uint32_t)std::max(m_ViewportSize.x, 1.0f), vh = (uint32_t)std::max(m_ViewportSize.y, 1.0f);
        const float aspect = (float)vw / (float)vh;
        const ImVec2 gameSize = m_GameSize.x >= 1.0f && m_GameSize.y >= 1.0f ? m_GameSize : m_ViewportSize;
        const uint32_t gw = (uint32_t)std::max(gameSize.x, 1.0f), gh = (uint32_t)std::max(gameSize.y, 1.0f);
        const float gameAspect = (float)gw / (float)gh;

        m_Camera->SetAspect(aspect);
        // Maya-style navigation (gathered by the Viewport panel during the last UI pass)
        switch (m_NavMode) {
            case NavMode::Orbit: m_Camera->Orbit(m_NavDx, m_NavDy); break;
            case NavMode::Pan:   m_Camera->Pan(m_NavDx, m_NavDy, (float)vh); break;
            case NavMode::Dolly: m_Camera->Dolly((m_NavDx - m_NavDy) * 0.01f); break;
            default: break;
        }
        if (m_NavWheel != 0.0f) m_Camera->Dolly(m_NavWheel * 0.15f);
        m_NavDx = m_NavDy = m_NavWheel = 0.0f;
        m_Camera->Refresh();

        const bool simulate = m_PlayState == PlayState::Play || m_StepFrame;
        if (simulate) {
            // A save loaded, a level change or a restart (asked for last frame): the session replaces
            // the scene, and the new level brings its render settings (put back on Stop)
            {
                Engine::SceneSettings s = GatherSettings();
                if (m_Session->ApplyPending(s)) {
                    m_Renderer->ApplySettings(s);
                    m_Renderer->ResetTemporalHistory();   // a new level: a camera cut
                    m_GameRenderer->ResetTemporalHistory();
                    ClearSelection();             // the old handles are gone
                    m_Spawned.clear();
                }
                m_LoadAlpha = m_Session->UpdateLoadingScreen(dt, m_LoadProgress);
            }
            // ui.button / ui.mouse: the pointer over the viewport (last frame's layout), only while
            // looking through the game camera (otherwise clicks belong to the editor)
            {
                const ImVec2 mp = ImGui::GetIO().MousePos;
                const float px = (mp.x - m_GameOrigin.x) / std::max(gameSize.x, 1.0f);
                const float py = (mp.y - m_GameOrigin.y) / std::max(gameSize.y, 1.0f);
                const bool over = m_GameHovered;
                m_Session->Scripts().SetPointer(px, py, over, ImGui::IsMouseDown(ImGuiMouseButton_Left),
                    over ? ImGui::GetIO().MouseWheel : 0.0f, ImGui::IsMouseDown(ImGuiMouseButton_Right));
                m_Session->Scripts().SetViewAspect(gameAspect);   // for scene.screen_ray
                // Typing reaches the game's text fields while the Game view has the keyboard (not an ImGui text box)
                m_Session->Scripts().SetKeyboard(m_GameFocused && !ImGui::GetIO().WantTextInput);
            }
            { PROFILE_SCOPE("Session update"); m_Session->Update(dt, m_StepFrame); }   // scene.restart() is handled by the session
            if (m_Session->Scripts().ConsumeQuitRequest()) m_PlayCmd = PlayCmd::Stop;   // scene.quit(): the editor stops Play
        }
        else {
            PROFILE_SCOPE("Edit-mode scene update");
            m_Scene.UpdateOrbitPositions();
            m_Scene.UpdateAnimations(0.0f);   // pose animated models at their current time (scrubbing works)
            if (m_PlayState == PlayState::Edit) m_Scene.UpdateParticles(dt);   // a live preview while editing (not while paused)
        }
        m_StepFrame = false;

        // The Game view looks through the scene's primary camera (after scripts moved it this frame), in Edit mode too
        // (a Sequencer preview with Camera view brings it to the front); the Scene view through the editor camera
        const bool hadGameCamera = m_GameHasCamera;
        m_GameHasCamera = m_Session->UpdateGameCamera(*m_GameCamera, gameAspect);
        if (!m_GameHasCamera) {               // no camera in the scene: the Game view follows the editor camera (as Play did before)
            *m_GameCamera = *m_Camera;
            m_GameCamera->SetAspect(gameAspect);
        }
        if (m_GameHasCamera != hadGameCamera) m_GameRenderer->ResetTemporalHistory();   // a camera came or went: a cut
        if (m_Scene.CameraCuts != m_CameraCuts) { m_CameraCuts = m_Scene.CameraCuts; m_GameRenderer->ResetTemporalHistory(); }   // a sequence cut
        {
            const bool seqCamera = m_PlayState == PlayState::Edit && m_ShowSequencer && m_Sequencer.WantsCameraView();
            if (seqCamera && !m_SeqCameraShown && !m_GameVisible) { m_GameView = true; m_FocusGameTab = 30; }
            m_SeqCameraShown = seqCamera;
        }
        Camera& view = ViewCamera();
        m_Session->SetListener(m_PlayState != PlayState::Edit && m_GameHasCamera ? *m_GameCamera : view);   // heard where the game is seen

        // Shading and the selection outline are editor views (the Scene view): the Game view shows the game as it is
        m_Renderer->Mode = m_ViewMode;
        m_Renderer->XRay = m_WireXRay;
        m_Renderer->ShowGrid = m_ShowGrid;
        m_Renderer->CameraEffectsOn = m_EditCameraFx;   // depth of field / motion blur in the Scene view only when asked for
        m_Renderer->RenderScale = 1.0f;                 // (editor clicks read the scene's ID and depth pixels at the view's size)
        m_Renderer->Dynamic.Enabled = false;
        // The Game view: the level's render settings (Scene Settings edits the Scene view's renderer: copied over), full
        // pipeline, camera effects, its render scale / dynamic resolution (Game > Render Scale)
        {
            Engine::SceneSettings gs;
            m_Renderer->GatherSettings(gs);
            m_GameRenderer->ApplySettings(gs);   // (an environment only bakes when it changes)
            m_GameRenderer->Shadows().CascadeDebug = m_Renderer->Shadows().CascadeDebug;
            m_GameRenderer->Mode = ViewMode::Rendered;
            m_GameRenderer->ShowGrid = false;
            m_GameRenderer->CameraEffectsOn = true;
            m_GameRenderer->ShowMotionVectors = m_Renderer->ShowMotionVectors;
            m_GameRenderer->DepthPrepass = m_Renderer->DepthPrepass;
            m_GameRenderer->RenderScale = m_GameRenderScale;
            m_GameRenderer->Dynamic.Enabled = m_GameDynamicRes;
            m_GameRenderer->Dynamic.TargetMs = 1000.0f / (float)std::max(m_GameTargetFps, 10);
            m_GameRenderer->Dynamic.MaxScale = m_GameRenderScale;
        }
        {   // accessibility: the player's colour filter and reduced motion while playing (Play > Accessibility), or a
            // preview of how a colour-blind eye sees it (Scene > Debug > Color Vision: both views)
            const Engine::AccessibilitySettings& acc = m_Session->Scripts().Accessibility();
            const bool playing = m_PlayState != PlayState::Edit;
            for (Engine::SceneRenderer* r : { m_Renderer.get(), m_GameRenderer.get() }) {
                r->ColorVisionSimulate = m_SimulateColorVision > 0;
                r->ColorVision = m_SimulateColorVision > 0 ? m_SimulateColorVision : (playing ? acc.ColorVision : 0);
                r->ColorVisionStrength = m_SimulateColorVision > 0 ? 1.0f : acc.ColorVisionStrength;
                r->ReduceMotion = playing && acc.ReduceMotion;
            }
        }
        m_Renderer->LightVolumeAutoRebake = m_GameRenderer->LightVolumeAutoRebake = m_PlayState == PlayState::Edit;   // editing the level re-bakes light volumes
        m_Renderer->Highlight.clear();
        if (!m_PendingHide.empty()) {           // MDB_HIDE: names separated by commas (every entity of each name)
            std::stringstream names(m_PendingHide);
            int n = 0;
            for (std::string name; std::getline(names, name, ',');)
                for (auto [e, tag] : m_Scene.Registry().view<Engine::TagComponent>().each())
                    if (tag.Tag == name) { m_HiddenIDs.insert(m_Scene.GetID(e)); n++; }
            if (n > 0) { LOG_INFO("MDB_HIDE: {} entit{} hidden", n, n == 1 ? "y" : "ies"); m_PendingHide.clear(); }
        }
        if (!m_PendingSelect.empty()) {         // MDB_SELECT: names separated by commas (the first entity of each)
            std::vector<entt::entity> found;
            std::stringstream names(m_PendingSelect);
            for (std::string name; std::getline(names, name, ',');)
                for (auto [e, tag] : m_Scene.Registry().view<Engine::TagComponent>().each())
                    if (tag.Tag == name) { found.push_back(e); break; }
            if (!found.empty()) {
                m_PendingSelect.clear();
                SelectOnly(found.front());
                for (auto e : found) AddToSelection(e);
                // MDB_SCATTER_FILL=1 (with MDB_TERRAIN_TOOL=scatter:<items>): Fill terrain on the selected terrain
                if (EnvVar("MDB_SCATTER_FILL") == "1" && m_Scene.Registry().all_of<Engine::TerrainComponent>(found.back())) {
                    const int n = m_TerrainEditor.ScatterFill(m_Scene, found.back());
                    LOG_INFO("Scatter fill: {} placed", n);
                    m_MaybeChanged = true;
                    if (EnvVar("MDB_AUTOPLAY") == "1") m_PlayCmd = PlayCmd::Play;
                }
            }
        }
        SyncSelection();
        if (m_ShowOutline && !m_Selection.empty()) {
            // every selected entity and everything under it
            const std::unordered_set<entt::entity> selected(m_Selection.begin(), m_Selection.end());
            for (auto e : m_Scene.Registry().view<Engine::MeshRendererComponent>()) {
                int guard = 0;
                for (entt::entity p = e; p != entt::null && guard++ < 256; p = m_Scene.GetParent(p))
                    if (selected.count(p)) { m_Renderer->Highlight.push_back((uint32_t)entt::to_integral(e)); break; }
            }
        }
        // The editor camera culls like the primary game camera (Viewport > Camera > Cull Like the Game Camera)
        {
            float small = 0.0f, grass = 1.0f;
            if (m_EditorGameCulling) {
                const Engine::CameraComponent* chosen = nullptr;
                for (auto [e, c] : m_Scene.Registry().view<Engine::CameraComponent>().each()) {
                    if (!chosen) chosen = &c;
                    if (c.Primary) { chosen = &c; break; }
                }
                if (chosen) { small = chosen->SmallObjects; grass = chosen->GrassDistance; }
            }
            m_Camera->CullSmallObjects = small;
            m_Camera->GrassDistanceScale = grass;
        }
        UpdateEditorHidden();
        {   // the views that show (a docked tab in front, not collapsed; last frame's UI): the Game view first, so wind,
            // GPU particles and bakes move on with the game's camera; the Scene view then draws the same moment as a
            // second view. One always draws (the paused debugger shows the last picture; scripts read the screen).
            PROFILE_SCOPE("Render");
            // the Game view draws only while playing (or paused), or for a Sequencer camera preview: in Edit mode it
            // waits for Play
            const bool gameRuns = m_PlayState != PlayState::Edit || m_SeqCameraShown;
            bool drawGame = m_GameView && m_GameVisible && gameRuns;
            bool drawScene = m_SceneVisible;
            if (!gameRuns) m_GameRendered = false;
            if (!drawGame && !drawScene) {
                if (m_PlayState != PlayState::Edit) drawGame = true;
                else drawScene = true;
            }
            if (drawGame) {
                PROFILE_SCOPE("Game view");
                m_GameRenderer->Render(m_Scene, *m_GameCamera, gw, gh);
                m_GameRendered = true;
            }
            m_Renderer->Secondary = drawGame;
            if (drawScene) { PROFILE_SCOPE("Scene view"); m_Renderer->Render(m_Scene, view, vw, vh); }
        }
        { PROFILE_SCOPE("Asset preview"); m_Preview.OrbitSensitivity = m_Camera->OrbitSensitivity; m_Preview.Render(dt, *m_Resources); }
        if (m_PlayState == PlayState::Edit) { PROFILE_SCOPE("Asset thumbnails"); m_Thumbs.Update(*m_Resources, m_Session->Prefabs()); }
        { PROFILE_SCOPE("Material preview"); m_MaterialEditor.Render(dt); }
        { PROFILE_SCOPE("Shader graph preview"); m_ShaderGraph.Render(dt); }
        // Material files edited outside the editor (or by git) are read again, about once a second
        if ((m_MaterialCheck += dt) > 1.0f) {
            m_MaterialCheck = 0.0f;
            m_Resources->RefreshShaderGraphs([this](const std::string& p) { return m_ShaderGraph.Holds(p); });
            m_Resources->RefreshMaterials([this](const Engine::MaterialAsset& m) { return m_MaterialEditor.Holds(m); });
            Engine::Localization::Get().Refresh();      // string tables edited while the editor runs
        }

        Gfx::Viewport(0, 0, (int)GetWindow().GetWidth(), (int)GetWindow().GetHeight());
    }

    // ------------------------------------------------------------------ UI
    void OnImGui() override {
        // Menu bar and toolbar take their strips off the top; the dock area fills the rest
        DrawMainMenuBar();
        DrawToolbar();
        ImGuiID dockspace = ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());
        BuildDefaultLayoutOnce(dockspace);

        { PROFILE_SCOPE("Viewport panel"); DrawViewportPanel(); DrawGamePanel(); }
        if (m_ShowUI) {
            if (m_ShowHierarchy) { PROFILE_SCOPE("Hierarchy"); DrawHierarchyPanel(); }
            if (m_ShowInspector) { PROFILE_SCOPE("Inspector"); DrawInspectorPanel(); }
            if (m_Preview.PoppedOut && m_Preview.Active()) DrawPreviewWindow();   // the model preview, popped out
            if (m_ShowSceneSettings) { PROFILE_SCOPE("Scene settings"); DrawSceneSettingsPanel(); }
            if (m_ShowConsole) { PROFILE_SCOPE("Console"); DrawConsolePanel(); }
            if (m_ShowAssets) {
                // A new panel: dock it with the Console the first time (saved layouts don't know it yet)
                if (ImGuiWindow* console = ImGui::FindWindowByName("Console"); console && console->DockId)
                    ImGui::SetNextWindowDockID(console->DockId, ImGuiCond_FirstUseEver);
                PROFILE_SCOPE("Assets");
                if (m_FocusAssetsLater > 0 && --m_FocusAssetsLater == 0) ImGui::SetNextWindowFocus();
                HandleAssetActions(m_Assets.Draw(&m_ShowAssets, [this](const std::string& p) -> uint32_t {
                    if (AssetThumbnails::Supports(p)) return m_Thumbs.Get(p);   // models, materials, prefabs: a picture
                    auto t = m_Resources->LoadTexture(p);
                    return t ? t->GetID() : 0;
                }));
            }
        }
        if (m_ShowDialogue) {
            // the first time: a tab beside the Viewport (saved layouts don't know the window yet)
            if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
                ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);
            m_Dialogue.Draw(&m_ShowDialogue);
        }
        if (m_ShowAnimGraph) {
            if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
                ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);
            LinkAnimGraphEditor();
            m_AnimGraph.Draw(&m_ShowAnimGraph);
        }
        if (m_ShowBehaviorTree) {
            if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
                ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);
            LinkBehaviorTreeEditor();
            m_BehaviorTree.Draw(&m_ShowBehaviorTree);
        }
        if (m_ShowDatabase) {
            if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
                ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);
            m_Database.Draw(&m_ShowDatabase);
        }
        if (m_ShowQuests) {
            if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
                ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);
            m_Quests.NpcIds.clear();
            for (const auto& n : m_Database.Data().Npcs) m_Quests.NpcIds.push_back(n.Id);
            m_Quests.Live = m_PlayState != PlayState::Edit ? &m_Session->Scripts().Quests() : nullptr;
            m_Quests.Draw(&m_ShowQuests);
        }
        if (m_ShowStrings) {
            if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
                ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);
            m_Strings.Draw(&m_ShowStrings);
        }
        if (m_ShowProfiler) {                                   // docked with the Console the first time
            if (ImGuiWindow* con = ImGui::FindWindowByName("Console"); con && con->DockId)
                ImGui::SetNextWindowDockID(con->DockId, ImGuiCond_FirstUseEver);
            m_Profiler.Draw(&m_ShowProfiler);
        }
        if (!m_ShowProfiler) m_Profiler.Closed();
        if (m_ShowDebugger) DrawScriptDebugger();
        if (m_ShowReplays) {                                    // docked with the Console the first time
            if (ImGuiWindow* con = ImGui::FindWindowByName("Console"); con && con->DockId)
                ImGui::SetNextWindowDockID(con->DockId, ImGuiCond_FirstUseEver);
            m_Replays.Draw(&m_ShowReplays, m_Session.get(), m_PlayState != PlayState::Edit, [this]() { m_PlayCmd = PlayCmd::Play; });
        }
        if (m_ShowNetwork) {                                    // docked with the Console the first time
            if (ImGuiWindow* con = ImGui::FindWindowByName("Console"); con && con->DockId)
                ImGui::SetNextWindowDockID(con->DockId, ImGuiCond_FirstUseEver);
            m_Network.SetAssetDir(Projects::Current().AssetDir());
            m_Network.Draw(&m_ShowNetwork, m_Session.get(), m_Scene, m_PlayState != PlayState::Edit);
        }
        if (m_ShowUIEditor) {
            if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
                ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);
            m_UIEditor.Draw(&m_ShowUIEditor);
        }
        if (m_ShowSequencer) {
            if (ImGuiWindow* con = ImGui::FindWindowByName("Console"); con && con->DockId)
                ImGui::SetNextWindowDockID(con->DockId, ImGuiCond_FirstUseEver);   // a tab beside the Console (wide, low)
            SequenceEditor::Context sc;
            sc.Scene = &m_Scene;
            sc.Selected = m_Selected;
            sc.Selection = m_Selection;
            sc.Playing = m_PlayState != PlayState::Edit;
            sc.Scripts = &m_Session->Scripts();
            sc.ClipsOf = [this](entt::entity e) -> std::vector<std::string> {
                const auto* mr = m_Scene.Registry().try_get<Engine::MeshRendererComponent>(e);
                const auto* m = mr ? dynamic_cast<const Engine::Model*>(mr->Geometry.get()) : nullptr;
                return m ? m->AnimationNames() : std::vector<std::string>{};
            };
            if (m_FloatSequencer > 0) {        // test hook MDB_SEQUENCE_FLOAT: a big floating window (screen captures)
                m_FloatSequencer--;
                ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
                ImGui::SetNextWindowPos(ImVec2(260, 380), ImGuiCond_Always);
                ImGui::SetNextWindowSize(ImVec2(1250, 620), ImGuiCond_Always);
                ImGui::SetNextWindowFocus();
            }
            m_Sequencer.Draw(&m_ShowSequencer, sc, ImGui::GetIO().DeltaTime);
        }
        else m_Sequencer.EndPreview(m_Scene);
        if (m_ShowMaterialEditor) {
            if (ImGuiWindow* ins = ImGui::FindWindowByName("Inspector"); ins && ins->DockId)
                ImGui::SetNextWindowDockID(ins->DockId, ImGuiCond_FirstUseEver);   // a tab beside the Inspector
            m_MaterialEditor.Draw(&m_ShowMaterialEditor);
        }
        if (m_ShowShaderGraph) {
            if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
                ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);   // a tab beside the Viewport
            m_ShaderGraph.Draw(&m_ShowShaderGraph);
        }
        if (m_ShowVisualScript) {
            if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
                ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);   // a tab beside the Viewport
            m_VisualScript.Draw(&m_ShowVisualScript);
        }
        DrawMaterialQuitModal();
        DrawScriptQuitModal();
        DrawShaderGraphQuitModal();
        DrawVisualScriptQuitModal();
        DrawDatabaseQuitModal();
        DrawQuestsQuitModal();
        DrawStringsQuitModal();
        DrawUIQuitModal();
        DrawSequenceQuitModal();
        DrawGraphQuitModal();
        DrawDialogueQuitModal();
        DrawUnsavedChangesModal();
        DrawPrefabStageModal();
        DrawBuildGameWindow();
        DrawDialogs();

        // Anything that may have changed the scene: check it once the interaction is over
        if (ImGui::IsAnyItemActive() || m_GizmoBusy) m_MaybeChanged = true;
        for (int b = 0; b < 3; b++) if (ImGui::IsMouseReleased(b)) m_MaybeChanged = true;
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; k++)
            if (ImGui::IsKeyPressed((ImGuiKey)k, false)) { m_MaybeChanged = true; break; }
    }

    // ------------------------------------------------------------------ undo / redo, unsaved changes
    void UndoStep() {
        if (!m_History.CanUndo()) return;
        m_Sequencer.EndPreview(m_Scene);
        LOG_INFO("Undo: {}", m_History.UndoLabel());
        m_Selection.clear();        // the old handles are gone; the history gives back the active one
        const auto reg = m_Resources->Registry();
        m_Selected = m_History.Undo(m_Scene, &reg);
        m_Spawned.clear();          // those handles died with the restore
        m_MaybeChanged = false;
    }

    void RedoStep() {
        if (!m_History.CanRedo()) return;
        m_Sequencer.EndPreview(m_Scene);
        LOG_INFO("Redo: {}", m_History.RedoLabel());
        m_Selection.clear();
        const auto reg = m_Resources->Registry();
        m_Selected = m_History.Redo(m_Scene, &reg);
        m_Spawned.clear();
        m_MaybeChanged = false;
    }

    // Copies every selected entity (with its children) and selects the copies; the active one's copy stays active
    void DuplicateSelected() {
        const auto roots = SelectionRoots();
        if (roots.empty()) return;
        const entt::entity active = m_Selected;
        std::vector<entt::entity> copies;
        entt::entity activeCopy = entt::null;
        std::string name;
        for (entt::entity e : roots) {
            Engine::Entity copy = m_Scene.DuplicateEntity(Engine::Entity(e, &m_Scene));
            copies.push_back(copy.GetHandle());
            if (e == active) activeCopy = copy.GetHandle();
            name = copy.Get<Engine::TagComponent>().Tag;
        }
        m_Selection = copies;
        if (activeCopy != entt::null) { std::erase(m_Selection, activeCopy); m_Selection.push_back(activeCopy); }
        m_Selected = m_Selection.back();
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry(),
            copies.size() == 1 ? "Duplicate " + name : "Duplicate " + std::to_string(copies.size()) + " objects");
    }

    // "MDB Editor - My Game - level.json *": the project, the scene, and a star for unsaved changes
    void UpdateTitle() {
        std::string title = "MDB Editor - " + Projects::Current().Title + " - " +
            (m_Stages.empty() ? m_SceneFile : "Prefab " + m_Stages.back().Path) + (m_History.IsDirty() ? " *" : "");
        if (title != m_Title) { m_Title = title; SetTitle(title); }
    }

    // Quit (Esc in Edit mode or the window's close button): ask first if there are unsaved changes
    void RequestQuit() {
        if (m_Database.IsDirty() && !m_DbDiscarded) { m_AskDbQuit = true; m_ShowDatabase = true; return; }
        if (m_Quests.IsDirty() && !m_QuestsDiscarded) { m_AskQuestsQuit = true; m_ShowQuests = true; return; }
        if (m_Strings.IsDirty() && !m_StringsDiscarded) { m_AskStringsQuit = true; m_ShowStrings = true; return; }
        if (m_UIEditor.IsDirty() && !m_UIDiscarded) { m_AskUIQuit = true; m_ShowUIEditor = true; return; }
        if (m_Sequencer.IsDirty() && !m_SeqDiscarded) { m_AskSeqQuit = true; m_ShowSequencer = true; return; }
        if (m_MaterialEditor.IsDirty() && !m_MaterialDiscarded) { m_AskMaterialQuit = true; m_ShowMaterialEditor = true; return; }
        if (m_ShaderGraph.IsDirty() && !m_GraphEditorDiscarded) { m_AskGraphEditorQuit = true; m_ShowShaderGraph = true; return; }
        if (m_VisualScript.IsDirty() && !m_VisualScriptDiscarded) { m_AskVisualScriptQuit = true; m_ShowVisualScript = true; return; }
        if (m_AnimGraph.IsDirty() && !m_GraphDiscarded) { m_AskGraphQuit = true; m_ShowAnimGraph = true; return; }
        if (m_Dialogue.IsDirty() && !m_DialogueDiscarded) { m_AskDialogueQuit = true; m_ShowDialogue = true; return; }
        if (m_DebuggerWin.IsDirty() && !m_ScriptDiscarded) { m_AskScriptQuit = true; m_ShowDebugger = true; return; }
        if (!m_Stages.empty()) { RequestStageBack(0, true); return; }   // leave prefab mode (asking about each level), then quit
        if (m_History.IsDirty()) m_Confirm = ConfirmAction::Quit;
        else Close();
    }

    // ------------------------------------------------------------------ projects
    // Another project: the editor restarts with --project <folder> (after the usual unsaved-changes questions)
    void OpenProject(const std::string& folder) {
        if (!Engine::Project::IsProject(folder)) {
            LOG_ERROR("{} is not a project (it has no project.json). File > New Project makes one.", folder);
            Projects::RemoveRecent(folder);
            return;
        }
        if (Engine::Project::Normalize(folder) == Projects::Current().Root) return;
        m_SwitchProject = Engine::Project::Normalize(folder);
        RequestQuit();
    }

    // Pick a folder (an empty one, or one to put the project in), make the project there and open it
    void NewProject() {
        const std::string folder = Platform::PickFolder("New project: pick or create an empty folder for it");
        if (folder.empty()) return;
        if (Engine::Project::IsProject(folder)) { LOG_INFO("{} already holds a project; opening it", folder); OpenProject(folder); return; }
        Engine::Project p;
        std::string error;
        if (!Engine::Project::Create(folder, "", p, &error)) { LOG_ERROR("New project: {}", error); return; }
        LOG_INFO("Created the project {} in {}", p.Title, p.Root);
        Projects::AddRecent(p.Root);
        OpenProject(p.Root);
    }

    // %APPDATA%/MDB Engine/audio.json (not per project: these are the developer's ears)
    static std::string EditorAudioFile() {
        const std::string app = Engine::UserDataDir();
        return app.empty() ? std::string("audio.json") : app + "/MDB Engine/audio.json";
    }

    void OnShutdown() override {
        PersistHistory();      // unsaved edits come back as redo steps next time
        const Engine::AudioMix mix = m_PlayState == PlayState::Edit ? m_Session->Audio().GetMix() : m_PlayMix;
        if (mix != m_SavedMix && Engine::SaveAudioMix(EditorAudioFile(), mix)) m_SavedMix = mix;
        if (!m_SwitchProject.empty() && !Platform::LaunchSelf({ "--project", m_SwitchProject }))
            LOG_ERROR("Could not restart the editor for {}", m_SwitchProject);
    }

    static std::vector<std::string> SplitLines(const std::string& text) {
        std::vector<std::string> out;
        size_t start = 0;
        while (start <= text.size()) {
            size_t end = text.find('\n', start);
            if (end == std::string::npos) end = text.size();
            std::string line = text.substr(start, end - start);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) out.push_back(line);
            start = end + 1;
        }
        return out;
    }

    // The check before building (GameBuilder::CheckBuild), plus what only the editor knows: unsaved changes
    // The project as Build Game makes it: with the chosen profile applied (Project::WithProfile)
    Engine::Project BuildProject() const {
        const Engine::Project& project = Projects::Current();
        Engine::Project p;
        if (!m_BuildProfile.empty() && project.WithProfile(m_BuildProfile, p)) return p;
        return project;
    }

    void RunBuildCheck() {
        if (!m_BuildProfile.empty() && !Projects::Current().FindProfile(m_BuildProfile)) {
            LOG_WARN("Build Game: no profile '{}' in project.json; building without one", m_BuildProfile);
            m_BuildProfile.clear();
        }
        const Engine::Project project = BuildProject();
        if (m_BuildOutput.empty()) m_BuildOutput = Projects::Current().Root + "Build";
        const auto t0 = std::chrono::steady_clock::now();
        m_BuildCheck = GameBuilder::CheckBuild(project, Projects::EngineDir(), m_BuildOutput, m_BuildTarget);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        auto& w = m_BuildCheck->Warnings;
        auto unsaved = [&](bool dirty, const char* what) {
            if (dirty) w.insert(w.begin(), std::string("Unsaved changes in ") + what + ": the game uses the saved files. Save first to include them.");
        };
        unsaved(m_Dialogue.IsDirty(), "the Dialogue Editor");
        unsaved(m_DebuggerWin.IsDirty(), "the Script Editor");
        unsaved(m_AnimGraph.IsDirty(), "the AnimGraph Editor");
        unsaved(m_BehaviorTree.IsDirty(), "the Behavior Tree Editor");
        unsaved(m_ShaderGraph.IsDirty(), "the Shader Graph Editor");
        unsaved(m_VisualScript.IsDirty(), "the Visual Script Editor");
        unsaved(m_MaterialEditor.IsDirty(), "the Material Editor");
        unsaved(m_UIEditor.IsDirty(), "the UI Editor");
        unsaved(m_Sequencer.IsDirty(), "the Sequencer");
        unsaved(m_Database.IsDirty(), "the Database");
        unsaved(m_Quests.IsDirty(), "the Quests window");
        unsaved(m_Strings.IsDirty(), "the String Tables");
        unsaved(m_History.IsDirty(), "the scene");
        m_BuildCheckOnly = false;
        LOG_INFO("Build check: {} of {} assets used, {} error(s), {} warning(s) ({:.0f} ms)", m_BuildCheck->Ship.size(),
                 m_BuildCheck->AllFiles, m_BuildCheck->Errors.size(), m_BuildCheck->Warnings.size(), ms);
    }

    static std::string MegaBytes(uintmax_t bytes) {
        char s[32];
        std::snprintf(s, sizeof(s), "%.1f MB", double(bytes) / (1024.0 * 1024.0));
        return s;
    }

    void LogBuildCheck(const GameBuilder::Check& c) {
        for (const auto& e : c.Errors) LOG_ERROR("Build check: {}", e);
        for (const auto& e : c.Warnings) LOG_WARN("Build check: {}", e);
        for (const auto& e : c.Notes) LOG_INFO("Build check: {}", e);
        LOG_INFO("Build check: shipping {} files ({}) of {} ({})", c.Ship.size(), MegaBytes(c.ShipBytes), c.AllFiles, MegaBytes(c.AllBytes));
        LOG_INFO("Build check: shipping {} engine files ({}), leaving out {} ({})", c.EngineShip.size(), MegaBytes(c.EngineBytes),
                 c.EngineLeftOut.size(), MegaBytes(c.EngineLeftOutBytes));
        if (EnvVar("MDB_BUILD_CHECK_LIST") == "1") {     // test hook: every file and why it is in or out
            for (const auto& f : c.Ship) {
                auto it = c.Used.Why.find(f);
                LOG_INFO("  ship {}  <- {}", f, it != c.Used.Why.end() ? it->second : std::string("all assets"));
            }
            for (const auto& f : c.LeftOut) LOG_INFO("  leave out {}", f);
            for (const auto& f : c.EngineShip) LOG_INFO("  ship EngineAssets/{}", f);
            for (const auto& f : c.EngineLeftOut) LOG_INFO("  leave out EngineAssets/{}  ({})", f, c.EngineWhy.at(f));
        }
    }

    // "Before building": errors (stop the build), warnings, notes, and the files going in and staying out
    void DrawBuildCheckModal(Engine::Project& project) {
        const char* title = "Check before building";
        if (m_AskBuild && m_BuildCheck && !ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
        m_AskBuild = false;
        ImGui::SetNextWindowSize(ImVec2(760, 540), ImGuiCond_Appearing);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
        if (!m_BuildCheck) { ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
        const GameBuilder::Check& c = *m_BuildCheck;

        ImGui::Text("%s for %s: %zu of %zu asset files, %s of %s", project.Title.c_str(),
                    m_BuildTarget == GameBuilder::Target::Web ? "the web" : "Windows", c.Ship.size(), c.AllFiles,
                    MegaBytes(c.ShipBytes).c_str(), MegaBytes(c.AllBytes).c_str());
        ImGui::TextDisabled("Engine files: %zu, %s (%zu left out, %s)", c.EngineShip.size(), MegaBytes(c.EngineBytes).c_str(),
                            c.EngineLeftOut.size(), MegaBytes(c.EngineLeftOutBytes).c_str());
        if (c.Errors.empty() && c.Warnings.empty()) ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f), "No problems found.");
        else ImGui::Text("%zu error(s), %zu warning(s)", c.Errors.size(), c.Warnings.size());

        const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
        ImGui::BeginChild("##check", ImVec2(0, -footer), ImGuiChildFlags_Border);
        auto lines = [](const std::vector<std::string>& v, const ImVec4& color, const char* tag) {
            for (const auto& s : v) {
                ImGui::PushStyleColor(ImGuiCol_Text, color);
                ImGui::TextUnformatted(tag);
                ImGui::PopStyleColor();
                ImGui::SameLine();
                ImGui::TextWrapped("%s", s.c_str());
            }
        };
        lines(c.Errors, ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "Error  ");
        lines(c.Warnings, ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "Warning");
        lines(c.Notes, ImVec4(0.6f, 0.75f, 1.0f, 1.0f), "Note   ");
        ImGui::Spacing();
        if (ImGui::CollapsingHeader(("Shipped (" + std::to_string(c.Ship.size()) + ")").c_str())) {
            ImGuiListClipper clip;
            clip.Begin((int)c.Ship.size());
            while (clip.Step())
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
                    const std::string& f = c.Ship[(size_t)i];
                    ImGui::TextUnformatted(f.c_str());
                    if (auto it = c.Used.Why.find(f); it != c.Used.Why.end()) {
                        ImGui::SameLine();
                        ImGui::TextDisabled("<- %s", it->second.c_str());
                    }
                }
        }
        if (ImGui::CollapsingHeader(("Left out (" + std::to_string(c.LeftOut.size()) + ")").c_str())) {
            ImGui::TextDisabled("Nothing found uses these. If a script loads one by a name it builds, add it to \"Always include\".");
            ImGuiListClipper clip;
            clip.Begin((int)c.LeftOut.size());
            while (clip.Step())
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
                    const std::string& f = c.LeftOut[(size_t)i];
                    ImGui::PushID(i);
                    if (ImGui::SmallButton("Include")) {
                        project.Include.push_back(f);
                        m_BuildInclude += (m_BuildInclude.empty() || m_BuildInclude.back() == '\n' ? "" : "\n") + f + "\n";
                        std::string error;
                        if (!project.Save(&error)) LOG_ERROR("{}", error);
                        m_RecheckBuild = true;
                    }
                    ImGui::SameLine();
                    ImGui::TextUnformatted(f.c_str());
                    if (project.IsExcluded(f)) { ImGui::SameLine(); ImGui::TextDisabled("(Leave out)"); }
                    ImGui::PopID();
                }
        }
        if (ImGui::CollapsingHeader(("Engine files (" + std::to_string(c.EngineShip.size()) + " shipped, " +
                                     std::to_string(c.EngineLeftOut.size()) + " left out)").c_str())) {
            for (const auto& f : c.EngineLeftOut) {
                ImGui::TextDisabled("left out");
                ImGui::SameLine();
                ImGui::TextUnformatted(("EngineAssets/" + f).c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("(%s)", c.EngineWhy.at(f).c_str());
            }
            for (const auto& f : c.EngineShip) ImGui::TextUnformatted(("EngineAssets/" + f).c_str());
        }
        ImGui::EndChild();

        if (!m_BuildCheckOnly) {
            ImGui::BeginDisabled(!c.Ok() || m_Builder.Running());
            if (ImGui::Button(c.Warnings.empty() ? "Build" : "Build anyway", ImVec2(140, 0))) {
                LogBuildCheck(c);
                m_Builder.Start(BuildProject(), Projects::EngineDir(), m_BuildOutput, m_BuildTarget, c);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        if (ImGui::Button("Check again")) m_RecheckBuild = true;
        ImGui::SameLine();
        if (ImGui::Button(m_BuildCheckOnly ? "Close" : "Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        if (m_RecheckBuild) {                 // after drawing: the check replaces what was drawn from
            m_RecheckBuild = false;
            const bool only = m_BuildCheckOnly;
            RunBuildCheck();
            m_BuildCheckOnly = only;
        }
    }

    // File > Build Game: the project's game settings (saved to project.json) and the build with its log
    void DrawBuildGameWindow() {
        if (!m_ShowBuildGame) return;
        Engine::Project& project = Projects::CurrentMutable();
        if (m_BuildOutput.empty()) m_BuildOutput = project.Root + "Build";
        if (m_BuildExclude.empty() && !m_BuildExcludeLoaded) {
            for (const auto& e : project.Exclude) m_BuildExclude += e + "\n";
            m_BuildExcludeLoaded = true;
        }
        ImGui::SetNextWindowSize(ImVec2(640, 560), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
        if (!ImGui::Begin("Build Game", &m_ShowBuildGame, ImGuiWindowFlags_NoDocking)) { ImGui::End(); return; }

        const bool running = m_Builder.Running();
        ImGui::BeginDisabled(running);
        ImGui::TextDisabled("Project: %s", project.Root.c_str());
        bool changed = false;
        char title[128];
        std::snprintf(title, sizeof(title), "%s", project.Title.c_str());
        if (ImGui::InputText("Title", title, sizeof(title))) { project.Title = title; changed = true; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The window title, the exe's name and the save folder (%%APPDATA%%/<title>/Saves)");
        if (ImGui::BeginCombo("Start scene", project.Scene.c_str())) {
            for (const auto& f : ListSceneFiles())
                if (ImGui::Selectable(f.c_str(), f == project.Scene)) { project.Scene = f; changed = true; }
            ImGui::EndCombo();
        }
        int size[2] = { (int)project.Width, (int)project.Height };
        if (ImGui::InputInt2("Window size", size)) { project.Width = (uint32_t)std::max(320, size[0]); project.Height = (uint32_t)std::max(240, size[1]); changed = true; }
        changed |= ImGui::Checkbox("Full screen", &project.Fullscreen);
        ImGui::SameLine();
        changed |= ImGui::Checkbox("VSync", &project.VSync);
        {   // project.json "renderer": the game's default graphics API (players may change it: Settings > Video)
            int r = project.Renderer == "vulkan" ? 1 : 0;
            ImGui::SetNextItemWidth(220.0f);
            if (ImGui::Combo("Renderer", &r, "OpenGL\0Vulkan (preview)\0")) { project.Renderer = r ? "vulkan" : "opengl"; changed = true; }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("The graphics API the game starts with. Players can change it in the pause menu's Settings > Video;\n--vulkan / --opengl on the command line win over both. The web build is always WebGL.");
        }
        ImGui::Text("Leave out (files under Assets, one per line, * matches anything):");
        char excludeBuf[2048];
        std::snprintf(excludeBuf, sizeof(excludeBuf), "%s", m_BuildExclude.c_str());
        if (ImGui::InputTextMultiline("##exclude", excludeBuf, sizeof(excludeBuf), ImVec2(-1, 70))) {
            m_BuildExclude = excludeBuf;
            project.Exclude = SplitLines(m_BuildExclude);
            changed = true;
        }
        if (changed) { std::string error; if (!project.Save(&error)) LOG_ERROR("{}", error); m_BuildCheck.reset(); }

        // Windows: an exe and its files. Web: a folder for a web host (WebGL2 in a browser; Game/web)
        if (!project.Profiles.empty()) {   // project.json "profiles": variants of the game (a demo, a store build)
            const std::string shown = m_BuildProfile.empty() ? std::string("(none: the whole project)") : m_BuildProfile;
            if (ImGui::BeginCombo("Profile", shown.c_str())) {
                if (ImGui::Selectable("(none: the whole project)", m_BuildProfile.empty())) { m_BuildProfile.clear(); m_BuildCheck.reset(); }
                for (const auto& bp : project.Profiles)
                    if (ImGui::Selectable(bp.Name.c_str(), bp.Name == m_BuildProfile)) { m_BuildProfile = bp.Name; m_BuildCheck.reset(); }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("A profile adds its exclude / include patterns, may change the title and start scene,\n"
                                  "and picks which DLC folders (<project>/DLC) ship. Set in project.json \"profiles\".");
        }
        int target = m_BuildTarget == GameBuilder::Target::Web ? 1 : 0;
        if (ImGui::Combo("Platform", &target, "Windows\0Web (browser)\0")) m_BuildTarget = target == 1 ? GameBuilder::Target::Web : GameBuilder::Target::Windows;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Web: the game runs in a browser (WebGL2). Upload the folder to a web host, or play it with its Play.bat.\n"
                              "Point and spot light shadows, light cookies, contact shadows and terrain layer maps are left out on the web.");
        if (m_BuildTarget == GameBuilder::Target::Web) {
            if (ImGui::Checkbox("Compressed textures (BC7)", &project.WebTextures)) {
                std::string error;
                if (!project.Save(&error)) LOG_ERROR("{}", error);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Packs the textures the editor compressed (Library/TextureCache) into game.pak. Browsers with BC7\n"
                                  "(desktop Chrome, Edge, Firefox) then use a quarter of the GPU memory and load faster; others use the images.\n"
                                  "Costs download size: about 1.3 bytes a pixel, roughly half that if the web host gzips (the village: +17 MB, +8 MB gzipped).");
        }

        char outBuf[512];
        std::snprintf(outBuf, sizeof(outBuf), "%s", m_BuildOutput.c_str());
        if (ImGui::InputText("Output folder", outBuf, sizeof(outBuf))) m_BuildOutput = outBuf;
        ImGui::SameLine();
        if (ImGui::Button("...")) { const std::string f = Platform::PickFolder("Where to put the built game", m_BuildOutput); if (!f.empty()) m_BuildOutput = f; }
        const std::string folder = Engine::Project::Normalize(m_BuildOutput) + GameBuilder::FolderName(project.Title, m_BuildTarget) + "/";
        ImGui::TextDisabled("The game goes to %s", folder.c_str());
        ImGui::EndDisabled();

        // Which assets go in: the used ones (followed from project.json and the files every game reads), plus patterns
        changed = false;
        bool onlyUsed = !project.AllAssets;
        if (ImGui::Checkbox("Ship only the assets the game uses", &onlyUsed)) { project.AllAssets = !onlyUsed; changed = true; }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Follows references from project.json (the start scene, fonts), Data/database.json, Data/input.json and\n"
                              "Scripts/Lib through scenes, prefabs, materials, scripts, models...: unused files stay out of the build.\n"
                              "A script that builds a file name at run time can't be followed: list such files below.");
        if (onlyUsed) {
            ImGui::Text("Always include (files under Assets, one per line, * matches anything):");
            char includeBuf[2048];
            if (m_BuildInclude.empty() && !m_BuildIncludeLoaded) {
                for (const auto& e : project.Include) m_BuildInclude += e + "\n";
                m_BuildIncludeLoaded = true;
            }
            std::snprintf(includeBuf, sizeof(includeBuf), "%s", m_BuildInclude.c_str());
            if (ImGui::InputTextMultiline("##include", includeBuf, sizeof(includeBuf), ImVec2(-1, 50))) {
                m_BuildInclude = includeBuf;
                project.Include = SplitLines(m_BuildInclude);
                changed = true;
            }
        }
        if (changed) { std::string error; if (!project.Save(&error)) LOG_ERROR("{}", error); m_BuildCheck.reset(); }

        ImGui::Spacing();
        ImGui::BeginDisabled(running);
        if (ImGui::Button(running ? "Building..." : "Build...", ImVec2(140, 0))) { RunBuildCheck(); m_AskBuild = true; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Checks the project first and shows what will be shipped");
        ImGui::SameLine();
        if (ImGui::Button("Check only")) { RunBuildCheck(); m_AskBuild = true; m_BuildCheckOnly = true; }
        ImGui::EndDisabled();
        DrawBuildCheckModal(project);
        if (m_Builder.Done() && m_Builder.Succeeded()) {
            ImGui::SameLine();
            if (ImGui::Button("Play it")) Platform::OpenWithSystem(m_Builder.ExePath());
            ImGui::SameLine();
            if (ImGui::Button("Show in Explorer")) Platform::ShowInExplorer(m_Builder.GameFolder());
        }
        if (running) { ImGui::SameLine(); ImGui::TextDisabled("compiling and copying, the editor keeps working"); }
        if (m_Builder.Done() && m_Builder.Succeeded() && m_Builder.BuiltTarget() == GameBuilder::Target::Web)
            ImGui::TextDisabled("Play it starts a small local web server (a console window) and opens the game in your browser.");

        ImGui::Separator();
        if (m_MonoFont) ImGui::PushFont(m_MonoFont);
        ImGui::BeginChild("##buildlog", ImVec2(0, 0), ImGuiChildFlags_Border, ImGuiWindowFlags_HorizontalScrollbar);
        const auto lines = m_Builder.Lines();
        for (const auto& line : lines) {
            const bool bad = line.rfind("FAILED", 0) == 0 || line.find("error") != std::string::npos;
            const bool good = line.rfind("Done", 0) == 0;
            if (bad) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
            else if (good) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 0.9f, 0.5f, 1.0f));
            ImGui::TextUnformatted(line.c_str());
            if (bad || good) ImGui::PopStyleColor();
        }
        if (lines.size() != m_BuildLogLines) { m_BuildLogLines = lines.size(); ImGui::SetScrollHereY(1.0f); }
        ImGui::EndChild();
        if (m_MonoFont) ImGui::PopFont();
        ImGui::End();
    }

    bool OnCloseRequested() override {
        if (m_Database.IsDirty() && !m_DbDiscarded && !m_QuitConfirmed) { m_AskDbQuit = true; m_ShowDatabase = true; return false; }
        if (m_Quests.IsDirty() && !m_QuestsDiscarded && !m_QuitConfirmed) { m_AskQuestsQuit = true; m_ShowQuests = true; return false; }
        if (m_Strings.IsDirty() && !m_StringsDiscarded && !m_QuitConfirmed) { m_AskStringsQuit = true; m_ShowStrings = true; return false; }
        if (m_UIEditor.IsDirty() && !m_UIDiscarded && !m_QuitConfirmed) { m_AskUIQuit = true; m_ShowUIEditor = true; return false; }
        if (m_Sequencer.IsDirty() && !m_SeqDiscarded && !m_QuitConfirmed) { m_AskSeqQuit = true; m_ShowSequencer = true; return false; }
        if (m_MaterialEditor.IsDirty() && !m_MaterialDiscarded && !m_QuitConfirmed) { m_AskMaterialQuit = true; m_ShowMaterialEditor = true; return false; }
        if (m_ShaderGraph.IsDirty() && !m_GraphEditorDiscarded && !m_QuitConfirmed) { m_AskGraphEditorQuit = true; m_ShowShaderGraph = true; return false; }
        if (m_VisualScript.IsDirty() && !m_VisualScriptDiscarded && !m_QuitConfirmed) { m_AskVisualScriptQuit = true; m_ShowVisualScript = true; return false; }
        if (m_AnimGraph.IsDirty() && !m_GraphDiscarded && !m_QuitConfirmed) { m_AskGraphQuit = true; m_ShowAnimGraph = true; return false; }
        if (m_Dialogue.IsDirty() && !m_DialogueDiscarded && !m_QuitConfirmed) { m_AskDialogueQuit = true; m_ShowDialogue = true; return false; }
        if (m_DebuggerWin.IsDirty() && !m_ScriptDiscarded && !m_QuitConfirmed) { m_AskScriptQuit = true; m_ShowDebugger = true; return false; }
        if (!m_Stages.empty() && !m_QuitConfirmed) { RequestStageBack(0, true); return false; }   // back to the scene first
        if (m_QuitConfirmed || !m_History.IsDirty()) return true;
        m_Confirm = ConfirmAction::Quit;
        return false;
    }

    // Quitting with unsaved changes in the AnimGraph Editor: asked first, like the Dialogue Editor's
    void DrawGraphQuitModal() {
        if (m_AskGraphQuit && !ImGui::IsPopupOpen("Unsaved animation graph changes")) ImGui::OpenPopup("Unsaved animation graph changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved animation graph changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        const std::string path = m_AnimGraph.Path();
        ImGui::Text("The animation graph %s has unsaved changes.", path.empty() ? "(not saved yet)" : path.c_str());
        if (path.empty()) ImGui::TextDisabled("Use File > Save As in the AnimGraph Editor to keep it.");
        ImGui::Spacing();
        if (!path.empty() && ImGui::Button("Save", ImVec2(110, 0)) && m_AnimGraph.SaveIfNamed()) {
            m_AskGraphQuit = false;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) {
            m_AskGraphQuit = false;
            m_GraphDiscarded = true;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskGraphQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    // Quitting with unsaved changes in the Shader Graph Editor: asked first
    void DrawVisualScriptQuitModal() {
        if (m_AskVisualScriptQuit && !ImGui::IsPopupOpen("Unsaved visual script changes")) ImGui::OpenPopup("Unsaved visual script changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved visual script changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        ImGui::Text("The visual script %s has unsaved changes.", m_VisualScript.Path().c_str());
        ImGui::Spacing();
        if (ImGui::Button("Save", ImVec2(110, 0)) && m_VisualScript.Save()) {
            m_AskVisualScriptQuit = false;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) {
            m_AskVisualScriptQuit = false;
            m_VisualScriptDiscarded = true;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskVisualScriptQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    void DrawShaderGraphQuitModal() {
        if (m_AskGraphEditorQuit && !ImGui::IsPopupOpen("Unsaved shader graph changes")) ImGui::OpenPopup("Unsaved shader graph changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved shader graph changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        ImGui::Text("The shader graph %s has unsaved changes.", m_ShaderGraph.Path().c_str());
        ImGui::Spacing();
        if (ImGui::Button("Save", ImVec2(110, 0)) && m_ShaderGraph.Save()) {
            m_AskGraphEditorQuit = false;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) {
            m_AskGraphEditorQuit = false;
            m_GraphEditorDiscarded = true;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskGraphEditorQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    // Quitting with unsaved changes in the Material Editor: asked first
    void DrawMaterialQuitModal() {
        if (m_AskMaterialQuit && !ImGui::IsPopupOpen("Unsaved material changes")) ImGui::OpenPopup("Unsaved material changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved material changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        ImGui::Text("The material %s has unsaved changes.", m_MaterialEditor.Path().c_str());
        ImGui::Spacing();
        if (ImGui::Button("Save", ImVec2(110, 0)) && m_MaterialEditor.Save()) {
            m_AskMaterialQuit = false;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) {
            m_AskMaterialQuit = false;
            m_MaterialDiscarded = true;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskMaterialQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    // MDB_SCRIPT_EDITOR_TEST=1: the code editor's own checks, then a save through the Script Editor window on a scratch
    // script (Assets/Scripts/_editor_test, git-ignored). Logs "script_editor_test: PASS / FAIL" lines.
    void RunScriptEditorSelfTest() {
        int passed = 0, failed = 0;
        auto check = [&](bool ok, const std::string& name, const std::string& detail) {
            (ok ? passed : failed)++;
            LOG_INFO("script_editor_test: {} {}{}", ok ? "PASS" : "FAIL", name, detail.empty() ? std::string() : "  (" + detail + ")");
        };
        CodeEditor::SelfTest(check);
        namespace fs = std::filesystem;
        const std::string dir = Projects::Current().AssetDir() + "Scripts/_editor_test/";
        std::error_code ec;
        fs::create_directories(fs::u8path(dir), ec);
        auto write = [&](const std::string& name, const std::string& text) { std::ofstream(fs::u8path(dir + name), std::ios::binary) << text; };
        auto read = [&](const std::string& name) { std::ifstream in(fs::u8path(dir + name), std::ios::binary); std::stringstream ss; ss << in.rdbuf(); return ss.str(); };
        write("a.lua", "-- a\r\nlocal x = 1\r\n");
        write("b.lua", "-- b\n");
        ScriptDebuggerWindow& w = m_DebuggerWin;
        w.OpenFile("Scripts/_editor_test/a.lua");
        check(w.File() == "Scripts/_editor_test/a.lua" && !w.IsDirty(), "the window opens a script", w.File());
        w.Editor().SetCaret({ 1, 11 });
        w.Editor().Type(" + 2");
        check(w.IsDirty(), "an edit makes it unsaved", "");
        w.OpenFile("Scripts/_editor_test/b.lua");
        check(w.File() == "Scripts/_editor_test/a.lua", "another file waits while this one is unsaved (asked first)", w.File());
        check(w.Save() && !w.IsDirty(), "saved", "");
        check(read("a.lua") == "-- a\r\nlocal x = 1 + 2\r\n", "the file holds the edit, CRLF kept", read("a.lua"));
        w.OpenFile("Scripts/_editor_test/b.lua", 1);
        check(w.File() == "Scripts/_editor_test/b.lua" && w.Editor().Lines().size() == 2, "then the other one opens", w.File());
        w.Editor().Type("x");
        w.Discard();
        check(!w.IsDirty() && w.Editor().Text() == "-- b\n", "discard goes back to the file", w.Editor().Text());
        fs::remove_all(fs::u8path(dir), ec);

        // completion, signature help and hover docs from the API definitions (EngineAssets/Scripts/Types/mdb_api.lua)
        LuaApi api;
        check(api.Load(Projects::EngineDir() + "Scripts/Types/mdb_api.lua"), "the API definitions load", "");
        auto labels = [&](const std::vector<std::string>& lines, int line) {
            const auto list = api.Complete(lines[line], (int)lines[line].size(), false, lines);
            std::string all;
            for (const auto& c : list.Items) all += c.Label + " ";
            return all;
        };
        auto has = [](const std::string& all, const std::string& w) { return (" " + all).find(" " + w + " ") != std::string::npos; };
        { const std::vector<std::string> l{ "scene.sp" }; const std::string a = labels(l, 0);
          check(has(a, "spawn") && has(a, "spawn_prefab") && !has(a, "find"), "scene. offers its functions by prefix", a.substr(0, 120)); }
        { const std::vector<std::string> l{ "  self.pos" }; const std::string a = labels(l, 0);
          check(has(a, "position"), "self. offers the entity's fields", a.substr(0, 120)); }
        { const std::vector<std::string> l{ "  self:add_m" }; const std::string a = labels(l, 0);
          check(has(a, "add_mesh") && !has(a, "mesh"), "self: offers methods only", a.substr(0, 120)); }
        { const std::vector<std::string> l{ "local box = scene.find(\"Box\")", "box.mesh.rough" }; const std::string a = labels(l, 1);
          check(has(a, "roughness"), "a local from scene.find is an entity, its mesh a Mesh", a.substr(0, 120)); }
        { const std::vector<std::string> l{ "function on_up" };
          const auto list = api.Complete(l[0], (int)l[0].size(), false, l);
          check(!list.Items.empty() && list.Items[0].Insert == "on_update(self, dt)", "callbacks complete with their parameters",
                list.Items.empty() ? std::string("none") : list.Items[0].Insert); }
        { const std::vector<std::string> l{ "local co", "local count = 0" }; const std::string a = labels(l, 0);
          check(has(a, "count") && has(a, "coroutine"), "the script's own names and Lua's libraries", a.substr(0, 120)); }
        { const std::string line = "ui.begin_panel(\"inv\", ";
          const auto sig = api.SignatureAt(line, (int)line.size());
          check(sig.Text.rfind("begin_panel(", 0) == 0 && sig.Text.substr(sig.HiStart, sig.HiEnd - sig.HiStart).rfind("opts", 0) == 0,
                "signature help marks the argument being typed", sig.Text); }
        { const std::string line = "self:add_mesh{ geometry = ";
          const auto sig = api.SignatureAt(line, (int)line.size());
          check(sig.Text.rfind("add_mesh(", 0) == 0 && !sig.Doc.empty(), "a table call e:f{ shows f's signature and docs", sig.Text); }
        check(api.HoverText("scene.spawn").find("spawn(") != std::string::npos && !api.HoverText("self.position").empty(),
              "hovering a name shows its signature", api.HoverText("scene.spawn").substr(0, 80));
        {
            CodeEditor ed;
            ed.Completer = [&](const std::string& line, int col, bool ask, const std::vector<std::string>& lines) { return api.Complete(line, col, ask, lines); };
            ed.SetText("scene.sp");
            ed.SetCaret({ 0, 8 });
            ed.AskCompletion(false);
            const bool open = ed.CompletionOpen();
            ed.AcceptCompletion();
            check(open && ed.Text() == "scene.spawn", "the editor's list opens and Enter puts the item in", ed.Text());
            ed.SetText("-- scene.sp");
            ed.SetCaret({ 0, 11 });
            ed.AskCompletion(false);
            check(!ed.CompletionOpen(), "no completion inside a comment", "");
            ed.SetText("log(\"scene.sp");
            ed.SetCaret({ 0, 13 });
            ed.AskCompletion(false);
            check(!ed.CompletionOpen(), "no completion inside a string", "");
        }
        LOG_INFO("script_editor_test: editor checks {} passed, {} failed", passed, failed);
    }

    // Quitting with unsaved changes in the Script Editor: asked first
    void DrawScriptQuitModal() {
        if (m_AskScriptQuit && !ImGui::IsPopupOpen("Unsaved script changes")) ImGui::OpenPopup("Unsaved script changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved script changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        ImGui::Text("The script %s has unsaved changes.", m_DebuggerWin.File().c_str());
        ImGui::Spacing();
        if (ImGui::Button("Save", ImVec2(110, 0)) && m_DebuggerWin.Save()) {
            m_AskScriptQuit = false;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) {
            m_AskScriptQuit = false;
            m_ScriptDiscarded = true;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskScriptQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    // Quitting with unsaved changes in the Sequencer: asked first
    void DrawSequenceQuitModal() {
        if (m_AskSeqQuit && !ImGui::IsPopupOpen("Unsaved sequence changes")) ImGui::OpenPopup("Unsaved sequence changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved sequence changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        const std::string path = m_Sequencer.Path();
        ImGui::Text("The sequence %s has unsaved changes.", path.empty() ? "(not saved yet)" : path.c_str());
        if (path.empty()) ImGui::TextDisabled("Use File > Save As in the Sequencer to keep it.");
        ImGui::Spacing();
        if (!path.empty() && ImGui::Button("Save", ImVec2(110, 0)) && m_Sequencer.SaveIfNamed()) {
            m_AskSeqQuit = false;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) {
            m_AskSeqQuit = false;
            m_SeqDiscarded = true;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskSeqQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    // Quitting with unsaved changes in the UI Editor: asked first
    void DrawUIQuitModal() {
        if (m_AskUIQuit && !ImGui::IsPopupOpen("Unsaved UI layout changes")) ImGui::OpenPopup("Unsaved UI layout changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved UI layout changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        const std::string path = m_UIEditor.Path();
        ImGui::Text("The UI layout %s has unsaved changes.", path.empty() ? "(not saved yet)" : path.c_str());
        if (path.empty()) ImGui::TextDisabled("Use File > Save As in the UI Editor to keep it.");
        ImGui::Spacing();
        if (!path.empty() && ImGui::Button("Save", ImVec2(110, 0)) && m_UIEditor.SaveIfNamed()) {
            m_AskUIQuit = false;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) {
            m_AskUIQuit = false;
            m_UIDiscarded = true;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskUIQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    // Quitting with unsaved changes in the String Tables window: asked first
    void DrawStringsQuitModal() {
        if (m_AskStringsQuit && !ImGui::IsPopupOpen("Unsaved string tables")) ImGui::OpenPopup("Unsaved string tables");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved string tables", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        ImGui::TextUnformatted("The string tables (Assets/Localization) have unsaved changes.");
        ImGui::Spacing();
        if (ImGui::Button("Save", ImVec2(110, 0)) && m_Strings.Save()) { m_AskStringsQuit = false; ImGui::CloseCurrentPopup(); RequestQuit(); }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) { m_AskStringsQuit = false; m_StringsDiscarded = true; ImGui::CloseCurrentPopup(); RequestQuit(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskStringsQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    // Quitting with unsaved changes in the Quests window: asked first
    void DrawQuestsQuitModal() {
        if (m_AskQuestsQuit && !ImGui::IsPopupOpen("Unsaved quest changes")) ImGui::OpenPopup("Unsaved quest changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved quest changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        ImGui::Text("The quests (%s) have unsaved changes.", Engine::QuestBook::kPath);
        ImGui::Spacing();
        if (ImGui::Button("Save", ImVec2(110, 0)) && m_Quests.Save()) { m_AskQuestsQuit = false; ImGui::CloseCurrentPopup(); RequestQuit(); }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) { m_AskQuestsQuit = false; m_QuestsDiscarded = true; ImGui::CloseCurrentPopup(); RequestQuit(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskQuestsQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    // Quitting with unsaved changes in the Database window: asked first
    void DrawDatabaseQuitModal() {
        if (m_AskDbQuit && !ImGui::IsPopupOpen("Unsaved database changes")) ImGui::OpenPopup("Unsaved database changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved database changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        ImGui::Text("The database (%s) has unsaved changes.", Engine::GameDatabase::kPath);
        ImGui::Spacing();
        if (ImGui::Button("Save", ImVec2(110, 0)) && m_Database.Save()) {
            m_AskDbQuit = false;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) {
            m_AskDbQuit = false;
            m_DbDiscarded = true;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskDbQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    // An NPC of the database placed in the scene (its model, graph, script and body), selected
    void PlaceNpc(const std::string& id, const glm::vec3& at) {
        using namespace Engine;
        auto db = m_Resources->LoadDatabase();
        if (!db->Npc(id)) { LOG_WARN("No NPC \"{}\" in the database", id); return; }
        const entt::entity e = Characters::MakeNpc(m_Scene, *db, id, m_Resources->Registry(), &m_Session->Prefabs());
        m_Scene.SetWorldPosition(e, at);
        SelectOnly(e);
        m_MaybeChanged = true;
    }

    // An item of the database lying in the scene (a pickup), selected
    void PlacePickup(const std::string& id, const glm::vec3& at) {
        using namespace Engine;
        auto db = m_Resources->LoadDatabase();
        if (!db->Item(id)) { LOG_WARN("No item \"{}\" in the database", id); return; }
        const entt::entity e = Characters::MakePickup(m_Scene, *db, id, 1, at, m_Resources->Registry(), &m_Session->Prefabs());
        SelectOnly(e);
        m_MaybeChanged = true;
    }

    // The AnimGraph Editor's live link: the Animator it shows (the selected entity's if it uses the open graph, else
    // the first one that does) and the clips and bones of a model for its pickers (that entity's, else the selection's)
    // The Behavior Tree Editor watches the selected entity if it runs the open file, else the first that does
    void LinkBehaviorTreeEditor() {
        using namespace Engine;
        BehaviorTreeEditor::LiveView v;
        const std::string& path = m_BehaviorTree.Path();
        if (m_PlayState != PlayState::Edit && !path.empty()) {
            auto& reg = m_Scene.Registry();
            auto& scripts = m_Session->Scripts();
            ScriptEngine::BehaviorLive live;
            auto tryOne = [&](entt::entity e) {
                if (!reg.valid(e) || !reg.all_of<BehaviorTreeComponent>(e) || reg.get<BehaviorTreeComponent>(e).Path != path) return false;
                if (!scripts.BehaviorState(e, live)) return false;
                v.Live = true;
                v.Entity = reg.get<TagComponent>(e).Tag;
                v.Tree = live.Tree;
                v.States = std::move(live.States);
                v.Ticks = live.Ticks;
                v.Blackboard = std::move(live.Blackboard);
                return true;
            };
            if (!tryOne(m_Selected))
                for (auto [e, bc] : reg.view<BehaviorTreeComponent>().each()) if (tryOne(e)) break;
        }
        m_BehaviorTree.SetLive(std::move(v));
    }

    void LinkAnimGraphEditor() {
        using namespace Engine;
        auto& reg = m_Scene.Registry();
        auto skinned = [&](entt::entity e) -> const Model* {
            const auto* mr = reg.try_get<MeshRendererComponent>(e);
            const Model* m = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
            return m && m->IsSkinned() ? m : nullptr;
        };
        const std::string& path = m_AnimGraph.Path();
        entt::entity liveEntity = entt::null;
        if (!path.empty()) {
            const bool selectedUses = m_Selected != entt::null && reg.valid(m_Selected) &&
                reg.all_of<AnimatorComponent>(m_Selected) && reg.get<AnimatorComponent>(m_Selected).Graph == path;
            if (selectedUses) liveEntity = m_Selected;
            else for (auto [e, an] : reg.view<AnimatorComponent>().each()) if (an.Graph == path && an.GraphData) { liveEntity = e; break; }
        }
        if (liveEntity != entt::null && skinned(liveEntity))
            m_AnimGraph.SetLive(&reg.get<AnimatorComponent>(liveEntity), reg.get<TagComponent>(liveEntity).Tag);
        else m_AnimGraph.SetLive(nullptr, "");
        const Model* model = liveEntity != entt::null ? skinned(liveEntity) : nullptr;
        if (!model && m_Selected != entt::null && reg.valid(m_Selected)) model = skinned(m_Selected);
        if (model) m_AnimGraph.SetModel(model->AnimationNames(), model->NodeNames());
        else m_AnimGraph.SetModel({}, {});
    }

    static std::vector<std::string> ListAnimGraphFiles() {
        std::vector<std::string> out;
        std::error_code ec;
        for (const auto& f : std::filesystem::directory_iterator(std::filesystem::u8path(Projects::Current().AssetDir()) / "AnimGraphs", ec))
            if (f.is_regular_file() && f.path().extension() == ".json") out.push_back("AnimGraphs/" + f.path().filename().string());
        std::sort(out.begin(), out.end());
        return out;
    }

    // Quitting with unsaved changes in the Dialogue Editor: asked before the scene's own question
    void DrawDialogueQuitModal() {
        if (m_AskDialogueQuit && !ImGui::IsPopupOpen("Unsaved dialogue changes")) ImGui::OpenPopup("Unsaved dialogue changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved dialogue changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        const std::string path = m_Dialogue.Path();
        ImGui::Text("The dialogue %s has unsaved changes.", path.empty() ? "(not saved yet)" : path.c_str());
        if (path.empty()) ImGui::TextDisabled("Use File > Save As in the Dialogue Editor to keep it.");
        ImGui::Spacing();
        if (!path.empty() && ImGui::Button("Save", ImVec2(110, 0)) && m_Dialogue.SaveIfNamed()) {
            m_AskDialogueQuit = false;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110, 0))) {
            m_AskDialogueQuit = false;
            m_DialogueDiscarded = true;
            ImGui::CloseCurrentPopup();
            RequestQuit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_AskDialogueQuit = false; m_SwitchProject.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }

    void RequestLoad(const std::string& file) {
        if (!m_Stages.empty()) { LOG_WARN("Leave prefab mode before opening another scene"); return; }
        if (m_History.IsDirty()) { m_Confirm = ConfirmAction::Load; m_ConfirmFile = file; }
        else m_PendingSceneLoad = file;
    }

    void DrawUnsavedChangesModal() {
        if (m_Confirm != ConfirmAction::None && !ImGui::IsPopupOpen("Unsaved changes")) ImGui::OpenPopup("Unsaved changes");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;

        ImGui::Text("%s has unsaved changes.", m_SceneFile.c_str());
        ImGui::TextDisabled(m_Confirm == ConfirmAction::Quit ? (m_SwitchProject.empty() ? "Save them before quitting?" : "Save them before opening the other project?")
            : m_Confirm == ConfirmAction::New ? "Save them before starting a new scene?" : "Save them before loading %s?",
            m_ConfirmFile.c_str());
        ImGui::Spacing();
        auto proceed = [this] {
            if (m_Confirm == ConfirmAction::Quit) { m_QuitConfirmed = true; Close(); }
            else if (m_Confirm == ConfirmAction::Load) m_PendingSceneLoad = m_ConfirmFile;
            else if (m_Confirm == ConfirmAction::New) m_PendingNewScene = true;
            m_Confirm = ConfirmAction::None;
            ImGui::CloseCurrentPopup();
        };
        if (ImGui::Button("Save", ImVec2(110, 0))) { if (SaveScene(m_SceneFile)) proceed(); }
        ImGui::SameLine();
        if (ImGui::Button("Don't save", ImVec2(110, 0))) proceed();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            m_Confirm = ConfirmAction::None;
            m_SwitchProject.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void SpawnMaterialGrid() {
        using namespace Engine;
        EnsureSphere();

        // Rows: metallic 0 -> 1 (top to bottom). Columns: roughness 0.05 -> 1 (left to right).
        const int n = 5;
        for (int row = 0; row < n; row++) {
            for (int col = 0; col < n; col++) {
                auto e = m_Scene.CreateEntity("Sphere");
                e.Get<TransformComponent>().Position = glm::vec3((col - 2) * 1.3f, 2.0f + (2 - row) * 1.3f, -3.5f);
                auto& mr = e.Add<MeshRendererComponent>();
                mr.Geometry = m_Sphere;
                mr.Overrides.Color = glm::vec3(0.9f, 0.55f, 0.25f);    // copper-ish; a test grid of overrides, not 25 material files
                mr.Overrides.Metallic = row / float(n - 1);
                mr.Overrides.Roughness = 0.05f + 0.95f * col / float(n - 1);
            }
        }
    }

    // ---- the script debugger
    void DrawScriptDebugger() {
        // the first time: a tab beside the Viewport (it wants room)
        if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
            ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);
        if (m_FocusDebugger) { ImGui::SetNextWindowFocus(); m_FocusDebugger = false; }
        m_DebuggerWin.Mono = m_MonoFont;
        m_DebuggerWin.Draw(&m_ShowDebugger, m_Break);
    }

    // A script stopped (breakpoint, step, pause, error): the game is frozen inside it. Until an answer, only UI frames
    // run: the Script Debugger, the Console and the last Viewport picture. Stop Play / closing the window: no more
    // breaks this Play, and Play stops next frame (closing: then the editor's usual quit).
    Engine::DebugAction RunDebugBreak(Engine::DebugBreak& b) {
        if (ImGuiContext* ctx = ImGui::GetCurrentContext(); ctx && ctx->WithinFrameScope) {
            // called from a UI action that runs Lua (a Quests window command): no frame of our own can start here
            if (!m_DebugWarnedNested) LOG_WARN("Script debugger: a break from inside the editor's UI is skipped");
            m_DebugWarnedNested = true;
            return Engine::DebugAction::Continue;
        }
        const Engine::DebugFrame* f = b.Frames.empty() ? nullptr : &b.Frames[0];
        LOG_INFO("Script debugger: paused ({}) at {}:{}", b.Reason, f ? f->Source : std::string("?"), f ? f->Line : 0);
        m_Break = &b;
        m_ShowDebugger = true;
        m_FocusDebugger = true;
        m_DebuggerWin.OnBreak(b);
        Engine::Input::SetCursorLocked(false);   // a script may have locked it
        Engine::DebugAction a = Engine::DebugAction::Continue;
        for (;;) {
            if (!ModalFrame([this]() { DrawPausedUI(); })) { a = Engine::DebugAction::Stop; break; }
            if (m_DebuggerWin.HasAction()) { a = m_DebuggerWin.TakeAction(); break; }
        }
        m_Break = nullptr;
        if (a == Engine::DebugAction::Stop) m_PlayCmd = PlayCmd::Stop;
        return a;
    }

    void DrawPausedUI() {
        // the same strips as the usual frame (so the docked layout doesn't move), then only the panels that are safe
        // while a script is half-way through: nothing here touches the scene
        if (ImGui::BeginMainMenuBar()) {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "Paused in a script: Continue (F5), Step Over (F10), Step Into (F11), Step Out (Shift+F11)");
            ImGui::EndMainMenuBar();
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 5.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.125f, 0.13f, 0.145f, 1.0f));
        if (ImGui::BeginViewportSideBar("##Toolbar", ImGui::GetMainViewport(), ImGuiDir_Up, ImGui::GetFrameHeight() + 10.0f,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse))
            ImGui::TextDisabled("The game is paused inside a script");
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());
        if (ImGui::Begin("Scene###Viewport")) {       // the last pictures, as they were
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            ImGui::Image((ImTextureID)(intptr_t)m_Renderer->GetOutput(), avail, ImVec2(0, 1), ImVec2(1, 0));
        }
        ImGui::End();
        if (m_GameView && m_GameRendered) {
            if (ImGui::Begin("Game")) {
                const ImVec2 avail = ImGui::GetContentRegionAvail();
                ImGui::Image((ImTextureID)(intptr_t)m_GameRenderer->GetOutput(), avail, ImVec2(0, 1), ImVec2(1, 0));
            }
            ImGui::End();
        }
        if (m_ShowConsole) DrawConsolePanel();
        m_ShowDebugger = true;
        DrawScriptDebugger();
    }

    void StartPlay() {
        if (m_PlayState != PlayState::Edit) return;
        m_Sequencer.EndPreview(m_Scene);   // the scene as it really is
        m_Snapshot = m_Scene.Capture(m_Selected, m_SnapshotSelected);
        m_PlaySettings = GatherSettings();   // put back on Stop if a level change replaced them
        m_PlayMix = m_Session->Audio().GetMix();   // scripts' audio.set_volume lasts until Stop
        m_PlaySky = m_Scene.Sky;                   // the clock runs during Play (and scripts may change the sky): Stop puts it back
        m_PlayCameraFx = m_Scene.CameraFx;         // scripts may change the camera effects (scene.camera_effects): likewise
        m_PlayPostShaders = m_Scene.PostShaders;   // and the post shaders (scene.post_shaders / post_shader)
        m_Session->Scripts().SetInputOverrides(nlohmann::json::object());   // every Play starts from input.json (input.set_bindings lasts one Play)
        m_PlayState = PlayState::Play;
        if (m_FocusGameOnPlay) {          // the Game view in front, with the keyboard (Stop puts the Scene view back if it was)
            m_GameAutoFocused = !m_GameVisible;
            m_GameView = true;
            m_FocusGameTab = 30;
        }
    }

    void StopPlay() {
        if (m_PlayState == PlayState::Edit) return;
        m_Session->Audio().SetMix(m_PlayMix);
        m_Scene.Sky = m_PlaySky;
        m_Scene.CameraFx = m_PlayCameraFx;
        m_Scene.PostShaders = m_PlayPostShaders;
        m_Selection.clear();
        m_Selected = m_Scene.Restore(m_Snapshot, m_SnapshotSelected);
        m_Snapshot.clear();
        m_Spawned.clear();            // those handles died with the old registry
        m_PlayState = PlayState::Edit;
        if (m_GameAutoFocused) { m_FocusSceneTab = 30; m_GameAutoFocused = false; }
    }

    // Size a collider to the mesh's bounds
    static void FitCollider(const Engine::MeshRendererComponent& mr, Engine::ColliderShape shape, glm::vec3& size, glm::vec3& center) {
        if (!mr.Geometry) return;
        glm::vec3 lo, hi;
        mr.Geometry->GetLocalBounds(lo, hi);
        glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
        for (int i = 0; i < 8; i++) {
            glm::vec3 c((i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z);
            glm::vec3 w = glm::vec3(mr.LocalOffset * glm::vec4(c, 1.0f));
            mn = glm::min(mn, w);
            mx = glm::max(mx, w);
        }
        size = mx - mn;
        center = (mn + mx) * 0.5f;
        if (shape == Engine::ColliderShape::Sphere) size = glm::vec3(std::max({ size.x, size.y, size.z }));
        if (shape == Engine::ColliderShape::Capsule) size = glm::vec3(std::max(size.x, size.z), size.y, std::max(size.x, size.z));
    }
    static void FitCollider(const Engine::MeshRendererComponent& mr, Engine::RigidBodyComponent& rb) {
        FitCollider(mr, rb.Shape, rb.Size, rb.Center);
    }

    // Shape, size and centre fields, shared by the Rigid Body and Collider sections
    void ShapeFields(Engine::Entity e, Engine::ColliderShape& shape, glm::vec3& size, glm::vec3& center,
        bool allowNone, bool dynamic) {
        using namespace Engine;
        int s = (int)shape;
        // Same order as the enum (the numbers are stored in scene files)
        const char* items = allowNone ? "Box\0Sphere\0Convex hull\0Mesh\0Capsule\0None (child colliders only)\0Terrain\0"
                                      : "Box\0Sphere\0Convex hull\0Mesh\0Capsule\0";
        if (ImGui::Combo("Shape", &s, items)) shape = (ColliderShape)s;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Capsule: a pill along local Y, for characters.\n"
                "Convex hull: the mesh's outer shape, any body type.\n"
                "Mesh: its exact triangles, for static and kinematic bodies (level geometry).\n"
                "Child entities with a Collider component add more shapes to this body.");

        if (shape == ColliderShape::ConvexHull || shape == ColliderShape::Mesh) {
            const bool hasMesh = e.Has<MeshRendererComponent>() && e.Get<MeshRendererComponent>().Geometry;
            if (!hasMesh) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Needs a Mesh Renderer (a box is used)");
            else ImGui::TextDisabled("Built from the Mesh Renderer (%u triangles), scaled with the entity",
                e.Get<MeshRendererComponent>().Geometry->TriangleCount());
            if (shape == ColliderShape::Mesh && dynamic)
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "Dynamic bodies can't use a mesh: a convex hull is used");
        }
        else if (shape == ColliderShape::None) {
            ImGui::TextDisabled("Only the Collider components of child entities");
        }
        else if (shape == ColliderShape::Terrain) {
            if (!e.Has<TerrainComponent>()) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Needs a Terrain component (a box is used)");
            else ImGui::TextDisabled("The terrain's heights as a height field, scaled with the entity");
            if (dynamic) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "A terrain can't be dynamic: use Static");
        }
        else {
            if (shape == ColliderShape::Sphere) ImGui::DragFloat("Diameter", &size.x, 0.02f, 0.01f, 100.0f);
            else if (shape == ColliderShape::Capsule) {
                ImGui::DragFloat("Diameter", &size.x, 0.02f, 0.01f, 100.0f);
                ImGui::DragFloat("Height", &size.y, 0.02f, 0.01f, 100.0f);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Total height, caps included");
            }
            else ImGui::DragFloat3("Size", &size.x, 0.02f, 0.01f, 100.0f);
            ImGui::DragFloat3("Center", &center.x, 0.02f);
            if (ImGui::Button("Fit to mesh") && e.Has<MeshRendererComponent>())
                FitCollider(e.Get<MeshRendererComponent>(), shape, size, center);
        }
    }

    void EnsureSphere() { if (!m_Sphere) m_Sphere = m_Resources->Sphere(); }

    std::string m_FracturePreview;                    // Inspector > Fracture > Check the pieces
    entt::entity m_FracturePreviewFor = entt::null;
    Engine::Entity SpawnBody(bool sphere, const glm::vec3& pos, const glm::vec3& velocity, bool select) {
        using namespace Engine;
        if (sphere) EnsureSphere();
        auto e = m_Scene.CreateEntity(sphere ? "Ball" : "Box");
        auto& t = e.Get<TransformComponent>();
        t.Position = pos;
        t.Scale = glm::vec3(0.5f);

        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = sphere ? std::shared_ptr<Renderable>(m_Sphere) : std::shared_ptr<Renderable>(m_Cube);
        mr.Overrides.Color = glm::vec3(Rand(0.3f, 1.0f), Rand(0.3f, 1.0f), Rand(0.3f, 1.0f));   // thrown during Play: an override
        mr.Overrides.Roughness = 0.4f;

        auto& rb = e.Add<RigidBodyComponent>();
        rb.Shape = sphere ? ColliderShape::Sphere : ColliderShape::Box;
        rb.Restitution = sphere ? 0.5f : 0.2f;
        rb.InitialVelocity = velocity;

        if (select) m_Selected = e.GetHandle();
        return e;
    }

    // Sound files under Assets/Sounds, as clip paths ("Sounds/x.wav")
    static std::vector<std::string> ListSoundFiles() {
        std::vector<std::string> files;
        std::error_code ec;
        for (const auto& f : std::filesystem::directory_iterator(std::filesystem::u8path(Projects::Current().AssetDir()) / "Sounds", ec)) {
            const auto ext = f.path().extension().string();
            if (ext == ".wav" || ext == ".mp3" || ext == ".flac") files.push_back("Sounds/" + f.path().filename().string());
        }
        std::sort(files.begin(), files.end());
        return files;
    }

    // ------------------------------------------------------------ scene files
    static std::string ScenePath(const std::string& file) { return Projects::Current().AssetDir() + "Scenes/" + file; }

    std::vector<std::string> ListSceneFiles() const {
        std::vector<std::string> files;
        std::error_code ec;
        for (const auto& f : std::filesystem::directory_iterator(std::filesystem::u8path(Projects::Current().AssetDir()) / "Scenes", ec))
            if (f.path().extension() == ".json") files.push_back(f.path().filename().string());
        std::sort(files.begin(), files.end());
        return files;
    }

    Engine::SceneSettings GatherSettings() const {
        Engine::SceneSettings s;
        m_Renderer->GatherSettings(s);           // environment (incl. a pending one), sky, post, AO, bloom, shadows
        s.Gravity = m_Gravity;
        s.CameraPosition = m_Camera->Position;
        s.CameraYaw = m_Camera->GetYaw();
        s.CameraPitch = m_Camera->GetPitch();
        s.CameraFocusDistance = m_Camera->FocusDistance;
        return s;
    }

    // Scene settings are part of undo: each state keeps the settings block (SceneSerializer::SettingsToJson, the scene's
    // sections too) without the editor camera; undo puts them back (not the camera). Prefab stages' histories don't.
    void HookHistory() {
        m_History.SettingsKey = [this] {
            nlohmann::json j = Engine::SceneSerializer::SettingsToJson(GatherSettings(), Engine::SceneSections::From(m_Scene));
            j.erase("camera");
            return j.dump();
        };
        m_History.ApplySettings = [this](const std::string& text) {
            const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
            if (!j.is_object()) return;
            Engine::SceneSettings s = GatherSettings();
            Engine::SceneSections sec = Engine::SceneSections::From(m_Scene);
            std::string why;
            if (!Engine::SceneSerializer::SettingsFromJson(j, s, sec, &why)) { LOG_WARN("Undo: the scene settings don't read back ({})", why); return; }
            sec.ApplyTo(m_Scene);
            ApplyRenderSettings(s);
        };
    }

    // The renderer's part and gravity, not the editor camera (used when Play ends after a level change)
    void ApplyRenderSettings(const Engine::SceneSettings& s) {
        m_Renderer->ApplySettings(s);
        m_Gravity = s.Gravity;
        m_Session->Physics().SetGravity(m_Gravity);
    }

    void ApplySettings(const Engine::SceneSettings& s) {
        m_Renderer->ApplySettings(s);            // a new environment bakes at the start of the next Render
        m_Gravity = s.Gravity;
        m_Session->Physics().SetGravity(m_Gravity);
        m_Camera->Position = s.CameraPosition;
        m_Camera->FocusDistance = s.CameraFocusDistance;
        m_Camera->SetOrientation(s.CameraYaw, s.CameraPitch);
    }

    bool SaveScene(const std::string& file) {
        m_Sequencer.EndPreview(m_Scene);   // never save a preview's poses
        if (m_PlayState != PlayState::Edit) { LOG_WARN("Stop Play before saving the scene"); return false; }
        const Engine::SceneSettings s = GatherSettings();
        // Terrain heights and paint go to their own files (Assets/Terrains), which the scene file names
        // Save As (another file name): the terrains get files of their own, so the two scenes don't share them
        if (!TerrainEditor::SaveTerrains(m_Scene, *m_Resources, Projects::Current().AssetDir(), file, file != m_SceneFile))
            LOG_WARN("A terrain could not be saved (see above)");
        if (!Engine::SceneSerializer(m_Scene, m_Resources->Registry(), &m_Session->Prefabs()).Save(ScenePath(file), &s))
            return false;
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry());   // an edit not recorded yet is part of what was saved
        m_History.MarkSaved();
        m_SceneFile = file;
        m_HistoryFor = file;
        PersistHistory();
        return true;
    }

    // ------------------------------------------------------------------ undo across restarts
    // <project>/Library/History/<scene file, '/' as '_'>.json: written on Save and when the editor closes, read when the
    // scene opens if the file is still the one saved (EditorHistory::WriteFile / ReadFile). MDB_KEEP_HISTORY=0 turns it off.
    std::string HistoryPath(const std::string& sceneFile) const {
        std::string name = sceneFile;
        for (char& c : name) if (c == '/' || c == '\\' || c == ':') c = '_';
        return Projects::Current().Root + "Library/History/" + name;
    }
    std::string SceneFileHash(const std::string& sceneFile) const {
        std::ifstream f(std::filesystem::u8path(ScenePath(sceneFile)), std::ios::binary);
        if (!f) return {};
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string bytes = ss.str();
        uint64_t h = 1469598103934665603ull;
        for (unsigned char c : bytes) { h ^= c; h *= 1099511628211ull; }
        char hex[17];
        std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)h);
        return hex;
    }
    bool KeepHistory() const { return EnvVar("MDB_KEEP_HISTORY") != "0"; }
    void PersistHistory() {
        if (!KeepHistory() || !m_Stages.empty() || m_HistoryFor.empty() || m_HistoryFor != m_SceneFile) return;
        if (m_History.SavedIndex() < 0) return;      // the file on disk isn't any state of this history
        if (m_History.Size() <= 1) {                 // nothing to undo or redo: no file (and none left from before)
            std::error_code ec;
            std::filesystem::remove(std::filesystem::u8path(HistoryPath(m_SceneFile)), ec);
            return;
        }
        const std::string hash = SceneFileHash(m_SceneFile);
        if (hash.empty()) return;
        const auto t0 = std::chrono::steady_clock::now();
        std::string why;
        if (!m_History.WriteFile(HistoryPath(m_SceneFile), m_SceneFile, hash, m_Resources->Registry(), &why))
            LOG_WARN("Undo history not kept: {}", why);
        else LOG_INFO("Undo history of {} kept ({} steps, {:.0f} ms)", m_SceneFile, m_History.Size() - 1,
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    void RestoreHistory() {
        if (!KeepHistory() || m_SceneFile.empty() || m_HistoryFor != m_SceneFile) return;
        const std::string path = HistoryPath(m_SceneFile);
        if (!std::filesystem::exists(std::filesystem::u8path(path))) return;
        const auto t0 = std::chrono::steady_clock::now();
        std::string why;
        if (m_History.ReadFile(path, SceneFileHash(m_SceneFile), m_Scene, m_Selected, m_Resources->Registry(), &why))
            LOG_INFO("Undo history of {} restored: {} step(s) to undo, {} to redo ({:.0f} ms)", m_SceneFile,
                m_History.Index(), m_History.Size() - 1 - m_History.Index(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        else LOG_INFO("Undo history of {} not restored: {}", m_SceneFile, why);
    }

    bool LoadScene(const std::string& file) {
        m_Sequencer.EndPreview(m_Scene);
        if (m_PlayState != PlayState::Edit) { LOG_WARN("Stop Play before loading a scene"); return false; }
        Engine::SceneSettings s = GatherSettings();   // older files without a section keep these
        if (!Engine::SceneSerializer(m_Scene, m_Resources->Registry(), &m_Session->Prefabs()).Load(ScenePath(file), &s)) return false;
        m_Selected = entt::null;
        m_Spawned.clear();
        ApplySettings(s);
        m_SceneFile = file;
        m_HistoryFor = file;
        m_History.Reset(m_Scene, m_Selected, m_Resources->Registry());   // a fresh history, counts as saved
        RestoreHistory();                                                 // or the one kept when it was last saved
        m_MaybeChanged = false;
        return true;
    }

    static std::string EnvVar(const char* name) { return Engine::GetEnv(name); }

    // ------------------------------------------------------------ example levels (DemoLevels.cpp)
    LevelAssets MakeLevelAssets() {
        EnsureSphere();
        LevelAssets a{ m_Cube, m_Plane, m_Sphere, m_Checker, m_Resources->LoadModel("Models/Fox.glb"),
            m_Resources->LoadTexture("Textures/fence.png"), m_Resources->LoadTexture("Textures/window.png"),
            m_Resources->Capsule(), m_Resources->Cone(), m_Resources->Grid() };
        const char* layers[4] = { "grass", "earth", "rock", "sand" };
        for (int i = 0; i < 4; i++) a.TerrainLayers[i] = m_Resources->LoadTexture(std::string("Textures/Terrain/") + layers[i] + ".jpg");
        a.TerrainSurface = [this](const Engine::TerrainLayer& L) { return m_Resources->LoadTerrainSurface(L); };
        a.LoadMaterial = [this](const std::string& p) { return m_Resources->LoadMaterial(p); };
        a.MaterialForLook = [this](const std::string& n, const Engine::MaterialDesc& d) { return m_Resources->MaterialForLook(n, d); };
        return a;
    }
    void BuildLevel(void (*build)(Engine::Scene&, const LevelAssets&, Engine::PrefabLibrary&)) {
        m_Selected = entt::null;
        m_Spawned.clear();
        build(m_Scene, MakeLevelAssets(), m_Session->Prefabs());
        if (build == BuildTerrainDemo) {                   // above the hills, looking over the meadow
            m_Camera->Position = glm::vec3(0.0f, 24.0f, 46.0f);
            m_Camera->FocusDistance = 50.0f;
            m_Camera->SetOrientation(-90.0f, -24.0f);
        }
        if (build == BuildRoadsDemo) {                     // over the valley, looking down the river
            m_Camera->Position = glm::vec3(-70.0f, 40.0f, -70.0f);
            m_Camera->FocusDistance = 80.0f;
            m_Camera->SetOrientation(45.0f, -24.0f);
        }
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry(),
            build == BuildCoinRush ? "Build Coin Rush" : build == BuildTacticsTest ? "Build tactics test" : build == BuildTacticsCellar ? "Build tactics cellar" : build == BuildTerrainDemo ? "Build terrain demo" : build == BuildRoadsDemo ? "Build roads demo" : "Build script demo");   // undoable like any edit
    }

    // ------------------------------------------------------------ game camera
    Engine::Camera& ViewCamera() { return *m_Camera; }   // the Scene view's (the Game view's is m_GameCamera)

    // Small frustum outlines for camera entities, so they can be placed in the editor
    void DrawCameraFrustums(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const glm::mat4 vp = ViewCamera().GetViewProjection();
        auto project = [&](const glm::vec3& w, ImVec2& out) {
            glm::vec4 c = vp * glm::vec4(w, 1.0f);
            if (c.w <= 0.01f) return false;
            out = ImVec2(origin.x + (c.x / c.w * 0.5f + 0.5f) * size.x,
                origin.y + (1.0f - (c.y / c.w * 0.5f + 0.5f)) * size.y);
            return true;
        };
        auto line = [&](const glm::vec3& a, const glm::vec3& b, ImU32 col) {
            ImVec2 pa, pb;
            if (project(a, pa) && project(b, pb)) dl->AddLine(pa, pb, col, 1.5f);
        };

        const float aspect = size.y > 0.0f ? size.x / size.y : 16.0f / 9.0f;
        for (auto [e, t, c] : m_Scene.Registry().view<TransformComponent, CameraComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const ImU32 col = IsSelected(e) ? IM_COL32(255, 255, 255, 255) : IM_COL32(200, 200, 210, 150);
            glm::vec3 p, sc;                       // world placement: cameras can sit under a parent
            glm::quat q;
            Scene::Decompose(m_Scene.GetWorldMatrix(e), p, q, sc);
            const glm::vec3 f = q * glm::vec3(0, 0, -1), r = q * glm::vec3(1, 0, 0), u = q * glm::vec3(0, 1, 0);
            const float d = 0.8f, h = std::tan(glm::radians(c.FOV) * 0.5f) * d, w = h * aspect;
            const glm::vec3 k[4] = { p + f * d - r * w - u * h, p + f * d + r * w - u * h,
                                     p + f * d + r * w + u * h, p + f * d - r * w + u * h };
            for (int i = 0; i < 4; i++) { line(p, k[i], col); line(k[i], k[(i + 1) % 4], col); }
            line(k[3] + u * 0.1f, p + f * d + u * (h + 0.3f), col);      // a little "up" roof
            line(k[2] + u * 0.1f, p + f * d + u * (h + 0.3f), col);
            line(k[3] + u * 0.1f, k[2] + u * 0.1f, col);
        }
    }

    // Suns (Directional Lights) are only light: the editor shows each as a ring with a few parallel arrows pointing
    // the way the light travels (local -Z), the same size on screen at any distance. Drawn with ImGui over the
    // Viewport, so never rendered (nor in the game). Clicking the gizmo selects the sun (SunGizmoAt).
    struct SunGizmo { entt::entity E; glm::vec3 Pos, Dir, U, V; float Size; };
    std::vector<SunGizmo> GatherSunGizmos() {
        using namespace Engine;
        std::vector<SunGizmo> out;
        const glm::vec3 eye = ViewCamera().Position;
        for (auto [e, light] : m_Scene.Registry().view<DirectionalLightComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            glm::vec3 p, sc;
            glm::quat q;
            Scene::Decompose(m_Scene.GetWorldMatrix(e), p, q, sc);
            const glm::vec3 dir = glm::normalize(q * glm::vec3(0, 0, -1));
            const glm::vec3 u = glm::normalize(q * glm::vec3(1, 0, 0)), v = glm::normalize(q * glm::vec3(0, 1, 0));
            out.push_back({ e, p, dir, u, v, std::max(glm::length(p - eye) * 0.085f, 0.05f) });
        }
        return out;
    }
    bool ProjectToViewport(const glm::vec3& w, const ImVec2& origin, const ImVec2& size, ImVec2& out) {
        const glm::vec4 c = ViewCamera().GetViewProjection() * glm::vec4(w, 1.0f);
        if (c.w <= 0.01f) return false;
        out = ImVec2(origin.x + (c.x / c.w * 0.5f + 0.5f) * size.x, origin.y + (1.0f - (c.y / c.w * 0.5f + 0.5f)) * size.y);
        return true;
    }
    void DrawSunGizmos(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (const SunGizmo& g : GatherSunGizmos()) {
            const bool selected = IsSelected(g.E);
            const glm::vec3 c = glm::clamp(m_Scene.Registry().get<DirectionalLightComponent>(g.E).Color, 0.0f, 1.0f);
            const ImU32 col = selected ? IM_COL32(255, 255, 255, 255)
                                       : IM_COL32((int)(150 + 105 * c.r), (int)(150 + 105 * c.g), (int)(110 + 100 * c.b), 210);
            const float thick = selected ? 2.2f : 1.5f;
            auto line = [&](const glm::vec3& a, const glm::vec3& b) {
                ImVec2 pa, pb;
                if (ProjectToViewport(a, origin, size, pa) && ProjectToViewport(b, origin, size, pb)) dl->AddLine(pa, pb, col, thick);
            };
            const float s = g.Size, ring = 0.45f * s, len = 1.5f * s, head = 0.28f * s;
            // the ring the light comes through
            const int n = 24;
            for (int i = 0; i < n; i++) {
                const float a0 = 6.2831853f * i / n, a1 = 6.2831853f * (i + 1) / n;
                line(g.Pos + (g.U * std::cos(a0) + g.V * std::sin(a0)) * ring, g.Pos + (g.U * std::cos(a1) + g.V * std::sin(a1)) * ring);
            }
            // parallel arrows: one from the centre, four from the ring
            const glm::vec3 starts[5] = { g.Pos, g.Pos + g.U * ring, g.Pos - g.U * ring, g.Pos + g.V * ring, g.Pos - g.V * ring };
            for (int i = 0; i < 5; i++) {
                const glm::vec3 a = starts[i], b = a + g.Dir * (i == 0 ? len * 1.25f : len);
                line(a, b);
                const glm::vec3 back = b - g.Dir * head;
                line(b, back + g.U * head * 0.45f);
                line(b, back - g.U * head * 0.45f);
                line(b, back + g.V * head * 0.45f);
                line(b, back - g.V * head * 0.45f);
            }
            ImVec2 p;
            if (ProjectToViewport(g.Pos, origin, size, p)) dl->AddCircleFilled(p, selected ? 4.5f : 3.5f, col);
        }
    }
    // The light whose gizmo is under a point of the Viewport (a sun's centre, ring or centre arrow; a bulb), or entt::null
    entt::entity LightGizmoAt(const ImVec2& mouse, const ImVec2& origin, const ImVec2& size) {
        entt::entity best = entt::null;
        float bestDist = 10.0f;                                   // pixels
        auto segDist = [](ImVec2 p, ImVec2 a, ImVec2 b) {
            const ImVec2 ab(b.x - a.x, b.y - a.y), ap(p.x - a.x, p.y - a.y);
            const float l2 = ab.x * ab.x + ab.y * ab.y;
            const float t = l2 > 0.0f ? std::clamp((ap.x * ab.x + ap.y * ab.y) / l2, 0.0f, 1.0f) : 0.0f;
            const float dx = p.x - (a.x + ab.x * t), dy = p.y - (a.y + ab.y * t);
            return std::sqrt(dx * dx + dy * dy);
        };
        if (m_ShowLightGizmos) for (const SunGizmo& g : GatherSunGizmos()) {
            ImVec2 c, tip, r;
            if (!ProjectToViewport(g.Pos, origin, size, c)) continue;
            float d = std::sqrt((mouse.x - c.x) * (mouse.x - c.x) + (mouse.y - c.y) * (mouse.y - c.y));
            if (ProjectToViewport(g.Pos + g.U * 0.45f * g.Size, origin, size, r)) {   // anywhere inside the ring
                const float ringPx = std::sqrt((r.x - c.x) * (r.x - c.x) + (r.y - c.y) * (r.y - c.y));
                if (d < ringPx) d = std::min(d, 4.0f);
            }
            if (ProjectToViewport(g.Pos + g.Dir * 1.9f * g.Size, origin, size, tip)) d = std::min(d, segDist(mouse, c, tip));
            if (d < bestDist) { bestDist = d; best = g.E; }
        }
        // grass blockers: the centre diamond or the outline (not the inside: clicks there pick what is on the ground)
        if (m_ShowGrassBlockers)
            for (auto [e, b] : m_Scene.Registry().view<Engine::GrassBlockerComponent>().each()) {
                if (m_Scene.IsEditorHidden(e)) continue;
                ImVec2 c;
                float d = 1e9f;
                if (ProjectToViewport(glm::vec3(m_Scene.GetWorldMatrix(e)[3]), origin, size, c))
                    d = std::sqrt((mouse.x - c.x) * (mouse.x - c.x) + (mouse.y - c.y) * (mouse.y - c.y));
                const auto pts = BlockerWorldOutline(e, b, 0.0f);
                for (size_t i = 0; i < pts.size(); i++) {
                    ImVec2 a, bb;
                    if (ProjectToViewport(pts[i], origin, size, a) && ProjectToViewport(pts[(i + 1) % pts.size()], origin, size, bb))
                        d = std::min(d, segDist(mouse, a, bb) + 2.0f);   // the diamond wins a close call
                }
                if (d < 7.0f && d < bestDist) { bestDist = d; best = e; }
            }
        // reflection probes: the ball at the capture point
        if (m_ShowLightGizmos)
            for (auto [e, p] : m_Scene.Registry().view<Engine::ReflectionProbeComponent>().each()) {
                if (m_Scene.IsEditorHidden(e)) continue;
                ImVec2 c;
                if (!ProjectToViewport(glm::vec3(m_Scene.GetWorldMatrix(e)[3]), origin, size, c)) continue;
                const float d = std::sqrt((mouse.x - c.x) * (mouse.x - c.x) + (mouse.y - c.y) * (mouse.y - c.y));
                if (d < kProbeIconRadius + 2.0f && d < bestDist) { bestDist = d; best = e; }
            }
        if (m_ShowLightGizmos)
            for (auto [e, v] : m_Scene.Registry().view<Engine::LightProbeVolumeComponent>().each()) {
                if (m_Scene.IsEditorHidden(e)) continue;
                ImVec2 c;
                if (!ProjectToViewport(glm::vec3(m_Scene.GetWorldMatrix(e)[3]), origin, size, c)) continue;
                const float d = std::sqrt((mouse.x - c.x) * (mouse.x - c.x) + (mouse.y - c.y) * (mouse.y - c.y));
                if (d < kProbeIconRadius + 2.0f && d < bestDist) { bestDist = d; best = e; }
            }
        // point lights: the lightbulb icon
        if (m_ShowLightGizmos) for (auto [e, light] : m_Scene.Registry().view<Engine::PointLightComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            ImVec2 c;
            if (!ProjectToViewport(glm::vec3(m_Scene.GetWorldMatrix(e)[3]), origin, size, c)) continue;
            const float r = kBulbRadius;
            const ImVec2 glass(c.x, c.y - r * 0.35f);
            float d = std::sqrt((mouse.x - glass.x) * (mouse.x - glass.x) + (mouse.y - glass.y) * (mouse.y - glass.y)) - r;
            if (mouse.x > c.x - r * 0.6f && mouse.x < c.x + r * 0.6f && mouse.y > glass.y && mouse.y < c.y + r * 1.25f) d = 0.0f;   // the base
            d = std::max(d, 0.0f);
            if (d < 4.0f && d < bestDist) { bestDist = d; best = e; }
        }
        return best;
    }

    // Grass Blockers: their shape as an outline lying on the ground (on a terrain, following it), a fainter inner one
    // where a soft edge reaches full strength, and a small diamond at the centre. Editor only, never rendered.
    static std::vector<glm::vec2> BlockerOutline(Engine::GrassBlockerShape shape, glm::vec2 size) {
        using Engine::GrassBlockerShape;
        std::vector<glm::vec2> out;
        if (shape == GrassBlockerShape::Circle) {
            for (int i = 0; i < 48; i++) {
                const float a = 6.2831853f * i / 48;
                out.push_back(glm::vec2(std::cos(a), std::sin(a)) * size.x * 0.5f);
            }
        }
        else if (shape == GrassBlockerShape::Capsule) {
            const float r = size.y * 0.5f, half = std::max(size.x * 0.5f - r, 0.0f);
            for (int i = 0; i <= 24; i++) {                       // right end, then left end
                const float a = -1.5707963f + 3.1415927f * i / 24;
                out.push_back(glm::vec2(half + std::cos(a) * r, std::sin(a) * r));
            }
            for (int i = 0; i <= 24; i++) {
                const float a = 1.5707963f + 3.1415927f * i / 24;
                out.push_back(glm::vec2(-half + std::cos(a) * r, std::sin(a) * r));
            }
        }
        else {
            const glm::vec2 h = size * 0.5f;
            const glm::vec2 c[4] = { { -h.x, -h.y }, { h.x, -h.y }, { h.x, h.y }, { -h.x, h.y } };
            for (int s = 0; s < 4; s++)                           // each side in steps, to follow a terrain
                for (int i = 0; i < 12; i++) out.push_back(glm::mix(c[s], c[(s + 1) % 4], i / 12.0f));
        }
        return out;
    }
    // A blocker's outline in world space, on the ground under it where there is a terrain
    std::vector<glm::vec3> BlockerWorldOutline(entt::entity e, const Engine::GrassBlockerComponent& b, float inset) {
        std::vector<glm::vec3> out;
        glm::vec2 size = b.Size - glm::vec2(2.0f * inset);
        if (b.Shape == Engine::GrassBlockerShape::Circle ? size.x <= 0.0f : (size.x <= 0.0f || size.y <= 0.0f)) return out;
        const glm::mat4 M = m_Scene.GetWorldMatrix(e);
        for (const glm::vec2& p : BlockerOutline(b.Shape, size)) {
            glm::vec3 w = glm::vec3(M * glm::vec4(p.x, 0.0f, p.y, 1.0f));
            float y;
            if (Engine::TerrainSurfaceAt(m_Scene, w.x, w.z, y)) w.y = y + 0.03f;
            out.push_back(w);
        }
        return out;
    }
    void DrawGrassBlockers(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, b] : m_Scene.Registry().view<GrassBlockerComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const bool selected = IsSelected(e);
            const ImU32 col = selected ? IM_COL32(170, 255, 190, 255) : IM_COL32(90, 220, 120, 200);
            auto loop = [&](const std::vector<glm::vec3>& pts, ImU32 c, float thick) {
                for (size_t i = 0; i < pts.size(); i++) {
                    ImVec2 a, bb;
                    if (ProjectToViewport(pts[i], origin, size, a) && ProjectToViewport(pts[(i + 1) % pts.size()], origin, size, bb))
                        dl->AddLine(a, bb, c, thick);
                }
            };
            loop(BlockerWorldOutline(e, b, 0.0f), col, selected ? 2.2f : 1.5f);
            if (b.Softness > 0.0f) loop(BlockerWorldOutline(e, b, b.Softness), (col & 0x00FFFFFFu) | (90u << 24), 1.0f);
            ImVec2 c;
            if (ProjectToViewport(glm::vec3(m_Scene.GetWorldMatrix(e)[3]), origin, size, c)) {
                const float r = selected ? 6.0f : 5.0f;
                dl->AddQuadFilled(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y), col);
            }
        }
    }

    // Reflection probes: their box (the blend distance's outer box fainter when selected) and a small mirror ball at the
    // capture point (clicks on it select the probe; Viewport > View > Light Gizmos)
    static constexpr float kProbeIconRadius = 8.0f;   // pixels
    // Level streams: the box (orange; brighter when selected), the stream's file and, during Play, its state
    void DrawLevelStreams(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, ls] : m_Scene.Registry().view<LevelStreamComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const bool selected = IsSelected(e);
            const glm::mat4 M = m_Scene.GetWorldMatrix(e);
            const glm::vec3 half = ls.Size * 0.5f;
            std::string label = ls.Scene.empty() ? std::string("(no scene)") : ls.Scene;
            ImU32 col = selected ? IM_COL32(255, 190, 90, 255) : IM_COL32(230, 150, 60, 140);
            if (m_PlayState != PlayState::Edit) {
                const uint64_t id = m_Scene.GetID(e);
                const StreamState st = m_Session->Streams().State(id);
                if (st == StreamState::Loaded) { label += "  (in)"; col = selected ? IM_COL32(140, 255, 140, 255) : IM_COL32(110, 220, 110, 150); }
                else if (st == StreamState::Loading) label += "  (loading " + std::to_string((int)(m_Session->Streams().Progress(id) * 100.0f)) + "%)";
                else label += "  (out)";
            }
            glm::vec3 w[8];
            for (int k = 0; k < 8; k++)
                w[k] = glm::vec3(M * glm::vec4(k & 1 ? half.x : -half.x, k & 2 ? half.y : -half.y, k & 4 ? half.z : -half.z, 1.0f));
            static const int edges[12][2] = { {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7} };
            for (const auto& ed : edges) {
                ImVec2 a, b;
                if (ProjectToViewport(w[ed[0]], origin, size, a) && ProjectToViewport(w[ed[1]], origin, size, b))
                    dl->AddLine(a, b, col, selected ? 2.0f : 1.0f);
            }
            ImVec2 c;
            if ((selected || m_PlayState != PlayState::Edit) && ProjectToViewport(glm::vec3(M * glm::vec4(0, half.y, 0, 1)), origin, size, c))
                dl->AddText(ImVec2(c.x + 4.0f, c.y - 16.0f), col, label.c_str());
        }
    }

    // Reverb Zones: their box (purple; brighter when selected or while the listener is in it during Play) and, when
    // selected, the blend distance as a faint larger box
    // Decal components: the selected ones' boxes (amber), with an arrow down the box's -Y (the way it projects)
    void DrawDecalBoxes(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, d] : m_Scene.Registry().view<DecalComponent>().each()) {
            if (m_Scene.IsEditorHidden(e) || !IsSelected(e)) continue;
            const ImU32 col = IM_COL32(255, 200, 80, 230);
            const glm::mat4 M = m_Scene.GetWorldMatrix(e);
            const glm::vec3 half = d.Size * 0.5f;
            glm::vec3 w[8];
            for (int k = 0; k < 8; k++)
                w[k] = glm::vec3(M * glm::vec4(k & 1 ? half.x : -half.x, k & 2 ? half.y : -half.y, k & 4 ? half.z : -half.z, 1.0f));
            static const int edges[12][2] = { {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7} };
            for (const auto& ed : edges) {
                ImVec2 a, b;
                if (ProjectToViewport(w[ed[0]], origin, size, a) && ProjectToViewport(w[ed[1]], origin, size, b))
                    dl->AddLine(a, b, col, 1.5f);
            }
            ImVec2 top, bottom;
            if (ProjectToViewport(glm::vec3(M * glm::vec4(0, half.y, 0, 1)), origin, size, top) &&
                ProjectToViewport(glm::vec3(M * glm::vec4(0, -half.y, 0, 1)), origin, size, bottom)) {
                dl->AddLine(top, bottom, col, 1.5f);
                dl->AddCircleFilled(bottom, 3.5f, col);
            }
        }
    }

    void DrawReverbZones(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const AudioReverb& now = m_Session->Audio().CurrentReverb();
        for (auto [e, z] : m_Scene.Registry().view<ReverbZoneComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const bool selected = IsSelected(e);
            const bool heard = m_PlayState != PlayState::Edit && now.Zone == e;
            const ImU32 col = selected || heard ? IM_COL32(210, 150, 255, 255) : IM_COL32(170, 110, 230, 140);
            const glm::mat4 M = m_Scene.GetWorldMatrix(e);
            auto box = [&](const glm::vec3& half, ImU32 c, float thick) {
                glm::vec3 w[8];
                for (int k = 0; k < 8; k++)
                    w[k] = glm::vec3(M * glm::vec4(k & 1 ? half.x : -half.x, k & 2 ? half.y : -half.y, k & 4 ? half.z : -half.z, 1.0f));
                static const int edges[12][2] = { {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7} };
                for (const auto& ed : edges) {
                    ImVec2 a, b;
                    if (ProjectToViewport(w[ed[0]], origin, size, a) && ProjectToViewport(w[ed[1]], origin, size, b))
                        dl->AddLine(a, b, c, thick);
                }
            };
            box(z.Size * 0.5f, col, selected ? 2.0f : 1.0f);
            if (selected && z.BlendDistance > 0.0f) {
                const glm::vec3 axes(glm::length(glm::vec3(M[0])), glm::length(glm::vec3(M[1])), glm::length(glm::vec3(M[2])));
                box(z.Size * 0.5f + z.BlendDistance / glm::max(axes, glm::vec3(1e-4f)), IM_COL32(170, 110, 230, 70), 1.0f);
            }
            ImVec2 c;
            if ((selected || heard) && ProjectToViewport(glm::vec3(M * glm::vec4(0, z.Size.y * 0.5f, 0, 1)), origin, size, c)) {
                char text[64];
                if (heard) std::snprintf(text, sizeof(text), "reverb (heard %.0f%%)", now.Weight * 100.0f);
                else std::snprintf(text, sizeof(text), "reverb %.2f", z.Wet);
                dl->AddText(ImVec2(c.x + 4.0f, c.y - 16.0f), col, text);
            }
        }
    }

    // AI perception of the selected entities: the sight cone (an arc at its range, the near circle) and, while playing,
    // a line to each target it knows (red noticed, yellow seen, grey remembered) with its awareness
    void DrawPerception(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, p] : m_Scene.Registry().view<PerceptionComponent>().each()) {
            if (m_Scene.IsEditorHidden(e) || !IsSelected(e)) continue;
            const glm::mat4 M = m_Scene.GetWorldMatrix(e);
            const glm::vec3 eye = glm::vec3(M[3]) + glm::vec3(0.0f, p.EyeHeight, 0.0f);
            glm::vec2 f(M[2].x, M[2].z);
            if (glm::length(f) < 1e-5f) f = glm::vec2(0, 1);
            f = glm::normalize(f);
            const float yaw = std::atan2(f.x, f.y);
            const ImU32 col = IM_COL32(255, 210, 90, 200), faint = IM_COL32(255, 210, 90, 90);
            auto at = [&](float a, float r) { return eye + glm::vec3(std::sin(a) * r, 0.0f, std::cos(a) * r); };
            auto line = [&](const glm::vec3& a, const glm::vec3& b, ImU32 c, float th) {
                ImVec2 pa, pb;
                if (ProjectToViewport(a, origin, size, pa) && ProjectToViewport(b, origin, size, pb)) dl->AddLine(pa, pb, c, th);
            };
            if (p.Sight) {
                const float half = glm::radians(std::min(p.SightAngle, 360.0f) * 0.5f);
                const int n = 24;
                for (int i = 0; i < n; i++) {
                    const float a0 = yaw - half + 2.0f * half * i / n, a1 = yaw - half + 2.0f * half * (i + 1) / n;
                    line(at(a0, p.SightRange), at(a1, p.SightRange), col, 1.5f);
                }
                if (p.SightAngle < 360.0f) { line(eye, at(yaw - half, p.SightRange), col, 1.5f); line(eye, at(yaw + half, p.SightRange), col, 1.5f); }
                for (int i = 0; i < 24; i++)
                    line(at(6.2831853f * i / 24, p.NearRange), at(6.2831853f * (i + 1) / 24, p.NearRange), faint, 1.0f);
            }
            for (const PerceivedTarget& k : p.Known) {
                const ImU32 c = k.Noticed ? IM_COL32(255, 70, 60, 230) : (k.Seen ? IM_COL32(255, 230, 80, 230) : IM_COL32(170, 170, 170, 180));
                line(eye, k.Position + glm::vec3(0, 1, 0), c, 2.0f);
                ImVec2 pp;
                if (ProjectToViewport(k.Position + glm::vec3(0, 1, 0), origin, size, pp)) {
                    char text[32];
                    std::snprintf(text, sizeof(text), "%.0f%%", k.Awareness * 100.0f);
                    dl->AddText(ImVec2(pp.x + 4, pp.y - 14), c, text);
                }
            }
        }
    }

    // Water: its box (cyan; the surface brighter), the waves' height as a label when selected
    void DrawWaters(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, w] : m_Scene.Registry().view<WaterComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const bool selected = IsSelected(e);
            if (!selected && !m_ShowColliders) continue;
            const WaterBox b = WaterBoxOf(m_Scene, e);
            glm::vec3 c[8];
            for (int k = 0; k < 8; k++)
                c[k] = glm::vec3(b.World * glm::vec4(k & 1 ? b.Half.x : -b.Half.x, k & 2 ? 0.0f : -b.Half.y, k & 4 ? b.Half.z : -b.Half.z, 1.0f));
            static const int edges[12][2] = { {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7} };
            for (const auto& ed : edges) {
                const bool top = (ed[0] & 2) && (ed[1] & 2);
                ImVec2 p, q;
                if (ProjectToViewport(c[ed[0]], origin, size, p) && ProjectToViewport(c[ed[1]], origin, size, q))
                    dl->AddLine(p, q, top ? IM_COL32(90, 220, 255, selected ? 255 : 150) : IM_COL32(60, 150, 230, selected ? 200 : 90), selected ? 2.0f : 1.0f);
            }
            ImVec2 t;
            if (selected && ProjectToViewport(glm::vec3(b.World[3]), origin, size, t)) {
                char text[96];
                std::snprintf(text, sizeof(text), "water %.1f m deep, waves %.2f m", w.Depth, w.WaveHeight);
                dl->AddText(ImVec2(t.x + 4.0f, t.y - 16.0f), IM_COL32(90, 220, 255, 255), text);
            }
        }
    }

    // Nav links: an arc from the entity to its end (arrows at the ends it may be crossed towards), the kind by it; red
    // while playing if an end found no nav cell
    void DrawNavLinks(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const NavGrid* nav = m_PlayState != PlayState::Edit ? &m_Session->Navigation() : nullptr;
        for (auto [e, n] : m_Scene.Registry().view<NavLinkComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const bool selected = IsSelected(e);
            const glm::mat4 M = m_Scene.GetWorldMatrix(e);
            const glm::vec3 a(M[3]), b(M * glm::vec4(n.End, 1.0f));
            bool broken = false;
            if (nav && nav->IsBaked())
                for (const NavGrid::Link& l : nav->Links())
                    if (l.Def.Entity == (uint32_t)entt::to_integral(e)) broken = l.CellA < 0 || l.CellB < 0;
            ImU32 col = !n.Enabled && n.Door ? IM_COL32(240, 160, 60, 220) : !n.Enabled ? IM_COL32(150, 150, 150, 120) : broken ? IM_COL32(255, 80, 70, 230)
                : selected ? IM_COL32(90, 230, 255, 255) : IM_COL32(60, 190, 230, 170);
            const float lift = 0.3f + 0.2f * glm::length(b - a);
            constexpr int kSteps = 16;
            ImVec2 pts[kSteps + 1];
            bool ok = true;
            for (int i = 0; i <= kSteps && ok; i++) {
                const float t = (float)i / kSteps;
                const glm::vec3 p = glm::mix(a, b, t) + glm::vec3(0.0f, 4.0f * t * (1.0f - t) * lift, 0.0f);
                ok = ProjectToViewport(p, origin, size, pts[i]);
            }
            if (!ok) continue;
            dl->AddPolyline(pts, kSteps + 1, col, 0, selected ? 2.5f : 1.5f);
            auto arrow = [&](const ImVec2& tip, const ImVec2& from) {
                ImVec2 d(tip.x - from.x, tip.y - from.y);
                const float l = std::sqrt(d.x * d.x + d.y * d.y);
                if (l < 1e-3f) return;
                d.x /= l; d.y /= l;
                const ImVec2 s(-d.y, d.x);
                dl->AddTriangleFilled(tip, ImVec2(tip.x - d.x * 10 + s.x * 5, tip.y - d.y * 10 + s.y * 5),
                    ImVec2(tip.x - d.x * 10 - s.x * 5, tip.y - d.y * 10 - s.y * 5), col);
            };
            arrow(pts[kSteps], pts[kSteps - 2]);
            if (n.Bidirectional) arrow(pts[0], pts[2]);
            dl->AddCircleFilled(pts[0], selected ? 4.0f : 3.0f, col);
            dl->AddCircle(pts[kSteps], selected ? 5.0f : 4.0f, col, 0, 1.5f);
            const ImVec2& mid = pts[kSteps / 2];
            dl->AddText(ImVec2(mid.x + 4.0f, mid.y - 16.0f), col, broken ? (n.Kind + " (no cell)").c_str() : n.Kind.c_str());
        }
    }

    void DrawReflectionProbes(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, p] : m_Scene.Registry().view<ReflectionProbeComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const bool selected = IsSelected(e);
            const ImU32 col = selected ? IM_COL32(140, 230, 255, 255) : IM_COL32(90, 170, 220, 150);
            glm::vec3 t, s; glm::quat r;
            Scene::Decompose(m_Scene.GetWorldMatrix(e), t, r, s);
            const glm::mat4 M = glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r);
            auto box = [&](const glm::vec3& half, ImU32 c, float thick) {
                glm::vec3 w[8];
                for (int k = 0; k < 8; k++)
                    w[k] = glm::vec3(M * glm::vec4(k & 1 ? half.x : -half.x, k & 2 ? half.y : -half.y, k & 4 ? half.z : -half.z, 1.0f));
                static const int edges[12][2] = { {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7} };
                for (const auto& ed : edges) {
                    ImVec2 a, b;
                    if (ProjectToViewport(w[ed[0]], origin, size, a) && ProjectToViewport(w[ed[1]], origin, size, b)) dl->AddLine(a, b, c, thick);
                }
            };
            const glm::vec3 half = glm::abs(p.Size * s) * 0.5f;
            box(half, col, selected ? 2.0f : 1.0f);
            if (selected && p.BlendDistance > 0.0f) {
                const glm::vec3 outer = half + glm::vec3(p.BlendDistance);
                box(outer, (col & 0x00FFFFFFu) | (80u << 24), 1.0f);
            }
            ImVec2 c;
            if (ProjectToViewport(t, origin, size, c)) {
                dl->AddCircleFilled(c, kProbeIconRadius, IM_COL32(40, 60, 80, 220), 20);
                dl->AddCircleFilled(ImVec2(c.x - 2.5f, c.y - 2.5f), kProbeIconRadius * 0.4f, IM_COL32(230, 245, 255, 230), 12);
                dl->AddCircle(c, kProbeIconRadius, col, 20, selected ? 2.0f : 1.2f);
            }
        }
    }

    // Light probe volumes: the box (amber), a diamond at its middle that picks it, and when selected the grid's points
    // (green once baked, grey while not) and the blend box
    void DrawLightVolumes(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, v] : m_Scene.Registry().view<LightProbeVolumeComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const bool selected = IsSelected(e);
            const ImU32 col = selected ? IM_COL32(255, 200, 90, 255) : IM_COL32(220, 170, 70, 140);
            glm::vec3 t, s; glm::quat r;
            Scene::Decompose(m_Scene.GetWorldMatrix(e), t, r, s);
            const glm::mat4 M = glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r);
            const glm::vec3 half = glm::max(glm::abs(v.Size * s) * 0.5f, glm::vec3(0.05f));
            auto box = [&](const glm::vec3& h, ImU32 c, float thick) {
                glm::vec3 w[8];
                for (int k = 0; k < 8; k++) w[k] = glm::vec3(M * glm::vec4(k & 1 ? h.x : -h.x, k & 2 ? h.y : -h.y, k & 4 ? h.z : -h.z, 1.0f));
                static const int edges[12][2] = { {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7} };
                for (const auto& ed : edges) {
                    ImVec2 a, b;
                    if (ProjectToViewport(w[ed[0]], origin, size, a) && ProjectToViewport(w[ed[1]], origin, size, b)) dl->AddLine(a, b, c, thick);
                }
            };
            box(half, col, selected ? 2.0f : 1.0f);
            if (selected) {
                if (v.BlendDistance > 0.0f) box(half + glm::vec3(v.BlendDistance), (col & 0x00FFFFFFu) | (70u << 24), 1.0f);
                uint32_t nx, ny, nz;
                LightProbeVolumes::GridFor(half * 2.0f, v.Spacing, nx, ny, nz);
                const uint32_t total = nx * ny * nz, step = std::max(1u, total / 3000);   // at most ~3000 dots
                const ImU32 dot = v.Ready ? IM_COL32(120, 230, 140, 200) : IM_COL32(170, 170, 170, 160);
                // A finished bake colours each point with its light (the mean of its six directions, tone mapped);
                // points inside geometry are red crosses
                const bool coloured = v.Ready && !v.Baking && v.Data && v.Data->Nx == nx && v.Data->Ny == ny && v.Data->Nz == nz;
                for (uint32_t i = 0; i < total; i += step) {
                    const uint32_t ix = i % nx, iy = (i / nx) % ny, iz = i / (nx * ny);
                    const glm::vec3 f((float)ix / (float)(nx - 1), (float)iy / (float)(ny - 1), (float)iz / (float)(nz - 1));
                    ImVec2 p;
                    if (!ProjectToViewport(glm::vec3(M * glm::vec4(-half + f * half * 2.0f, 1.0f)), origin, size, p)) continue;
                    if (coloured) {
                        if (!v.Data->Invalid.empty() && v.Data->Invalid[i]) {
                            dl->AddLine(ImVec2(p.x - 3, p.y - 3), ImVec2(p.x + 3, p.y + 3), IM_COL32(255, 70, 60, 230), 1.5f);
                            dl->AddLine(ImVec2(p.x - 3, p.y + 3), ImVec2(p.x + 3, p.y - 3), IM_COL32(255, 70, 60, 230), 1.5f);
                            continue;
                        }
                        glm::vec3 c(0.0f);
                        for (int d = 0; d < 6; d++) c += glm::vec3(v.Data->Values[(size_t)d * total + i]);
                        c = c / 6.0f;
                        c = c / (c + glm::vec3(1.0f));                                   // Reinhard
                        c = glm::pow(glm::clamp(c, 0.0f, 1.0f), glm::vec3(1.0f / 2.2f));
                        const ImU32 col32 = IM_COL32((int)(c.r * 255), (int)(c.g * 255), (int)(c.b * 255), 255);
                        dl->AddCircleFilled(p, 3.0f, IM_COL32(0, 0, 0, 160), 8);
                        dl->AddCircleFilled(p, 2.2f, col32, 8);
                    }
                    else dl->AddCircleFilled(p, 1.6f, (v.Baking && i >= v.Done) ? IM_COL32(170, 170, 170, 160) : dot, 6);
                }
            }
            ImVec2 c;
            if (ProjectToViewport(t, origin, size, c)) {
                const float R = kProbeIconRadius;
                const ImVec2 q[4] = { { c.x, c.y - R }, { c.x + R, c.y }, { c.x, c.y + R }, { c.x - R, c.y } };
                dl->AddConvexPolyFilled(q, 4, IM_COL32(80, 60, 30, 220));
                dl->AddPolyline(q, 4, col, ImDrawFlags_Closed, selected ? 2.0f : 1.2f);
                dl->AddCircleFilled(c, 2.5f, col, 8);
            }
        }
    }

    // Point lights are only light too: the editor draws a lightbulb icon in the light's colour at each one (the same
    // size at any distance), never rendered.
    static constexpr float kBulbRadius = 13.0f;     // pixels
    // A light's reach, in its colour: a selected point light's range sphere (its outline as seen from the camera,
    // plus the level ring), a spot light's cone out to its range (the soft edge's inner cone fainter; unselected spots
    // show a short cone, so their aim shows), and the range written beside the bulb
    void DrawLightRanges(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const glm::vec3 eye = ViewCamera().Position;
        for (auto [e, light] : m_Scene.Registry().view<PointLightComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const bool selected = IsSelected(e);
            if (!selected && !light.IsSpot() && light.Shape == LightShape::Sphere) continue;
            const glm::mat4 M = m_Scene.GetWorldMatrix(e);
            const glm::vec3 pos(M[3]);
            const float reach = light.Range > 0.0f ? light.Range : AutoPointLightRange(light.Color * light.Intensity);
            if (reach <= 0.0f) continue;
            const glm::vec3 lc = glm::clamp(light.Color, 0.0f, 1.0f);
            auto colour = [&](int alpha) {
                return IM_COL32((int)(110 + 145 * lc.r), (int)(110 + 145 * lc.g), (int)(110 + 145 * lc.b), alpha);
            };
            const ImU32 col = colour(selected ? 220 : 110), faint = colour(selected ? 90 : 50);
            const float thick = selected ? 1.6f : 1.2f;
            auto line = [&](const glm::vec3& a, const glm::vec3& b, ImU32 c, float t) {
                ImVec2 pa, pb;
                if (ProjectToViewport(a, origin, size, pa) && ProjectToViewport(b, origin, size, pb)) dl->AddLine(pa, pb, c, t);
            };
            auto circle = [&](const glm::vec3& centre, const glm::vec3& u, const glm::vec3& v, float r, ImU32 c, float t) {
                constexpr int n = 64;
                for (int i = 0; i < n; i++) {
                    const float a0 = 6.2831853f * i / n, a1 = 6.2831853f * (i + 1) / n;
                    line(centre + (u * std::cos(a0) + v * std::sin(a0)) * r, centre + (u * std::cos(a1) + v * std::sin(a1)) * r, c, t);
                }
            };
            auto basis = [](const glm::vec3& w, glm::vec3& u, glm::vec3& v) {
                u = glm::normalize(glm::cross(w, std::abs(w.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
                v = glm::cross(w, u);
            };
            if (light.Shape != LightShape::Sphere) {
                // An area light: the bar, or the panel with a short tick the way it shines (local -Z); scaled with the entity
                const glm::vec3 x = glm::vec3(M[0]) * light.Size.x * 0.5f;
                if (light.Shape == LightShape::Tube) line(pos - x, pos + x, col, thick + 1.5f);
                else {
                    const glm::vec3 y = glm::vec3(M[1]) * light.Size.y * 0.5f;
                    line(pos - x - y, pos + x - y, col, thick); line(pos + x - y, pos + x + y, col, thick);
                    line(pos + x + y, pos - x + y, col, thick); line(pos - x + y, pos - x - y, col, thick);
                    const glm::vec3 fwd = -glm::vec3(M[2]);
                    if (glm::length(fwd) > 1e-6f) line(pos, pos + glm::normalize(fwd) * 0.3f, faint, thick);
                }
                if (!selected) continue;
            }
            if (light.IsSpot()) {
                glm::vec3 dir = -glm::vec3(M[2]);
                if (glm::length(dir) < 1e-6f) continue;
                dir = glm::normalize(dir);
                glm::vec3 u, v;
                basis(dir, u, v);
                const float len = selected ? reach : std::min(reach, 1.5f);
                auto cone = [&](float half, ImU32 c, float t, bool spokes) {
                    const float h = len * std::cos(half), r = len * std::sin(half);
                    if (half < 1.5697963f) circle(pos + dir * h, u, v, r, c, t);   // the rim (none for a flat 180 degree cone)
                    if (spokes)
                        for (int k = 0; k < 4; k++) {
                            const float a = 1.5707963f * k;
                            line(pos, pos + dir * h + (u * std::cos(a) + v * std::sin(a)) * r, c, t);
                        }
                };
                const float half = glm::radians(light.SpotAngle * 0.5f);
                cone(half, col, thick, true);
                if (selected) {
                    if (light.SpotBlend > 0.0f && light.SpotBlend < 1.0f) cone(half * (1.0f - light.SpotBlend), faint, 1.0f, false);
                    // the cap: where the range ends, an arc across the cone in two planes
                    for (const glm::vec3& side : { u, v }) {
                        constexpr int n = 16;
                        for (int i = 0; i < n; i++) {
                            const float a0 = -half + 2.0f * half * i / n, a1 = -half + 2.0f * half * (i + 1) / n;
                            line(pos + (dir * std::cos(a0) + side * std::sin(a0)) * len, pos + (dir * std::cos(a1) + side * std::sin(a1)) * len, faint, 1.0f);
                        }
                    }
                }
            }
            else {
                // The sphere's outline from the camera: a circle nearer by r^2 / d, of radius r sqrt(1 - r^2 / d^2)
                const glm::vec3 toEye = eye - pos;
                const float d = glm::length(toEye);
                if (d > reach * 1.001f) {
                    const glm::vec3 w = toEye / d;
                    glm::vec3 u, v;
                    basis(w, u, v);
                    circle(pos + w * (reach * reach / d), u, v, reach * std::sqrt(1.0f - reach * reach / (d * d)), col, thick);
                }
                circle(pos, glm::vec3(1, 0, 0), glm::vec3(0, 0, 1), reach, faint, 1.0f);   // level ring
            }
            if (selected) {
                ImVec2 c;
                if (ProjectToViewport(pos, origin, size, c)) {
                    char text[48];
                    std::snprintf(text, sizeof text, light.Range > 0.0f ? "%.1f m" : "auto %.0f m", reach);
                    dl->AddText(ImVec2(c.x + kBulbRadius + 4.0f, c.y - kBulbRadius), col, text);
                }
            }
        }
    }

    // Drag handles on the active light (one selected, Edit or Play, light gizmos shown): a dot on its reach (a point
    // light: on the sphere, to the right as seen; a spot: the cone's tip) sets Range, and a spot's dot on its rim sets
    // the cone angle. Returns true while the pointer is over a handle or one is held (the click is the handle's, not a
    // selection). Undo sees the change on release like any other edit.
    enum class LightDrag { None, Range, Cone };
    LightDrag m_LightDrag = LightDrag::None;
    bool LightHandles(const ImVec2& origin, const ImVec2& size, bool hovered) {
        using namespace Engine;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) m_LightDrag = LightDrag::None;
        if (m_Selected == entt::null || !m_Scene.Registry().valid(m_Selected) || m_Selection.size() != 1 ||
            !m_Scene.Registry().all_of<PointLightComponent>(m_Selected) || m_Scene.IsEditorHidden(m_Selected)) {
            m_LightDrag = LightDrag::None;
            return false;
        }
        PointLightComponent& light = m_Scene.Registry().get<PointLightComponent>(m_Selected);
        const glm::mat4 M = m_Scene.GetWorldMatrix(m_Selected);
        const glm::vec3 pos(M[3]);
        const Camera& cam = ViewCamera();
        const glm::mat4 invView = glm::inverse(cam.GetView());
        const glm::vec3 camRight = glm::normalize(glm::vec3(invView[0]));
        const float reach = light.Range > 0.0f ? light.Range : AutoPointLightRange(light.Color * light.Intensity);
        glm::vec3 dir = -glm::vec3(M[2]);
        dir = glm::length(dir) > 1e-6f ? glm::normalize(dir) : glm::vec3(0, 0, -1);
        // The range handle moves along `axis` from the light; the cone handle lies in the plane of dir and `side`
        const glm::vec3 axis = light.IsSpot() ? dir : camRight;
        glm::vec3 side = camRight - dir * glm::dot(camRight, dir);
        side = glm::length(side) > 1e-4f ? glm::normalize(side) : glm::normalize(glm::cross(dir, glm::vec3(0, 1, 0)));
        const float half = glm::radians(light.SpotAngle * 0.5f);
        const glm::vec3 rangePoint = pos + axis * reach;
        const glm::vec3 conePoint = pos + (dir * std::cos(half) + side * std::sin(half)) * reach;

        // The pointer's ray through the view
        const ImVec2 mouse = ImGui::GetMousePos();
        const glm::vec2 ndc((mouse.x - origin.x) / size.x * 2.0f - 1.0f, 1.0f - (mouse.y - origin.y) / size.y * 2.0f);
        const glm::mat4 invVP = glm::inverse(cam.GetViewProjection());
        glm::vec4 a = invVP * glm::vec4(ndc, -1.0f, 1.0f), b = invVP * glm::vec4(ndc, 1.0f, 1.0f);
        const glm::vec3 rayO = glm::vec3(a) / a.w, rayD = glm::normalize(glm::vec3(b) / b.w - rayO);

        if (m_LightDrag == LightDrag::Range) {
            // The ray's closest point to the axis line, measured along the axis
            const glm::vec3 w = rayO - pos;
            const float dd = glm::dot(axis, rayD), den = 1.0f - dd * dd;
            if (den > 1e-5f) {
                const float t = (glm::dot(axis, w) - dd * glm::dot(rayD, w)) / den;
                light.Range = std::clamp(t, 0.1f, 200.0f);
            }
            m_MaybeChanged = true;
        }
        else if (m_LightDrag == LightDrag::Cone) {
            // Where the ray meets the plane of dir and side: its angle from dir
            const glm::vec3 n = glm::normalize(glm::cross(dir, side));
            const float dn = glm::dot(rayD, n);
            if (std::abs(dn) > 1e-4f) {
                const glm::vec3 q = rayO + rayD * (glm::dot(pos - rayO, n) / dn) - pos;
                const float ang = std::atan2(std::abs(glm::dot(q, side)), glm::dot(q, dir));
                light.SpotAngle = std::clamp(glm::degrees(ang) * 2.0f, 1.0f, 179.0f);
            }
            m_MaybeChanged = true;
        }

        ImDrawList* dl = ImGui::GetWindowDrawList();
        auto handle = [&](const glm::vec3& p, LightDrag kind, const char* tip) {
            ImVec2 s;
            if (!ProjectToViewport(p, origin, size, s)) return false;
            const float d = std::hypot(mouse.x - s.x, mouse.y - s.y);
            const bool over = hovered && d < 9.0f && m_LightDrag == LightDrag::None;
            const bool active = m_LightDrag == kind;
            dl->AddCircleFilled(s, active || over ? 7.0f : 5.5f, active || over ? IM_COL32(255, 220, 90, 255) : IM_COL32(255, 255, 255, 230));
            dl->AddCircle(s, active || over ? 7.0f : 5.5f, IM_COL32(20, 20, 25, 230), 0, 1.5f);
            if (over) {
                ImGui::SetTooltip("%s", tip);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) m_LightDrag = kind;
            }
            return over;
        };
        bool over = handle(rangePoint, LightDrag::Range, light.IsSpot() ? "Drag: range" : "Drag: range (sets it; 0 in the Inspector = automatic)");
        if (light.IsSpot()) over = handle(conePoint, LightDrag::Cone, "Drag: cone angle") || over;
        return over || m_LightDrag != LightDrag::None;
    }

    // Splines: the curve of every spline (selected: bright, with its points; others faint, with Colliders shown or a
    // road / river on them hidden), and on the one selected spline: drag a point (in the level plane at its height;
    // Shift: up and down), right-click a point to delete it (two stay), and while Add points is on (Inspector) a click
    // on the scene adds one there (between the two points it falls between, else at the nearer end). Returns true
    // while it has the pointer (no selection, no gizmo).
    int m_SplineDrag = -1;
    float m_SplineDragY = 0.0f;
    bool m_SplineAdd = false;
    entt::entity m_SplineAddFor = entt::null;
    void DrawSplines(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, sc] : m_Scene.Registry().view<SplineComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            const bool selected = IsSelected(e);
            if (!selected && !m_ShowColliders && m_Scene.Registry().all_of<RoadComponent>(e)) continue;
            const SplineCurve c = SplineWorldCurve(m_Scene, e);
            const ImU32 col = selected ? IM_COL32(255, 170, 60, 255) : IM_COL32(255, 170, 60, 110);
            ImVec2 prev;
            bool hasPrev = false;
            const size_t stride = std::max<size_t>(1, c.Samples.size() / 400);
            for (size_t i = 0; i < c.Samples.size(); i += stride) {
                ImVec2 p;
                const bool ok = ProjectToViewport(c.Samples[i].Position, origin, size, p);
                if (ok && hasPrev) dl->AddLine(prev, p, col, selected ? 2.0f : 1.0f);
                prev = p; hasPrev = ok;
                if (i + stride >= c.Samples.size() && i + 1 < c.Samples.size()) i = c.Samples.size() - 1 - stride;   // end on the last
            }
            if (const auto* road = m_Scene.Registry().try_get<RoadComponent>(e); road && selected) {
                // the road's edges, faintly
                for (int side = -1; side <= 1; side += 2) {
                    hasPrev = false;
                    for (size_t i = 0; i < c.Samples.size(); i += stride * 2) {
                        const glm::vec3 w = c.Samples[i].Position + SplineRight(c.Samples[i].Tangent) * (side * road->Width * 0.5f);
                        ImVec2 p;
                        const bool ok = ProjectToViewport(w, origin, size, p);
                        if (ok && hasPrev) dl->AddLine(prev, p, IM_COL32(255, 170, 60, 90), 1.0f);
                        prev = p; hasPrev = ok;
                    }
                }
            }
        }
    }
    bool SplineHandles(const ImVec2& origin, const ImVec2& size, bool hovered) {
        using namespace Engine;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) m_SplineDrag = -1;
        if (m_Selected == entt::null || !m_Scene.Registry().valid(m_Selected) || m_Selection.size() != 1 ||
            !m_Scene.Registry().all_of<SplineComponent>(m_Selected) || m_Scene.IsEditorHidden(m_Selected)) {
            m_SplineDrag = -1;
            m_SplineAdd = false;
            return false;
        }
        if (m_SplineAddFor != m_Selected) { m_SplineAdd = false; m_SplineAddFor = m_Selected; }
        SplineComponent& sc = m_Scene.Registry().get<SplineComponent>(m_Selected);
        const glm::mat4 M = m_Scene.GetWorldMatrix(m_Selected), inv = glm::inverse(M);
        if (m_SplineDrag >= (int)sc.Points.size()) m_SplineDrag = -1;
        const Camera& cam = ViewCamera();
        const ImVec2 mouse = ImGui::GetMousePos();
        const glm::vec2 ndc((mouse.x - origin.x) / size.x * 2.0f - 1.0f, 1.0f - (mouse.y - origin.y) / size.y * 2.0f);
        const glm::mat4 invVP = glm::inverse(cam.GetViewProjection());
        const glm::vec4 a = invVP * glm::vec4(ndc, -1.0f, 1.0f), b = invVP * glm::vec4(ndc, 1.0f, 1.0f);
        const glm::vec3 rayO = glm::vec3(a) / a.w, rayD = glm::normalize(glm::vec3(b) / b.w - rayO);

        if (m_SplineDrag >= 0) {
            glm::vec3 w = glm::vec3(M * glm::vec4(sc.Points[m_SplineDrag], 1.0f));
            if (ImGui::GetIO().KeyShift) {
                // the ray's closest point to the vertical line through the point
                const glm::vec3 up(0.0f, 1.0f, 0.0f), d = rayO - w;
                const float dd = glm::dot(up, rayD), den = 1.0f - dd * dd;
                if (den > 1e-5f) { w.y += (glm::dot(up, d) - dd * glm::dot(rayD, d)) / den; m_SplineDragY = w.y; }
            }
            else if (std::abs(rayD.y) > 1e-4f) {
                const float t = (m_SplineDragY - rayO.y) / rayD.y;
                if (t > 0.0f) w = rayO + rayD * t;
            }
            sc.Points[m_SplineDrag] = glm::vec3(inv * glm::vec4(w, 1.0f));
            m_MaybeChanged = true;
        }

        ImDrawList* dl = ImGui::GetWindowDrawList();
        bool over = false;
        int removeAt = -1;
        for (int i = 0; i < (int)sc.Points.size(); i++) {
            const glm::vec3 w = glm::vec3(M * glm::vec4(sc.Points[i], 1.0f));
            ImVec2 s;
            if (!ProjectToViewport(w, origin, size, s)) continue;
            const float d = std::hypot(mouse.x - s.x, mouse.y - s.y);
            const bool here = hovered && d < 9.0f && m_SplineDrag < 0 && !over;
            const bool active = m_SplineDrag == i;
            const float r = active || here ? 7.0f : 5.5f;
            dl->AddCircleFilled(s, r, active || here ? IM_COL32(255, 220, 90, 255) : (i == 0 ? IM_COL32(120, 255, 140, 240) : IM_COL32(255, 255, 255, 230)));
            dl->AddCircle(s, r, IM_COL32(20, 20, 25, 230), 0, 1.5f);
            char num[8];
            std::snprintf(num, sizeof(num), "%d", i + 1);
            dl->AddText(ImVec2(s.x + 8.0f, s.y - 8.0f), IM_COL32(255, 230, 180, 220), num);
            if (here) {
                over = true;
                ImGui::SetTooltip("Point %d: drag to move (Shift: up / down), right-click to delete", i + 1);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { m_SplineDrag = i; m_SplineDragY = w.y; }
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && sc.Points.size() > 2) removeAt = i;
            }
        }
        if (removeAt >= 0) { sc.Points.erase(sc.Points.begin() + removeAt); m_MaybeChanged = true; }
        if (m_SplineAdd && hovered && !over && m_SplineDrag < 0) {
            over = true;
            ImGui::SetTooltip("Click: add a point here (Add points is on)");
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                const glm::vec3 p = PointUnderMouse(origin, size);
                const SplineCurve c = SplineWorldCurve(m_Scene, m_Selected);
                size_t at = sc.Points.size();
                SplineHit h;
                if (sc.Points.size() >= 2 && SplineClosest(c, p, h, true)) {
                    // the curve's distance at each point: insert after the last one before the hit, if the hit is
                    // close to the curve and not past an end
                    std::vector<float> dist;
                    for (const glm::vec3& q : sc.Points) {
                        SplineHit hq;
                        SplineClosest(c, glm::vec3(M * glm::vec4(q, 1.0f)), hq);
                        dist.push_back(hq.Distance);
                    }
                    const float nearCurve = 3.0f + (m_Scene.Registry().all_of<RoadComponent>(m_Selected) ? m_Scene.Registry().get<RoadComponent>(m_Selected).Width * 0.5f : 0.0f);
                    if (h.Gap < nearCurve && h.Distance > dist.front() + 0.01f && h.Distance < (sc.Closed ? c.Length : dist.back()) - 0.01f) {
                        at = 1;
                        while (at < dist.size() && dist[at] <= h.Distance) at++;
                    }
                    else if (!sc.Closed) {
                        const glm::vec3 first = glm::vec3(M * glm::vec4(sc.Points.front(), 1.0f)), last = glm::vec3(M * glm::vec4(sc.Points.back(), 1.0f));
                        if (glm::length(p - first) < glm::length(p - last)) at = 0;
                    }
                }
                sc.Points.insert(sc.Points.begin() + at, glm::vec3(inv * glm::vec4(p, 1.0f)));
                m_MaybeChanged = true;
            }
        }
        if (m_SplineAdd && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) m_SplineAdd = false;
        return over || m_SplineDrag >= 0;
    }

    void DrawPointLightGizmos(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        DrawLightRanges(origin, size);
        for (auto [e, light] : m_Scene.Registry().view<PointLightComponent>().each()) {
            if (m_Scene.IsEditorHidden(e)) continue;
            ImVec2 c;
            if (!ProjectToViewport(glm::vec3(m_Scene.GetWorldMatrix(e)[3]), origin, size, c)) continue;
            const bool selected = IsSelected(e);
            const float r = kBulbRadius * (selected ? 1.15f : 1.0f);
            const glm::vec3 lc = glm::clamp(light.Color, 0.0f, 1.0f);
            const ImU32 glassCol = IM_COL32((int)(90 + 165 * lc.r), (int)(90 + 165 * lc.g), (int)(90 + 165 * lc.b), 235);
            const ImU32 edge = selected ? IM_COL32(255, 255, 255, 255) : IM_COL32(25, 25, 30, 220);
            const float th = selected ? 2.2f : 1.4f;
            const ImVec2 glass(c.x, c.y - r * 0.35f);
            // a soft glow, the glass, the filament
            dl->AddCircleFilled(glass, r * 1.6f, (glassCol & 0x00FFFFFFu) | (40u << 24));
            dl->AddCircleFilled(glass, r, glassCol);
            dl->AddCircle(glass, r, edge, 0, th);
            const ImU32 wire = IM_COL32(120, 80, 20, 230);
            dl->AddLine(ImVec2(glass.x - r * 0.35f, glass.y + r * 0.55f), ImVec2(glass.x - r * 0.35f, glass.y), wire, 1.2f);
            dl->AddLine(ImVec2(glass.x + r * 0.35f, glass.y + r * 0.55f), ImVec2(glass.x + r * 0.35f, glass.y), wire, 1.2f);
            dl->AddBezierQuadratic(ImVec2(glass.x - r * 0.35f, glass.y), ImVec2(glass.x, glass.y - r * 0.6f), ImVec2(glass.x + r * 0.35f, glass.y), wire, 1.2f);
            // the screw base: a grey collar with threads and a dark tip
            const float bw = r * 0.55f, top = glass.y + r * 0.82f, bottom = top + r * 0.62f;
            dl->AddRectFilled(ImVec2(c.x - bw, top), ImVec2(c.x + bw, bottom), IM_COL32(165, 168, 178, 255), 2.0f);
            dl->AddRect(ImVec2(c.x - bw, top), ImVec2(c.x + bw, bottom), edge, 2.0f, 0, selected ? 1.6f : 1.0f);
            for (int i = 1; i < 3; i++) {
                const float y = top + (bottom - top) * i / 3.0f;
                dl->AddLine(ImVec2(c.x - bw, y), ImVec2(c.x + bw, y), IM_COL32(90, 92, 100, 255), 1.0f);
            }
            dl->AddRectFilled(ImVec2(c.x - bw * 0.45f, bottom), ImVec2(c.x + bw * 0.45f, bottom + r * 0.22f), IM_COL32(40, 40, 46, 255), 1.5f);
        }
    }

    // The baked navigation grid (Play only: it is baked from physics bodies): a square per walkable
    // cell (green on the lowest layer of its column, blue above it, e.g. on a bridge; red = blocked)
    // and a faint line for each orthogonal link, so walls between cells show as gaps.
    void DrawNavGrid(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        const NavGrid& nav = m_Session->Navigation();
        if (!nav.IsBaked()) return;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const glm::mat4 vp = ViewCamera().GetViewProjection();
        auto project = [&](const glm::vec3& w, ImVec2& out) {
            glm::vec4 c = vp * glm::vec4(w, 1.0f);
            if (c.w <= 0.01f) return false;
            out = ImVec2(origin.x + (c.x / c.w * 0.5f + 0.5f) * size.x,
                origin.y + (1.0f - (c.y / c.w * 0.5f + 0.5f)) * size.y);
            return true;
        };
        const float h = nav.Settings().CellSize * 0.42f;
        const glm::vec3 lift(0.0f, 0.03f, 0.0f);
        const bool links = nav.CellCount() <= 20000;
        for (int i = 0; i < nav.CellCount(); i++) {
            const glm::vec3 p = nav.CellPosition(i) + lift;
            ImVec2 q[4];
            const glm::vec3 k[4] = { p + glm::vec3(-h, 0, -h), p + glm::vec3(h, 0, -h), p + glm::vec3(h, 0, h), p + glm::vec3(-h, 0, h) };
            bool ok = true;
            for (int c = 0; c < 4 && ok; c++) ok = project(k[c], q[c]);
            if (!ok) continue;
            const ImU32 col = nav.IsBlocked(i) ? IM_COL32(255, 70, 60, 90)
                : nav.CellLayer(i) > 0 ? IM_COL32(80, 160, 255, 70) : IM_COL32(80, 230, 120, 55);
            dl->AddQuadFilled(q[0], q[1], q[2], q[3], col);
            if (!links) continue;
            for (int d : { 0, 2 }) {                  // +X and +Z: every link drawn once
                const int n = nav.Neighbor(i, d);
                ImVec2 a, b;
                if (n >= 0 && project(p, a) && project(nav.CellPosition(n) + lift, b))
                    dl->AddLine(a, b, IM_COL32(220, 255, 230, 60), 1.0f);
            }
        }
        for (const NavGrid::Link& l : nav.Links()) {      // nav links: the two cells they join
            ImVec2 a, b;
            if (l.CellA >= 0 && l.CellB >= 0 && project(nav.CellPosition(l.CellA) + lift, a) && project(nav.CellPosition(l.CellB) + lift, b)) {
                dl->AddLine(a, b, IM_COL32(90, 230, 255, 200), 2.0f);
                dl->AddCircleFilled(a, 3.0f, IM_COL32(90, 230, 255, 220));
                dl->AddCircleFilled(b, 3.0f, IM_COL32(90, 230, 255, 220));
            }
        }
    }

    // The baked navigation mesh (Play only, like the grid): its polygons' surface in teal, walls and ledges (outer edges)
    // brighter, nav links as arcs (cyan when both ends found the mesh, red when not, orange while a door is closed).
    // The geometry is copied out again only when the mesh changes (NavMesh::BakeCount).
    void DrawNavMesh(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        const NavMesh& mesh = m_Session->NavigationMesh();
        if (!mesh.IsBaked()) return;
        if (m_NavMeshDrawn != mesh.BakeCount()) {
            m_NavMeshDrawn = mesh.BakeCount();
            mesh.DebugGeometry(m_NavMeshTris, m_NavMeshEdges);
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const glm::mat4 vp = ViewCamera().GetViewProjection();
        auto project = [&](const glm::vec3& w, ImVec2& out) {
            glm::vec4 c = vp * glm::vec4(w, 1.0f);
            if (c.w <= 0.01f) return false;
            out = ImVec2(origin.x + (c.x / c.w * 0.5f + 0.5f) * size.x,
                origin.y + (1.0f - (c.y / c.w * 0.5f + 0.5f)) * size.y);
            return true;
        };
        const glm::vec3 lift(0.0f, 0.04f, 0.0f);
        if (m_NavMeshTris.size() <= 3 * 300000)
            for (size_t i = 0; i + 2 < m_NavMeshTris.size(); i += 3) {
                ImVec2 a, b, c;
                if (project(m_NavMeshTris[i] + lift, a) && project(m_NavMeshTris[i + 1] + lift, b) && project(m_NavMeshTris[i + 2] + lift, c))
                    dl->AddTriangleFilled(a, b, c, IM_COL32(60, 200, 210, 60));
            }
        for (size_t i = 0; i + 1 < m_NavMeshEdges.size(); i += 2) {
            ImVec2 a, b;
            if (project(m_NavMeshEdges[i] + lift, a) && project(m_NavMeshEdges[i + 1] + lift, b))
                dl->AddLine(a, b, IM_COL32(120, 240, 250, 170), 1.5f);
        }
        const auto& links = mesh.Links();
        for (size_t k = 0; k < links.size(); k++) {
            const NavLinkDef& l = links[k];
            const ImU32 col = !mesh.LinkConnected((int)k) ? IM_COL32(255, 80, 70, 200)
                : !l.Open ? IM_COL32(255, 160, 60, 220) : IM_COL32(90, 230, 255, 220);
            ImVec2 prev;
            bool hasPrev = false;
            const float arc = 0.25f * glm::length(l.B - l.A);
            for (int s = 0; s <= 12; s++) {
                const float t = s / 12.0f;
                ImVec2 p;
                if (!project(glm::mix(l.A, l.B, t) + glm::vec3(0.0f, 4.0f * t * (1.0f - t) * arc, 0.0f), p)) { hasPrev = false; continue; }
                if (hasPrev) dl->AddLine(prev, p, col, 2.0f);
                prev = p;
                hasPrev = true;
            }
            ImVec2 a, b;
            if (project(l.A, a)) dl->AddCircleFilled(a, 3.5f, col);
            if (project(l.B, b)) dl->AddCircleFilled(b, 3.5f, col);
        }
    }

    // Collision geometry for the overlay, fetched once per geometry (the copy was made every frame before)
    struct CollisionWire {
        std::weak_ptr<Engine::Renderable> Source;
        std::vector<glm::vec3> Positions;
        std::vector<uint32_t> Indices;
    };
    const CollisionWire& WireFor(const std::shared_ptr<Engine::Renderable>& geometry) {
        CollisionWire& w = m_CollisionWires[geometry.get()];
        if (w.Source.lock() != geometry) {           // new, or the address was reused by another geometry
            w.Source = geometry;
            w.Positions.clear(); w.Indices.clear();
            geometry->GetCollisionGeometry(w.Positions, w.Indices);
        }
        return w;
    }

    // True for the selected entity and everything under it (a body's child colliders)
    bool IsSelectedOrInside(entt::entity e) {
        int guard = 0;
        for (entt::entity p = e; p != entt::null && guard++ < 256; p = m_Scene.GetParent(p))
            if (p == m_Selected) return true;
        return false;
    }

    // Joints: the anchor (a yellow dot), a hinge's or slider's axis (a slider's travel between its limits, brighter),
    // a rope to its other end, and a faint line to the connected body. Selected joints always, all with View > Colliders.
    // During Play the anchor follows the body (it moves with it).
    void DrawJoints(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, jc] : m_Scene.Registry().view<JointComponent>().each()) {
            const bool selected = IsSelected(e);
            if ((!selected && !m_ShowColliders) || m_Scene.IsEditorHidden(e)) continue;
            const glm::mat4 world = m_Scene.GetWorldMatrix(e);
            glm::vec3 t, s; glm::quat r;
            Scene::Decompose(world, t, r, s);
            const glm::vec3 anchor = glm::vec3(world * glm::vec4(jc.Anchor, 1.0f));
            const glm::vec3 axis = glm::normalize(r * (glm::length(jc.Axis) > 1e-6f ? glm::normalize(jc.Axis) : glm::vec3(0, 1, 0)));
            const ImU32 col = jc.Broken ? IM_COL32(255, 110, 70, 200) : selected ? IM_COL32(255, 220, 60, 255) : IM_COL32(230, 200, 70, 150);
            const ImU32 faint = (col & 0x00FFFFFFu) | (90u << 24);
            auto line = [&](const glm::vec3& a, const glm::vec3& b, ImU32 c, float w) {
                ImVec2 pa, pb;
                if (ProjectToViewport(a, origin, size, pa) && ProjectToViewport(b, origin, size, pb)) dl->AddLine(pa, pb, c, w);
            };
            glm::vec3 otherPos = anchor;
            entt::entity other = jc.ConnectedID ? m_Scene.FindByID(jc.ConnectedID) : entt::null;
            if (other != entt::null) otherPos = glm::vec3(m_Scene.GetWorldMatrix(other)[3]);
            if (jc.Type == JointType::Hinge) {
                line(anchor - axis * 0.5f, anchor + axis * 0.5f, col, selected ? 2.5f : 1.5f);
            }
            else if (jc.Type == JointType::Slider) {
                line(anchor - axis * 0.3f, anchor + axis * 0.3f, faint, 1.0f);
                if (jc.Limits) line(anchor + axis * std::min(jc.LimitMin, jc.LimitMax), anchor + axis * std::max(jc.LimitMin, jc.LimitMax), col, selected ? 3.0f : 2.0f);
                else line(anchor - axis * 1.0f, anchor + axis * 1.0f, col, selected ? 2.0f : 1.0f);
            }
            else if (jc.Type == JointType::Distance) {
                const glm::vec3 end = other != entt::null ? glm::vec3(m_Scene.GetWorldMatrix(other) * glm::vec4(jc.ConnectedAnchor, 1.0f)) : jc.ConnectedAnchor;
                line(anchor, end, col, selected ? 2.0f : 1.2f);
                otherPos = end;
            }
            if (other != entt::null && jc.Type != JointType::Distance) line(anchor, otherPos, faint, 1.0f);
            ImVec2 pa;
            if (ProjectToViewport(anchor, origin, size, pa)) {
                dl->AddCircleFilled(pa, selected ? 5.0f : 3.5f, col, 12);
                if (jc.Type == JointType::Fixed) dl->AddRect(ImVec2(pa.x - 6, pa.y - 6), ImVec2(pa.x + 6, pa.y + 6), col);
            }
        }
        DrawVehicles(origin, size);
    }

    // Vehicles: each wheel as a circle at the middle of its suspension travel (in Edit mode) with its travel as a line;
    // steer wheels cyan, the rest orange. Selected vehicles always, all with View > Colliders.
    void DrawVehicles(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (auto [e, vc] : m_Scene.Registry().view<VehicleComponent>().each()) {
            const bool selected = IsSelected(e);
            if ((!selected && !m_ShowColliders) || m_Scene.IsEditorHidden(e)) continue;
            glm::vec3 t, s; glm::quat r;
            Scene::Decompose(m_Scene.GetWorldMatrix(e), t, r, s);
            const glm::vec3 right = r * glm::vec3(1, 0, 0), up = r * glm::vec3(0, 1, 0), fwd = r * glm::vec3(0, 0, 1);
            for (const VehicleWheel& w : vc.Wheels) {
                const ImU32 col = w.Steer ? IM_COL32(90, 220, 255, selected ? 255 : 150) : IM_COL32(255, 170, 60, selected ? 255 : 150);
                const glm::vec3 top = t + r * w.Position;
                const glm::vec3 centre = top - up * (0.5f * (w.SuspensionMin + w.SuspensionMax));
                ImVec2 pa, pb;
                if (ProjectToViewport(top - up * w.SuspensionMin, origin, size, pa) && ProjectToViewport(top - up * w.SuspensionMax, origin, size, pb))
                    dl->AddLine(pa, pb, (col & 0x00FFFFFFu) | (120u << 24), 1.0f);
                for (float side : { -0.5f, 0.5f }) {          // both faces of the tyre
                    ImVec2 prev;
                    bool havePrev = false;
                    for (int k = 0; k <= 24; k++) {
                        const float a = k / 24.0f * 6.2831853f;
                        const glm::vec3 p = centre + right * (side * w.Width) + (up * std::cos(a) + fwd * std::sin(a)) * w.Radius;
                        ImVec2 q;
                        const bool ok = ProjectToViewport(p, origin, size, q);
                        if (ok && havePrev) dl->AddLine(prev, q, col, selected ? 1.8f : 1.0f);
                        prev = q;
                        havePrev = ok;
                    }
                }
            }
        }
    }

    // Ragdolls: each part's body (capsule, box or sphere) where the current pose puts it, and a dot at each joint. Selected
    // ragdolls always, all with View > Colliders. While simulated the bones follow the bodies, so this shows the bodies.
    void DrawRagdolls(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        static std::vector<RagdollBodyDesc> bodies;
        static std::vector<Model::NodePose> pose;
        static std::vector<glm::mat4> rest;
        for (auto [e, rc, mr] : m_Scene.Registry().view<RagdollComponent, MeshRendererComponent>().each()) {
            const bool selected = IsSelected(e);
            if ((!selected && !m_ShowColliders) || m_Scene.IsEditorHidden(e)) continue;
            const Model* model = dynamic_cast<const Model*>(mr.Geometry.get());
            if (!model || !model->IsSkinned()) continue;
            const auto* an = m_Scene.Registry().try_get<AnimatorComponent>(e);
            const std::vector<glm::mat4>* globals = an && (int)an->Globals.size() >= model->NodeCount() ? &an->Globals : nullptr;
            if (!globals) {
                model->SamplePose(-1, 0.0f, pose);
                model->PoseToGlobals(pose, rest);
                globals = &rest;
            }
            const glm::mat4 world = m_Scene.GetWorldMatrix(e);
            glm::vec3 t, s; glm::quat r;
            Scene::Decompose(world, t, r, s);
            RagdollBodies(*model, *globals, world * mr.LocalOffset, std::max({ std::abs(s.x), std::abs(s.y), std::abs(s.z) }), rc, bodies);

            const bool live = m_PlayState != PlayState::Edit && m_Session->Physics().RagdollSimulated(e);
            const ImU32 col = live ? IM_COL32(255, 120, 60, selected ? 255 : 170) : selected ? IM_COL32(255, 170, 70, 255) : IM_COL32(230, 150, 70, 140);
            const float w = selected ? 1.5f : 1.0f;
            auto line = [&](const glm::vec3& a, const glm::vec3& b) {
                ImVec2 pa, pb;
                if (ProjectToViewport(a, origin, size, pa) && ProjectToViewport(b, origin, size, pb)) dl->AddLine(pa, pb, col, w);
            };
            auto arc = [&](const glm::vec3& c, const glm::vec3& u, const glm::vec3& v, float rad, float a0, float a1) {
                const int n = 12;
                glm::vec3 prev = c + (u * std::cos(a0) + v * std::sin(a0)) * rad;
                for (int k = 1; k <= n; k++) {
                    const float a = a0 + (a1 - a0) * k / n;
                    const glm::vec3 p = c + (u * std::cos(a) + v * std::sin(a)) * rad;
                    line(prev, p);
                    prev = p;
                }
            };
            for (const auto& b : bodies) {
                const glm::vec3 x = b.Rotation * glm::vec3(1, 0, 0), y = b.Rotation * glm::vec3(0, 1, 0), z = b.Rotation * glm::vec3(0, 0, 1);
                const float rad = b.Radius;
                if (b.Shape == RagdollShape::Box) {
                    const float h = std::max(b.HalfLength, 0.01f);
                    for (int i = 0; i < 4; i++) {
                        const float sx = (i & 1) ? rad : -rad, sz = (i & 2) ? rad : -rad;
                        line(b.Center + x * sx - y * h + z * sz, b.Center + x * sx + y * h + z * sz);
                    }
                    for (float sy : { -h, h }) {
                        const glm::vec3 c = b.Center + y * sy;
                        line(c + (x + z) * rad, c + (x - z) * rad); line(c + (x - z) * rad, c - (x + z) * rad);
                        line(c - (x + z) * rad, c + (z - x) * rad); line(c + (z - x) * rad, c + (x + z) * rad);
                    }
                }
                else if (b.Shape == RagdollShape::Capsule && b.HalfLength - rad > 1e-3f) {
                    const float h = b.HalfLength - rad;
                    const glm::vec3 lo = b.Center - y * h, hi = b.Center + y * h;
                    arc(lo, x, z, rad, 0.0f, 6.2831853f);
                    arc(hi, x, z, rad, 0.0f, 6.2831853f);
                    line(lo + x * rad, hi + x * rad); line(lo - x * rad, hi - x * rad);
                    line(lo + z * rad, hi + z * rad); line(lo - z * rad, hi - z * rad);
                    arc(hi, x, y, rad, 0.0f, 3.14159265f); arc(hi, z, y, rad, 0.0f, 3.14159265f);
                    arc(lo, x, -y, rad, 0.0f, 3.14159265f); arc(lo, z, -y, rad, 0.0f, 3.14159265f);
                }
                else {
                    arc(b.Center, x, z, rad, 0.0f, 6.2831853f);
                    arc(b.Center, x, y, rad, 0.0f, 6.2831853f);
                    arc(b.Center, y, z, rad, 0.0f, 6.2831853f);
                }
                ImVec2 pj;
                if (ProjectToViewport(b.Joint, origin, size, pj)) dl->AddCircleFilled(pj, selected ? 3.0f : 2.0f, col, 8);
            }
        }
    }

    void DrawColliders(const ImVec2& origin, const ImVec2& size) {
        PROFILE_SCOPE("Collider overlay");
        using namespace Engine;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const glm::mat4 vp = ViewCamera().GetViewProjection();

        auto project = [&](const glm::vec3& w, ImVec2& out) {
            glm::vec4 c = vp * glm::vec4(w, 1.0f);
            if (c.w <= 0.01f) return false;                    // behind the camera
            out = ImVec2(origin.x + (c.x / c.w * 0.5f + 0.5f) * size.x,
                origin.y + (1.0f - (c.y / c.w * 0.5f + 0.5f)) * size.y);
            return true;
            };
        auto line = [&](const glm::vec3& a, const glm::vec3& b, ImU32 col) {
            ImVec2 pa, pb;
            if (project(a, pa) && project(b, pb)) dl->AddLine(pa, pb, col, 1.5f);
            };
        // A box (local corners mn..mx under M) as 12 edges. Its 8 corners are projected once (through vp * M) and
        // a box wholly off screen is skipped; unselected outlines are 1 px (ImGui's fast line path). A forest of
        // 450 bodies took 8.7 ms a frame in a Debug build with each edge projecting its own ends.
        auto box = [&](const glm::mat4& M, const glm::vec3& mn, const glm::vec3& mx, ImU32 col, float thickness) {
            const glm::mat4 clip = vp * M;
            glm::vec4 c[8];
            int left = 0, right = 0, below = 0, above = 0, behind = 0;
            for (int i = 0; i < 8; i++) {
                c[i] = clip * glm::vec4((i & 1) ? mx.x : mn.x, (i & 2) ? mx.y : mn.y, (i & 4) ? mx.z : mn.z, 1.0f);
                left += c[i].x < -c[i].w; right += c[i].x > c[i].w; below += c[i].y < -c[i].w; above += c[i].y > c[i].w;
                behind += c[i].w <= 0.01f;
            }
            if (left == 8 || right == 8 || below == 8 || above == 8 || behind == 8) return;
            ImVec2 s[8];
            bool ok[8];
            for (int i = 0; i < 8; i++) {
                ok[i] = c[i].w > 0.01f;
                if (ok[i]) s[i] = ImVec2(origin.x + (c[i].x / c[i].w * 0.5f + 0.5f) * size.x, origin.y + (1.0f - (c[i].y / c[i].w * 0.5f + 0.5f)) * size.y);
            }
            static const int edges[12][2] = { { 0,1 },{ 2,3 },{ 4,5 },{ 6,7 },{ 0,2 },{ 1,3 },{ 4,6 },{ 5,7 },{ 0,4 },{ 1,5 },{ 2,6 },{ 3,7 } };
            for (auto& ed : edges)
                if (ok[ed[0]] && ok[ed[1]]) dl->AddLine(s[ed[0]], s[ed[1]], col, thickness);
            };
        // A circle of radius r around c in the plane of u, v (from angle a0 to a1)
        auto arc = [&](const glm::vec3& c, const glm::vec3& u, const glm::vec3& v, float r, float a0, float a1, ImU32 col) {
            const int n = 24;
            glm::vec3 prev = c + (u * std::cos(a0) + v * std::sin(a0)) * r;
            for (int k = 1; k <= n; k++) {
                const float a = a0 + (a1 - a0) * k / n;
                const glm::vec3 p = c + (u * std::cos(a) + v * std::sin(a)) * r;
                line(prev, p, col);
                prev = p;
            }
            };

        // One collider of any shape, placed by its entity's world matrix (the same rules as PhysicsWorld)
        auto drawShape = [&](entt::entity entity, ColliderShape shape, const glm::vec3& sz, const glm::vec3& center, ImU32 col) {
            const glm::mat4 M = m_Scene.GetWorldMatrix(entity);   // parents included
            if (shape == ColliderShape::None) return;

            if (shape == ColliderShape::Terrain) {
                // The height field's border, following the ground (the surface itself is what is drawn)
                const auto* t = m_Scene.Registry().try_get<TerrainComponent>(entity);
                if (!t || !t->Data) return;
                const int n = 48;
                for (int side = 0; side < 4; side++) {
                    glm::vec3 prev(0.0f);
                    for (int i = 0; i <= n; i++) {
                        const float s = (float)i / n - 0.5f;
                        const float x = (side == 0 ? s : side == 1 ? 0.5f : side == 2 ? -s : -0.5f) * t->Size.x;
                        const float z = (side == 0 ? -0.5f : side == 1 ? s : side == 2 ? 0.5f : -s) * t->Size.y;
                        float h = 0.0f;
                        t->Data->HeightAt(t->Size, std::clamp(x, -0.4999f * t->Size.x, 0.4999f * t->Size.x),
                                          std::clamp(z, -0.4999f * t->Size.y, 0.4999f * t->Size.y), h);
                        const glm::vec3 p = glm::vec3(M * glm::vec4(x, h, z, 1.0f));
                        if (i > 0) line(prev, p, col);
                        prev = p;
                    }
                }
                return;
            }

            if (shape == ColliderShape::ConvexHull || shape == ColliderShape::Mesh) {
                const auto* mr = m_Scene.Registry().try_get<MeshRendererComponent>(entity);
                if (!mr || !mr->Geometry) return;
                const glm::mat4 G = M * mr->LocalOffset;
                // Not selected: the geometry's bounding box (a level built from mesh-collider pieces would
                // otherwise draw tens of thousands of lines a frame: 11 FPS on the village demo)
                if (!IsSelectedOrInside(entity)) {
                    glm::vec3 mn, mx;
                    mr->Geometry->GetLocalBounds(mn, mx);
                    box(G, mn, mx, (col & 0x00FFFFFFu) | (90u << 24), 1.0f);
                    return;
                }
                // Selected: the geometry the collider is built from, as a wireframe (cached per geometry).
                // Big meshes show an even sample of their triangles (at most 2000), which still reads as the shape.
                const CollisionWire& wire = WireFor(mr->Geometry);
                const size_t tris = wire.Indices.size() / 3;
                const size_t step = std::max<size_t>(1, tris / 2000);
                const ImU32 faint = (col & 0x00FFFFFFu) | (110u << 24);   // a wireframe this dense must not hide the model
                std::vector<glm::vec3>& pos = m_WireScratch;
                pos.resize(wire.Positions.size());
                for (size_t i = 0; i < pos.size(); i++) pos[i] = glm::vec3(G * glm::vec4(wire.Positions[i], 1.0f));
                for (size_t t = 0; t < tris; t += step) {
                    const size_t i = t * 3;
                    line(pos[wire.Indices[i]], pos[wire.Indices[i + 1]], faint);
                    line(pos[wire.Indices[i + 1]], pos[wire.Indices[i + 2]], faint);
                    line(pos[wire.Indices[i + 2]], pos[wire.Indices[i]], faint);
                }
                return;
            }
            if (shape == ColliderShape::Box) {
                const glm::vec3 h = sz * 0.5f;
                box(M, center - h, center + h, col, IsSelectedOrInside(entity) ? 1.5f : 1.0f);
                return;
            }

            glm::vec3 wp, ws;
            glm::quat wq;
            Scene::Decompose(M, wp, wq, ws);
            const glm::vec3 s = glm::abs(ws);
            const glm::vec3 centre = glm::vec3(M * glm::vec4(center, 1.0f));
            const glm::mat3 R = glm::mat3_cast(wq);
            const float pi = 3.14159265f;
            if (shape == ColliderShape::Capsule) {
                // Two cap centres on local Y, rings around them, side lines and half circles
                const float r = 0.5f * sz.x * std::max(s.x, s.z);
                const float half = std::max(0.0f, 0.5f * sz.y * s.y - r);
                const glm::vec3 x = R[0], y = R[1], z = R[2];
                const glm::vec3 top = centre + y * half, bottom = centre - y * half;
                arc(top, x, z, r, 0.0f, 2.0f * pi, col);
                arc(bottom, x, z, r, 0.0f, 2.0f * pi, col);
                for (const glm::vec3& side : { x, -x, z, -z }) line(top + side * r, bottom + side * r, col);
                arc(top, x, y, r, 0.0f, pi, col);
                arc(top, z, y, r, 0.0f, pi, col);
                arc(bottom, x, y, r, pi, 2.0f * pi, col);
                arc(bottom, z, y, r, pi, 2.0f * pi, col);
                return;
            }
            // Sphere: three great circles
            const float r = 0.5f * sz.x * std::max({ s.x, s.y, s.z });
            for (int axis = 0; axis < 3; axis++)
                arc(centre, R[(axis + 1) % 3], R[(axis + 2) % 3], r, 0.0f, 2.0f * pi, col);
            };

        auto& reg = m_Scene.Registry();
        for (auto [entity, rb] : reg.view<RigidBodyComponent>(entt::exclude<CharacterControllerComponent>).each()) {
            if (m_Scene.IsEditorHidden(entity)) continue;
            const ImU32 col = rb.IsTrigger ? IM_COL32(230, 90, 255, 220)
                : rb.Type == BodyType::Static ? IM_COL32(80, 200, 255, 200)
                : rb.Type == BodyType::Dynamic ? IM_COL32(90, 230, 110, 220)
                : IM_COL32(255, 200, 60, 220);
            drawShape(entity, rb.Shape, rb.Size, rb.Center, col);
        }
        // Character controllers: their capsule, in teal
        for (auto [entity, c] : reg.view<CharacterControllerComponent>().each()) {
            if (m_Scene.IsEditorHidden(entity)) continue;
            drawShape(entity, ColliderShape::Capsule, glm::vec3(2.0f * c.Radius, c.Height, 2.0f * c.Radius), c.Center, IM_COL32(60, 230, 210, 230));
        }
        // Child colliders: in their body's colour (white if no body above them: they do nothing)
        for (auto [entity, c] : reg.view<ColliderComponent>().each()) {
            if (reg.all_of<RigidBodyComponent>(entity)) continue;
            if (m_Scene.IsEditorHidden(entity)) continue;   // not a part: an entity's own body wins
            ImU32 col = IM_COL32(255, 255, 255, 120);
            int guard = 0;
            for (entt::entity p = m_Scene.GetParent(entity); p != entt::null && guard++ < 256; p = m_Scene.GetParent(p)) {
                if (const auto* rb = reg.try_get<RigidBodyComponent>(p)) {
                    col = rb->IsTrigger ? IM_COL32(230, 90, 255, 220) : rb->Type == BodyType::Static ? IM_COL32(80, 200, 255, 200)
                        : rb->Type == BodyType::Dynamic ? IM_COL32(90, 230, 110, 220) : IM_COL32(255, 200, 60, 220);
                    break;
                }
            }
            drawShape(entity, c.Shape, c.Size, c.Center, col);
        }
    }

private:
    // ================================================================== editor shell
    // Menu bar, toolbar, Scene Settings, Console and the create menu, laid out like Unity / Godot.

    // A darker, flatter look with a blue accent (closer to Unity / Godot than ImGui's default)
    static void ApplyEditorStyle() {
        ImGuiStyle& s = ImGui::GetStyle();
        s.WindowPadding = ImVec2(8, 8);
        s.FramePadding = ImVec2(6, 4);
        s.ItemSpacing = ImVec2(8, 5);
        s.ItemInnerSpacing = ImVec2(6, 4);
        s.IndentSpacing = 16.0f;
        s.ScrollbarSize = 13.0f;
        s.GrabMinSize = 10.0f;
        s.WindowRounding = 3.0f;
        s.ChildRounding = 3.0f;
        s.FrameRounding = 3.0f;
        s.PopupRounding = 3.0f;
        s.ScrollbarRounding = 6.0f;
        s.GrabRounding = 3.0f;
        s.TabRounding = 3.0f;
        s.WindowBorderSize = 1.0f;
        s.FrameBorderSize = 0.0f;
        s.PopupBorderSize = 1.0f;
        s.TabBorderSize = 0.0f;
        s.WindowMenuButtonPosition = ImGuiDir_None;      // no dock menu triangle on every panel
        s.SeparatorTextBorderSize = 1.0f;

        ImVec4* c = s.Colors;
        const ImVec4 bg(0.125f, 0.13f, 0.145f, 1.0f), panel(0.155f, 0.16f, 0.178f, 1.0f);
        const ImVec4 frame(0.21f, 0.215f, 0.24f, 1.0f), frameHover(0.27f, 0.28f, 0.31f, 1.0f);
        const ImVec4 accent(0.26f, 0.53f, 0.90f, 1.0f), accentDim(0.22f, 0.40f, 0.65f, 1.0f);
        c[ImGuiCol_Text] = ImVec4(0.90f, 0.91f, 0.93f, 1.0f);
        c[ImGuiCol_TextDisabled] = ImVec4(0.52f, 0.54f, 0.58f, 1.0f);
        c[ImGuiCol_WindowBg] = panel;
        c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_PopupBg] = ImVec4(0.14f, 0.145f, 0.16f, 0.98f);
        c[ImGuiCol_Border] = ImVec4(0.08f, 0.08f, 0.09f, 1.0f);
        c[ImGuiCol_FrameBg] = frame;
        c[ImGuiCol_FrameBgHovered] = frameHover;
        c[ImGuiCol_FrameBgActive] = ImVec4(0.30f, 0.31f, 0.35f, 1.0f);
        c[ImGuiCol_TitleBg] = bg;
        c[ImGuiCol_TitleBgActive] = bg;
        c[ImGuiCol_TitleBgCollapsed] = bg;
        c[ImGuiCol_MenuBarBg] = bg;
        c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_ScrollbarGrab] = ImVec4(0.30f, 0.31f, 0.34f, 1.0f);
        c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.38f, 0.39f, 0.43f, 1.0f);
        c[ImGuiCol_ScrollbarGrabActive] = accentDim;
        c[ImGuiCol_CheckMark] = accent;
        c[ImGuiCol_SliderGrab] = accentDim;
        c[ImGuiCol_SliderGrabActive] = accent;
        c[ImGuiCol_Button] = frame;
        c[ImGuiCol_ButtonHovered] = frameHover;
        c[ImGuiCol_ButtonActive] = accentDim;
        c[ImGuiCol_Header] = ImVec4(0.22f, 0.36f, 0.56f, 0.85f);
        c[ImGuiCol_HeaderHovered] = ImVec4(0.26f, 0.42f, 0.64f, 0.80f);
        c[ImGuiCol_HeaderActive] = accent;
        c[ImGuiCol_Separator] = ImVec4(0.24f, 0.25f, 0.28f, 1.0f);
        c[ImGuiCol_SeparatorHovered] = accentDim;
        c[ImGuiCol_SeparatorActive] = accent;
        c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_ResizeGripHovered] = accentDim;
        c[ImGuiCol_ResizeGripActive] = accent;
        c[ImGuiCol_Tab] = bg;
        c[ImGuiCol_TabHovered] = frameHover;
        c[ImGuiCol_TabSelected] = panel;
        c[ImGuiCol_TabSelectedOverline] = accent;
        c[ImGuiCol_TabDimmed] = bg;
        c[ImGuiCol_TabDimmedSelected] = panel;
        c[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_DockingPreview] = ImVec4(0.26f, 0.53f, 0.90f, 0.5f);
        c[ImGuiCol_DockingEmptyBg] = bg;
        c[ImGuiCol_TextSelectedBg] = ImVec4(0.26f, 0.53f, 0.90f, 0.35f);
        c[ImGuiCol_NavHighlight] = accent;
        c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.45f);
        if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {   // torn-off panels are OS windows: square, opaque
            s.WindowRounding = 0.0f;
            c[ImGuiCol_WindowBg].w = 1.0f;
        }
    }

    // ------------------------------------------------------------------ main menu bar
    void DrawMainMenuBar() {
        using namespace Engine;
        const bool playing = m_PlayState != PlayState::Edit;
        if (!ImGui::BeginMainMenuBar()) return;

        if (ImGui::BeginMenu("File")) {
            if (!m_Stages.empty()) {      // prefab mode: the scene is put away
                if (ImGui::MenuItem("Save Prefab", "Ctrl+S")) SavePrefabStage();
                if (ImGui::MenuItem("Back to the Scene", nullptr)) RequestStageBack(0);
                ImGui::Separator();
            }
            ImGui::BeginDisabled(playing || !m_Stages.empty());
            if (ImGui::MenuItem("New Scene", "Ctrl+N")) RequestNewScene();
            if (ImGui::BeginMenu("Open Scene")) {
                for (const auto& f : ListSceneFiles())       // rescanned while open: new files show up
                    if (ImGui::MenuItem(f.c_str(), nullptr, f == m_SceneFile)) RequestLoad(f);
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Save", "Ctrl+S")) SaveScene(m_SceneFile);
            if (ImGui::MenuItem("Save As...", "Ctrl+Shift+S")) m_OpenSaveAs = true;
            if (Projects::IsExamples(Projects::Current())) {     // built from code, with the Examples project's scripts
                ImGui::Separator();
                if (ImGui::BeginMenu("Example Levels")) {
                    ImGui::TextDisabled("Replaces the current scene");
                    if (ImGui::MenuItem("Script Demo")) BuildLevel(BuildScriptDemo);
                    if (ImGui::MenuItem("Coin Rush")) BuildLevel(BuildCoinRush);
                    if (ImGui::MenuItem("Tactics Test (navigation)")) BuildLevel(BuildTacticsTest);
                    if (ImGui::MenuItem("Tactics Cellar (second level)")) BuildLevel(BuildTacticsCellar);
                    if (ImGui::MenuItem("Terrain (sculpt and paint)")) BuildLevel(BuildTerrainDemo);
                    if (ImGui::MenuItem("Roads and Rivers (splines)")) BuildLevel(BuildRoadsDemo);
                    ImGui::EndMenu();
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("New Project...")) NewProject();
            if (ImGui::MenuItem("Open Project...")) {
                const std::string folder = Platform::PickFolder("Open a project (a folder with project.json)", Projects::Current().Root);
                if (!folder.empty()) OpenProject(folder);
            }
            if (ImGui::BeginMenu("Recent Projects")) {
                for (const auto& r : Projects::Recent()) {
                    Engine::Project p;
                    const bool current = Engine::Project::Normalize(r) == Projects::Current().Root;
                    const std::string label = (Engine::Project::Load(r, p) ? p.Title : r) + "##" + r;
                    if (ImGui::MenuItem(label.c_str(), nullptr, current, !current)) OpenProject(r);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", r.c_str());
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Show Project in Explorer")) Platform::ShowInExplorer(Projects::Current().Root);
            ImGui::EndDisabled();
            if (playing) ImGui::TextDisabled("Stop Play to change scenes or projects");
            ImGui::Separator();
            if (ImGui::MenuItem("Build Game...")) m_ShowBuildGame = true;
            ImGui::Separator();
            if (ImGui::MenuItem("Exit", "Esc")) RequestQuit();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Edit")) {
            const std::string undo = m_History.CanUndo() ? "Undo " + m_History.UndoLabel() : "Undo";
            const std::string redo = m_History.CanRedo() ? "Redo " + m_History.RedoLabel() : "Redo";
            if (ImGui::MenuItem(undo.c_str(), "Ctrl+Z", false, !playing && m_History.CanUndo())) UndoStep();
            if (ImGui::MenuItem(redo.c_str(), "Ctrl+Y", false, !playing && m_History.CanRedo())) RedoStep();
            // file operations have their own steps (moves, renames, relinks, database id renames)
            if (const std::string u = m_Assets.UndoLabel(); !u.empty()) {
                std::string why;
                if (ImGui::MenuItem(("Undo Asset " + u).c_str(), nullptr, false, !playing) && !m_Assets.UndoMove(why)) LOG_WARN("Undo {}: {}", u, why);
            }
            if (const std::string r = m_Assets.RedoLabel(); !r.empty()) {
                std::string why;
                if (ImGui::MenuItem(("Redo Asset " + r).c_str(), nullptr, false, !playing) && !m_Assets.RedoMove(why)) LOG_WARN("Redo {}: {}", r, why);
            }
            ImGui::Separator();
            const bool selected = HasSelection();
            if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, selected && !playing)) DuplicateSelected();
            if (ImGui::MenuItem("Delete", "Del", false, selected)) DeleteSelected();
            if (ImGui::MenuItem("Group", "Ctrl+G", false, selected && !playing)) GroupSelected();
            ImGui::Separator();
            if (ImGui::MenuItem("Select All", "Ctrl+A", false, !playing)) SelectAll();
            if (ImGui::MenuItem("Deselect", nullptr, false, selected)) ClearSelection();
            ImGui::Separator();
            if (ImGui::MenuItem("Frame Selected", "F")) FrameSelected();
            ImGui::Separator();
            if (ImGui::MenuItem("Reload Shaders", "F5")) { m_Renderer->ReloadShaders(); m_GameRenderer->ReloadShaders(); m_Preview.ReloadShaders(); m_MaterialEditor.ReloadShaders(); }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Create")) {
            DrawCreateMenuItems();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Play")) {
            if (!playing) { if (ImGui::MenuItem("Play", "Ctrl+P")) m_PlayCmd = PlayCmd::Play; }
            else if (ImGui::MenuItem("Stop", "Ctrl+P")) m_PlayCmd = PlayCmd::Stop;
            if (ImGui::MenuItem(m_PlayState == PlayState::Paused ? "Resume" : "Pause", nullptr, false, playing)) m_PlayCmd = PlayCmd::Pause;
            if (ImGui::MenuItem("Step One Frame", nullptr, false, m_PlayState == PlayState::Paused)) m_PlayCmd = PlayCmd::Step;
            ImGui::Separator();
            ImGui::MenuItem("Show the Game View on Play", nullptr, &m_FocusGameOnPlay);
            ImGui::SetItemTooltip("Play brings the Game view to the front (and gives it the keyboard); Stop brings the Scene view back.\n"
                "Untick to keep whichever is in front. The game has the keyboard while the Game view is focused.");
            if (ImGui::MenuItem("Reload Scripts", "F5", false, playing)) m_ReloadScripts = true;
            {   // the game's language (Assets/Localization/<code>.json): UI {@key} text, loc.get, translated dialogues
                Engine::Localization& loc = Engine::Localization::Get();
                const auto langs = loc.Languages();
                if (ImGui::BeginMenu("Language", !langs.empty())) {
                    for (const auto& [code, name] : langs) {
                        const std::string label = name + "  (" + code + (code == loc.DefaultLanguage() ? ", default)" : ")");
                        if (ImGui::MenuItem(label.c_str(), nullptr, code == loc.Language()) && code != loc.Language()) {
                            const std::string before = loc.Language();
                            loc.SetLanguage(code);
                            if (playing) m_Session->Scripts().EmitEvent("language_changed", { { "language", code }, { "previous", before } });
                        }
                    }
                    ImGui::EndMenu();
                }
                if (langs.empty()) ImGui::SetItemTooltip("Add string tables in Assets/Localization (en.json, de.json...) to translate the game.");
            }
            if (ImGui::BeginMenu("Accessibility")) {   // the player's settings, as the Game's Settings > Accessibility
                Engine::AccessibilitySettings a = m_Session->Scripts().Accessibility();
                ImGui::MenuItem("Subtitles", nullptr, &a.Subtitles);
                ImGui::MenuItem("Sound Captions", nullptr, &a.Captions);
                ImGui::MenuItem("Speaker Names", nullptr, &a.SpeakerNames);
                ImGui::MenuItem("Show Where Sounds Are", nullptr, &a.CaptionDirection);
                ImGui::SetNextItemWidth(160.0f);
                ImGui::SliderFloat("Subtitle size", &a.SubtitleSize, 0.75f, 2.0f, "%.2f");
                ImGui::SetNextItemWidth(160.0f);
                ImGui::SliderFloat("Background", &a.SubtitleBackground, 0.0f, 1.0f, "%.2f");
                ImGui::Separator();
                const char* cv[] = { "No Colour Filter", "Correct for Protanopia", "Correct for Deuteranopia", "Correct for Tritanopia" };
                for (int i = 0; i < 4; i++) if (ImGui::MenuItem(cv[i], nullptr, a.ColorVision == i)) a.ColorVision = i;
                ImGui::MenuItem("Reduce Motion", nullptr, &a.ReduceMotion);
                ImGui::SetItemTooltip("No motion blur, chromatic aberration, film grain or UI panel animations;\n"
                    "scripts read accessibility.reduce_motion() for camera shake and the like");
                if (!(a == m_Session->Scripts().Accessibility())) {
                    m_Session->Scripts().SetAccessibility(a, playing);
                    if (!m_AccessibilityFile.empty()) Engine::SaveAccessibility(m_AccessibilityFile, a);
                }
                ImGui::EndMenu();
            }
            ImGui::Separator();
            ImGui::TextDisabled("T throws a ball while playing");
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Window")) {
            if (ImGui::MenuItem("Scene View")) m_FocusSceneTab = 30;
            ImGui::MenuItem("Game View", nullptr, &m_GameView);
            ImGui::MenuItem("Hierarchy", nullptr, &m_ShowHierarchy);
            ImGui::MenuItem("Inspector", nullptr, &m_ShowInspector);
            ImGui::MenuItem("Scene Settings", nullptr, &m_ShowSceneSettings);
            ImGui::MenuItem("Console", nullptr, &m_ShowConsole);
            ImGui::MenuItem("Assets", nullptr, &m_ShowAssets);
            ImGui::MenuItem("Dialogue Editor", nullptr, &m_ShowDialogue);
            ImGui::MenuItem("AnimGraph Editor", nullptr, &m_ShowAnimGraph);
            ImGui::MenuItem("Behavior Tree Editor", nullptr, &m_ShowBehaviorTree);
            ImGui::MenuItem("Database", nullptr, &m_ShowDatabase);
            ImGui::MenuItem("Quests", nullptr, &m_ShowQuests);
            ImGui::MenuItem("String Tables", nullptr, &m_ShowStrings);
            ImGui::MenuItem("Profiler", nullptr, &m_ShowProfiler);
            ImGui::MenuItem("Script Editor", nullptr, &m_ShowDebugger);
            ImGui::MenuItem("Replays", nullptr, &m_ShowReplays);
            ImGui::MenuItem("Network", nullptr, &m_ShowNetwork);
            ImGui::MenuItem("UI Editor", nullptr, &m_ShowUIEditor);
            ImGui::MenuItem("Sequencer", nullptr, &m_ShowSequencer);
            ImGui::MenuItem("Material Editor", nullptr, &m_ShowMaterialEditor);
            ImGui::MenuItem("Shader Graph", nullptr, &m_ShowShaderGraph);
            ImGui::MenuItem("Visual Script", nullptr, &m_ShowVisualScript);
            ImGui::Separator();
            if (ImGui::MenuItem("Hide Panels", "F1", !m_ShowUI)) m_ShowUI = !m_ShowUI;
            if (ImGui::MenuItem("Full Screen", "F11", GetWindow().IsFullscreen())) m_ToggleFullscreen = true;
            bool vsync = GetWindow().IsVSync();
            if (ImGui::MenuItem("VSync", nullptr, &vsync)) GetWindow().SetVSync(vsync);
            if (ImGui::BeginMenu("Renderer")) {          // the graphics API, kept in editor.json; applies at the next start
                if (m_RendererChoice.empty()) m_RendererChoice = SavedRenderer();
                const bool vk = Engine::Gfx::IsVulkan();
                for (const char* r : { "opengl", "vulkan" })
                    if (ImGui::MenuItem(std::string(r) == "vulkan" ? "Vulkan" : "OpenGL", nullptr, m_RendererChoice == r) && m_RendererChoice != r) {
                        m_RendererChoice = r;
                        if (Engine::WriteSettingsSection(EditorSettingsFile(), "renderer", m_RendererChoice)) LOG_INFO("Renderer: {} from the next start", m_RendererChoice);
                        else LOG_ERROR("Could not write {}", EditorSettingsFile());
                    }
                ImGui::Separator();
                ImGui::TextDisabled("Running on %s", vk ? "Vulkan" : "OpenGL");
                if ((m_RendererChoice == "vulkan") != vk && ImGui::MenuItem("Restart Now")) {
                    m_SwitchProject = Projects::Current().Root;   // (the same project again, after the unsaved-changes questions)
                    RequestQuit();
                }
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Reset Layout")) m_ResetLayout = true;
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Help")) {
            if (ImGui::MenuItem("Controls...")) m_ShowControls = true;
            if (ImGui::MenuItem("About MDB Engine...")) m_OpenAbout = true;
            if (ImGui::MenuItem("Crash Reports...")) {
                const auto reports = Engine::CrashHandler::Reports();
                Platform::ShowInExplorer(reports.empty() ? Engine::CrashHandler::ReportDir() : reports.front().Text);
            }
            ImGui::SetItemTooltip("The folder of crash and hang reports (a minidump and a text file each)");
            ImGui::Separator();
            if (ImGui::MenuItem("Set Up Lua IntelliSense")) {
                const std::string file = Projects::WriteLuaConfig(Projects::Current(), true);
                if (!file.empty()) Platform::ShowInExplorer(file);
            }
            ImGui::SetItemTooltip("Writes .luarc.json in the project folder: VS Code with the \"Lua\" extension (or any editor with the\n"
                                  "Lua language server) then completes the engine's script API with parameter hints and docs");
            ImGui::EndMenu();
        }

        // Right side: the scene file (with * for unsaved changes) and the frame rate
        char right[160];
        std::snprintf(right, sizeof(right), "%s%s    %.0f FPS",
            m_Stages.empty() ? m_SceneFile.c_str() : std::filesystem::path(m_Stages.back().Path).filename().string().c_str(), m_History.IsDirty() ? " *" : "",
            ImGui::GetIO().Framerate);
        const float w = ImGui::CalcTextSize(right).x + ImGui::GetStyle().ItemSpacing.x * 2.0f;
        ImGui::SameLine(ImGui::GetWindowWidth() - w);
        ImGui::TextDisabled("%s", right);
        ImGui::EndMainMenuBar();
    }

    // The entries of Create (the menu bar, the Hierarchy "+" button and its right-click menu)
    void DrawCreateMenuItems() {
        using namespace Engine;
        const glm::vec3 spot = m_Camera->Position + m_Camera->GetFront() * 3.0f;   // in front of the camera
        auto place = [&](Entity e) {
            e.Get<TransformComponent>().Position = spot;
            m_Selected = e.GetHandle();
        };
        auto shape = [&](const char* name, std::shared_ptr<Renderable> geometry, float scale) {
            Entity e = m_Scene.CreateEntity(name);
            auto& mr = e.Add<MeshRendererComponent>();
            mr.Geometry = geometry;
            e.Get<TransformComponent>().Scale = glm::vec3(scale);
            place(e);
        };

        if (ImGui::MenuItem("Empty Entity")) place(m_Scene.CreateEntity("Entity"));
        ImGui::SeparatorText("3D Objects");
        if (ImGui::MenuItem("Cube")) shape("Cube", m_Cube, 1.0f);
        if (ImGui::MenuItem("Sphere")) { EnsureSphere(); shape("Sphere", m_Sphere, 1.0f); }
        if (ImGui::MenuItem("Plane")) shape("Plane", m_Plane, 0.25f);
        if (ImGui::MenuItem("Capsule")) shape("Capsule", m_Resources->Capsule(), 1.0f);
        if (ImGui::MenuItem("Cylinder")) shape("Cylinder", m_Resources->Cylinder(), 1.0f);
        if (ImGui::MenuItem("Cone")) shape("Cone", m_Resources->Cone(), 1.0f);
        if (ImGui::MenuItem("Terrain")) {
            // 64 x 64 m at the origin, solid (a static height field). Inspector > Terrain has the brushes.
            Entity e = m_Scene.CreateEntity("Terrain");
            auto& t = e.Add<TerrainComponent>();
            t.Data = std::make_shared<TerrainData>(129);
            t.DataPath = TerrainEditor::NewDataPath(m_Scene, Projects::Current().AssetDir(), m_SceneFile);
            auto& rb = e.Add<RigidBodyComponent>();
            rb.Type = BodyType::Static;
            rb.Shape = ColliderShape::Terrain;
            rb.Friction = 0.8f;
            rb.Restitution = 0.0f;
            m_Selected = e.GetHandle();
            m_TerrainEditor.SetTool(TerrainEditor::Tool::Raise);
        }
        ImGui::SeparatorText("Lights");
        if (ImGui::MenuItem("Point Light")) {
            Entity e = m_Scene.CreateEntity("Point Light");
            e.Add<PointLightComponent>();                     // shown in the editor as a lightbulb, never rendered
            place(e);
        }
        if (ImGui::MenuItem("Spot Light")) {
            Entity e = m_Scene.CreateEntity("Spot Light");
            e.Get<TransformComponent>().Rotation = glm::vec3(-1.0f, 0.0f, 0.0f);   // tilted down
            auto& l = e.Add<PointLightComponent>();           // a point light with a cone (shines along local -Z)
            l.SpotAngle = 45.0f;
            l.Range = 12.0f;
            l.Intensity = 2.0f;
            place(e);
        }
        if (ImGui::MenuItem("Tube Light")) {
            Entity e = m_Scene.CreateEntity("Tube Light");
            auto& l = e.Add<PointLightComponent>();           // a glowing bar along local X
            l.Shape = LightShape::Tube;
            l.Size = glm::vec2(1.2f, 0.0f);
            l.Radius = 0.03f;
            l.Range = 10.0f;
            place(e);
        }
        if (ImGui::MenuItem("Decal")) {                         // a mark projected onto whatever is under it
            Entity e = m_Scene.CreateEntity("Decal");
            e.Add<DecalComponent>();
            place(e);
        }
        if (ImGui::MenuItem("Cloth")) {                         // a sheet hanging from its top edge (simulated during Play)
            Entity e = m_Scene.CreateEntity("Cloth");
            e.Add<ClothComponent>();
            auto& mr = e.Add<MeshRendererComponent>();
            mr.DoubleSided = true;
            SetLook(mr, "Cloth", glm::vec3(0.62f, 0.12f, 0.1f), 0.9f, 0.0f, glm::vec3(0.0f), "checker");
            place(e);
            e.Get<TransformComponent>().Position.y += 3.0f;   // hangs from 3 m
        }
        if (ImGui::MenuItem("Soft Ball")) {                     // a squashy ball kept round by its pressure
            Entity e = m_Scene.CreateEntity("Soft Ball");
            auto& c = e.Add<ClothComponent>();
            c.Shape = ClothShape::Ball; c.Size = glm::vec2(1.0f); c.Pin = ClothPin::None; c.Stiffness = 0.3f; c.Bend = 0.0f; c.Wind = 0.0f;
            c.Damping = 1.5f; c.Friction = 0.8f;     // a ball of gas bounces like new rubber without it
            auto& mr = e.Add<MeshRendererComponent>();
            SetLook(mr, "Soft Ball", glm::vec3(0.15f, 0.45f, 0.9f), 0.4f, 0.0f, glm::vec3(0.0f), "");
            place(e);
            e.Get<TransformComponent>().Position.y += 1.5f;
        }
        if (ImGui::MenuItem("Map Marker")) {                    // an icon on the minimap and over it on screen
            Entity e = m_Scene.CreateEntity("Map Marker");
            e.Add<MapMarkerComponent>();
            place(e);
        }
        if (ImGui::MenuItem("Nav Link")) {                      // a jump / ladder / drop the nav grid doesn't have
            Entity e = m_Scene.CreateEntity("Nav Link");
            e.Add<NavLinkComponent>();
            place(e);
        }
        if (ImGui::MenuItem("Water")) {                         // a pool things float in, with waves, splashes and caustics
            Entity e = m_Scene.CreateEntity("Water");
            auto& mr = e.Add<MeshRendererComponent>();
            mr.Geometry = m_Resources->Grid();                  // the water graph moves its vertices
            mr.Materials = { MaterialSlot{ "Materials/water.mat", m_Resources->LoadMaterial("Materials/water.mat") } };
            mr.Alpha = AlphaMode::Blend;
            mr.CastShadows = false;
            e.Add<WaterComponent>();                            // 12 x 12 m: the grid's size
            place(e);
        }
        auto roadEntity = [&](bool river) {                    // a strip along a spline (a river flows and floats things)
            Entity e = m_Scene.CreateEntity(river ? "River" : "Road");
            auto& s = e.Add<SplineComponent>();
            s.Points = { { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 8.0f }, { 4.0f, 0.0f, 16.0f }, { 4.0f, 0.0f, 24.0f } };
            auto& road = e.Add<RoadComponent>();
            auto& mr = e.Add<MeshRendererComponent>();
            const char* mat = river ? "Materials/water.mat" : "Materials/road.mat";
            mr.Materials = { MaterialSlot{ mat, m_Resources->LoadMaterial(mat) } };
            if (river) {
                road.Kind = RoadKind::River;
                road.Width = 6.0f;
                mr.Alpha = AlphaMode::Blend;
                mr.CastShadows = false;
                e.Add<WaterComponent>();
            }
            place(e);
        };
        if (ImGui::MenuItem("Road")) roadEntity(false);
        if (ImGui::MenuItem("River")) roadEntity(true);
        if (ImGui::MenuItem("Reverb Zone")) {                   // room sound for the 3D sounds heard inside it
            Entity e = m_Scene.CreateEntity("Reverb Zone");
            e.Add<ReverbZoneComponent>();
            place(e);
            e.Get<TransformComponent>().Position.y += 2.5f;   // the box's middle: standing on the ground
        }
        if (ImGui::MenuItem("Reflection Probe")) {              // local reflections and ambient light for a room
            Entity e = m_Scene.CreateEntity("Reflection Probe");
            e.Add<ReflectionProbeComponent>();
            place(e);
            e.Get<TransformComponent>().Position.y += 1.5f;   // eye height: the capture point is the box's middle
        }
        if (ImGui::MenuItem("Light Probe Volume")) {            // bounced light for everything inside a box, moving things too
            Entity e = m_Scene.CreateEntity("Light Probe Volume");
            e.Add<LightProbeVolumeComponent>();
            place(e);
            e.Get<TransformComponent>().Position.y += 2.0f;   // the box standing on the ground
        }
        if (ImGui::MenuItem("Rect Light")) {
            Entity e = m_Scene.CreateEntity("Rect Light");
            e.Get<TransformComponent>().Rotation = glm::vec3(-1.5707964f, 0.0f, 0.0f);   // facing down, like a ceiling panel
            auto& l = e.Add<PointLightComponent>();           // a panel, local X by Y, shining along local -Z
            l.Shape = LightShape::Rect;
            l.Size = glm::vec2(1.0f, 0.6f);
            l.Range = 10.0f;
            l.Intensity = 2.0f;
            place(e);
        }
        if (ImGui::MenuItem("Directional Light (Sun)")) {
            Entity e = m_Scene.CreateEntity("Sun");
            auto& t = e.Get<TransformComponent>();
            t.Rotation = glm::vec3(-0.9f, 0.5f, 0.0f);
            e.Add<DirectionalLightComponent>();       // shown in the editor as arrows (DrawSunGizmos), never rendered
            place(e);
        }
        if (ImGui::BeginMenu("Effects")) {
            for (const auto& name : ParticlePresetNames()) {
                if (!ImGui::MenuItem(name.c_str())) continue;
                Entity e = m_Scene.CreateEntity(name);
                auto& pe = e.Add<ParticleEmitterComponent>();
                ApplyParticlePreset(pe, name);
                place(e);
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Grass")) {
            Entity e = m_Scene.CreateEntity("Grass");
            e.Add<FoliageComponent>();
            place(e);
        }
        if (ImGui::MenuItem("Grass Blocker")) {                 // an area kept free of grass (a path, a yard)
            Entity e = m_Scene.CreateEntity("Grass Blocker");
            e.Add<GrassBlockerComponent>();
            place(e);
            float y;                                            // on the ground under it, if it is over a terrain
            auto& t = e.Get<TransformComponent>();
            if (TerrainSurfaceAt(m_Scene, t.Position.x, t.Position.z, y)) t.Position.y = y;
        }
        ImGui::SeparatorText("Gameplay");
        if (ImGui::BeginMenu("NPC")) {                          // the NPCs of the database (Window > Database)
            auto db = m_Resources->LoadDatabase();
            for (const auto& n : db->Npcs)
                if (ImGui::MenuItem((n.Name + "##" + n.Id).c_str())) PlaceNpc(n.Id, spot);
            if (db->Npcs.empty()) ImGui::TextDisabled("No NPCs yet");
            ImGui::Separator();
            if (ImGui::MenuItem("Open Database...")) { m_ShowDatabase = true; ImGui::SetWindowFocus("###DatabaseEditor"); }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Item Pickup")) {                  // an item of the database lying on the ground
            auto db = m_Resources->LoadDatabase();
            for (const auto& it : db->Items)
                if (ImGui::MenuItem((it.Name + "##" + it.Id).c_str())) PlacePickup(it.Id, spot);
            if (db->Items.empty()) ImGui::TextDisabled("No items yet");
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Camera")) {
            Entity e = m_Scene.CreateEntity("Camera");
            e.Add<CameraComponent>();
            place(e);
        }
        if (ImGui::MenuItem("Physics Box")) SpawnBody(false, spot, glm::vec3(0.0f), true);
        if (ImGui::MenuItem("Physics Ball")) SpawnBody(true, spot, glm::vec3(0.0f), true);
        if (ImGui::MenuItem("Breakable Box")) {             // a crate that breaks when hit hard (Fracture)
            Entity e = SpawnBody(false, spot, glm::vec3(0.0f), true);
            e.Get<TagComponent>().Tag = "Breakable Box";
            e.Get<TransformComponent>().Scale = glm::vec3(1.0f);
            e.Get<TransformComponent>().Position.y += 0.5f;
            e.Add<FractureComponent>();
        }
        if (ImGui::MenuItem("Character")) {                 // a controller with its origin at the feet, and a capsule to see
            Entity e = m_Scene.CreateEntity("Character");
            auto& c = e.Add<CharacterControllerComponent>();
            c.Center = glm::vec3(0.0f, 0.5f * c.Height, 0.0f);
            place(e);
            Entity model = m_Scene.CreateEntity("Model");
            auto& mr = model.Add<MeshRendererComponent>();
            mr.Geometry = m_Resources->Capsule();             // 1 x 2 m
            auto& t = model.Get<TransformComponent>();
            t.Position = c.Center;
            t.Scale = glm::vec3(2.0f * c.Radius, 0.5f * c.Height, 2.0f * c.Radius);
            m_Scene.SetParent(model.GetHandle(), e.GetHandle(), false);
        }
        if (ImGui::MenuItem("Material Grid")) SpawnMaterialGrid();
        ImGui::Separator();
        if (ImGui::BeginMenu("Prefab")) {
            const auto prefabs = m_Session->Prefabs().List();
            if (prefabs.empty()) ImGui::TextDisabled("No prefabs yet: Inspector > Save as prefab");
            for (const auto& p : prefabs) {
                if (!ImGui::MenuItem(std::filesystem::path(p).stem().string().c_str())) continue;
                Entity e = m_Session->Prefabs().Instantiate(m_Scene, p);
                if (e) {
                    e.Get<TransformComponent>().Position = m_Camera->Position + m_Camera->GetFront() * 4.0f;
                    m_Selected = e.GetHandle();
                }
            }
            ImGui::EndMenu();
        }
    }

    // ------------------------------------------------------------------ toolbar
    // A button that stays highlighted while its tool / option is on
    bool ToggleButton(const char* label, bool on, const char* tooltip, float width = 0.0f) {
        if (on) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.40f, 0.65f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.46f, 0.74f, 1.0f));
        }
        const bool clicked = ImGui::Button(label, ImVec2(width, 0.0f));
        if (on) ImGui::PopStyleColor(2);
        if (tooltip) ImGui::SetItemTooltip("%s", tooltip);
        return clicked;
    }

    // A square button with a drawn icon: 0 play, 1 stop, 2 pause, 3 step
    bool IconButton(const char* id, int icon, bool on, bool enabled, const char* tooltip) {
        const float h = ImGui::GetFrameHeight();
        const ImVec2 size(h * 1.5f, h);
        ImGui::BeginDisabled(!enabled);
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.40f, 0.65f, 1.0f));
        const bool clicked = ImGui::Button(id, size);
        if (on) ImGui::PopStyleColor();
        ImGui::EndDisabled();
        if (tooltip) ImGui::SetItemTooltip("%s", tooltip);

        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const ImVec2 c((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
        const float r = h * 0.26f;
        const ImU32 col = ImGui::GetColorU32(enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        switch (icon) {
        case 0: dl->AddTriangleFilled(ImVec2(c.x - r * 0.8f, c.y - r), ImVec2(c.x - r * 0.8f, c.y + r), ImVec2(c.x + r, c.y), col); break;
        case 1: dl->AddRectFilled(ImVec2(c.x - r * 0.85f, c.y - r * 0.85f), ImVec2(c.x + r * 0.85f, c.y + r * 0.85f), col, 1.5f); break;
        case 2:
            dl->AddRectFilled(ImVec2(c.x - r * 0.8f, c.y - r), ImVec2(c.x - r * 0.25f, c.y + r), col);
            dl->AddRectFilled(ImVec2(c.x + r * 0.25f, c.y - r), ImVec2(c.x + r * 0.8f, c.y + r), col);
            break;
        case 3:
            dl->AddTriangleFilled(ImVec2(c.x - r, c.y - r), ImVec2(c.x - r, c.y + r), ImVec2(c.x + r * 0.45f, c.y), col);
            dl->AddRectFilled(ImVec2(c.x + r * 0.55f, c.y - r), ImVec2(c.x + r, c.y + r), col);
            break;
        }
        return clicked;
    }

    // The strip under the menu bar: transform tools (left), Play / Pause / Step (centre), status (right)
    void DrawToolbar() {
        const bool playing = m_PlayState != PlayState::Edit;
        const float height = ImGui::GetFrameHeight() + 10.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 5.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.125f, 0.13f, 0.145f, 1.0f));
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoScrollWithMouse;
        if (ImGui::BeginViewportSideBar("##Toolbar", ImGui::GetMainViewport(), ImGuiDir_Up, height, flags)) {
            // Transform tools
            if (ToggleButton("Select", m_SelectTool, "Select (Q): click objects, no gizmo")) m_SelectTool = true;
            ImGui::SameLine(0, 2);
            if (ToggleButton("Move", !m_SelectTool && m_GizmoOp == ImGuizmo::TRANSLATE, "Move (W)")) { m_SelectTool = false; m_GizmoOp = ImGuizmo::TRANSLATE; }
            ImGui::SameLine(0, 2);
            if (ToggleButton("Rotate", !m_SelectTool && m_GizmoOp == ImGuizmo::ROTATE, "Rotate (E)")) { m_SelectTool = false; m_GizmoOp = ImGuizmo::ROTATE; }
            ImGui::SameLine(0, 2);
            if (ToggleButton("Scale", !m_SelectTool && m_GizmoOp == ImGuizmo::SCALE, "Scale (R): always in local space")) { m_SelectTool = false; m_GizmoOp = ImGuizmo::SCALE; }
            ImGui::SameLine(0, 12);
            if (ToggleButton(m_GizmoLocal ? "Local" : "World", false, "Gizmo space: click to switch between Local and World", 52.0f))
                m_GizmoLocal = !m_GizmoLocal;
            ImGui::SameLine(0, 2);
            if (ToggleButton("Snap", m_Snap, "Snap moves to 0.5 m, rotations to 15 deg, scales to 0.1")) m_Snap = !m_Snap;

            // Play controls, centred in the window
            const float h = ImGui::GetFrameHeight();
            const float groupWidth = h * 1.5f * 3.0f + 4.0f;
            ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 16.0f, (ImGui::GetWindowWidth() - groupWidth) * 0.5f));
            if (IconButton(playing ? "##stop" : "##play", playing ? 1 : 0, playing, true, playing ? "Stop (Ctrl+P)" : "Play (Ctrl+P)"))
                m_PlayCmd = playing ? PlayCmd::Stop : PlayCmd::Play;
            ImGui::SameLine(0, 2);
            if (IconButton("##pause", 2, m_PlayState == PlayState::Paused, playing, m_PlayState == PlayState::Paused ? "Resume" : "Pause"))
                m_PlayCmd = PlayCmd::Pause;
            ImGui::SameLine(0, 2);
            if (IconButton("##step", 3, false, m_PlayState == PlayState::Paused, "Step one frame (while paused)"))
                m_PlayCmd = PlayCmd::Step;

            // Status and the game-camera switch, on the right
            const char* status = m_PlayState == PlayState::Edit ? "Editing"
                : m_PlayState == PlayState::Play ? "Playing: changes are discarded on Stop" : "Paused: changes are discarded on Stop";
            const ImVec4 statusCol = m_PlayState == PlayState::Edit ? ImVec4(0.55f, 0.57f, 0.6f, 1.0f)
                : m_PlayState == PlayState::Play ? ImVec4(1.0f, 0.6f, 0.2f, 1.0f) : ImVec4(1.0f, 0.85f, 0.3f, 1.0f);
            const float rightWidth = ImGui::CalcTextSize(status).x + 24.0f;
            ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 16.0f, ImGui::GetWindowWidth() - rightWidth));
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(statusCol, "%s", status);
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
    }

    // ------------------------------------------------------------------ Scene Settings panel
    // What the old Tools panel held: environment, lighting and shadows, post-processing, physics, audio.
    // All of it is saved in the scene file.
    void DrawSceneSettingsPanel() {
        using namespace Engine;
        if (!ImGui::Begin("Scene Settings", &m_ShowSceneSettings)) { ImGui::End(); return; }
        ImGui::PushItemWidth(-140.0f);

        if (ImGui::CollapsingHeader("Environment", ImGuiTreeNodeFlags_DefaultOpen)) {
            // The list is rescanned while open; the bake happens at the start of the next frame
            const std::string current = m_Renderer->CurrentEnvironment();
            if (ImGui::BeginCombo("Sky map", current.empty() ? "Procedural sky" : current.c_str())) {
                if (ImGui::Selectable("Procedural sky", current.empty())) m_Renderer->RequestEnvironment("");
                for (const auto& f : m_Renderer->ListEnvironments())
                    if (ImGui::Selectable(f.c_str(), current == f)) m_Renderer->RequestEnvironment(f);
                ImGui::EndCombo();
            }
            if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Environment }); !drop.empty()) m_Renderer->RequestEnvironment(std::filesystem::path(drop).filename().string());
            ImGui::Checkbox("Show sky", &m_Renderer->GetEnvironment().Show);
            ImGui::SliderFloat("Sky blur", &m_Renderer->GetEnvironment().Blur, 0.0f, 6.0f);
            ImGui::SliderFloat("Sky rotation", &m_Renderer->GetEnvironment().RotationDegrees, -180.0f, 180.0f, "%.0f deg");
            ImGui::SliderFloat("Ambient intensity", &m_Scene.AmbientIntensity, 0.0f, 4.0f);
        }

        if (ImGui::CollapsingHeader("Shadows", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& s = m_Renderer->Shadows();
            ImGui::Checkbox("Enabled##shadows", &s.Enabled);
            ImGui::BeginDisabled(!s.Enabled);
            ImGui::SeparatorText("Point lights");
            ImGui::SliderFloat("Range", &s.PointFar, 5.0f, 100.0f, "%.0f m");
            ImGui::SliderFloat("Bias##point", &s.PointBias, 0.005f, 0.3f, "%.3f");
            ImGui::SliderInt("Update every", &s.PointUpdateInterval, 1, 8, s.PointUpdateInterval == 1 ? "frame" : "%d frames");
            ImGui::SetItemTooltip("How often a still light re-renders its shadows (the lights take turns).\n"
                "A light that moves, or has something moving or animated in reach, updates at once;\n"
                "only lights with something swaying in reach (wind, shader-graph vertex motion) redraw at this rate.\n"
                "Each shadowed point light costs about 0.5 ms a frame on an RTX 2060 when it updates.");
            ImGui::SliderInt("Still lights refresh", &s.PointStaticInterval, 0, 1200, s.PointStaticInterval == 0 ? "only on a change" : "every %d frames");
            ImGui::SetItemTooltip("A still light with nothing swaying in reach redraws its shadows only when something in reach moves,\n"
                "appears, disappears or stops casting, plus this safety refresh for changes that aren't tracked\n"
                "(a material edited in place). 0 = only on a change.");
            ImGui::SliderInt("Atlas lights", &s.AtlasLights, 0, Engine::ShadowSettings::MaxAtlasLights);
            ImGui::SetItemTooltip("Beyond the 4 most useful shadowed lights (shaded directly, the biggest squares), this many more\n"
                "shadowed lights (points and spots) get shadows in the shadow atlas, sized by how much of\n"
                "the view their light covers: near ones sharp, far ones coarse.");
            {
                static const int sizes[] = { 1024, 2048, 4096, 8192 };
                static const char* names[] = { "1024 (2 MB)", "2048 (8 MB)", "4096 (32 MB)", "8192 (128 MB)" };
                int cur = 2;
                for (int i = 0; i < 4; i++) if (s.AtlasSize == sizes[i]) cur = i;
                if (ImGui::Combo("Atlas size", &cur, names, 4)) s.AtlasSize = sizes[cur];
                ImGui::SetItemTooltip("The shadow atlas's size in texels (16-bit depth). Bigger: sharper shadows for more lights.");
            }
            ImGui::SliderFloat("Contact shadows", &s.ContactLength, 0.0f, 1.0f, s.ContactLength > 0.0f ? "%.2f m" : "off");
            ImGui::SetItemTooltip("Point and spot lights trace this far towards the light through the screen's depth:\n"
                "small things and the gaps under objects get shadows the shadow maps miss (0 = off).\n"
                "Each light can turn them off (Inspector > Contact shadows).");
            ImGui::Checkbox("Sun contact shadows", &s.SunContact);
            ImGui::SetItemTooltip("The sun traces the same short ray: small things and gaps the cascades are too coarse for.");
            ImGui::SeparatorText("Sun");
            ImGui::SliderFloat("Bias##sun", &s.SunBias, 0.0002f, 0.01f, "%.4f");
            ImGui::Checkbox("Cascades (follow the camera)", &s.SunCascades);
            if (s.SunCascades) {
                ImGui::SliderInt("Cascade count", &s.CascadeCount, 1, 4);
                ImGui::SliderFloat("Shadow distance", &s.ShadowDistance, 10.0f, 300.0f, "%.0f m");
                ImGui::SliderFloat("Cascade split", &s.CascadeSplit, 0.0f, 1.0f, "%.2f");
                ImGui::SetItemTooltip("0 = even slices, 1 = logarithmic (sharper near the camera)");
                int cached = 4 - std::clamp(s.SunCacheFrom, 0, 4);
                if (ImGui::SliderInt("Cached far cascades", &cached, 0, 4)) s.SunCacheFrom = 4 - cached;
                ImGui::SetItemTooltip("The farthest cascades keep their shadows from frame to frame (fitted a little bigger, so\n"
                    "small camera moves don't re-centre them) and redraw only when re-centred, when the sun turns,\n"
                    "when something moves in them, or every few frames below (swaying trees). 0 = redraw all every frame.");
                if (cached > 0) ImGui::SliderInt("Refresh every", &s.SunCacheInterval, 1, 16, "%d frames");
            }
            else ImGui::SliderFloat("Area around origin", &s.SunExtent, 4.0f, 40.0f, "%.0f m");
            ImGui::EndDisabled();
        }

        if (ImGui::CollapsingHeader("Post Processing")) {
            ImGui::SeparatorText("Tone mapping");
            ImGui::SliderFloat("Exposure", &m_Renderer->Post.Exposure, 0.1f, 4.0f);
            const char* modes[] = { "None (clamp)", "Reinhard", "ACES" };
            ImGui::Combo("Tone map", &m_Renderer->Post.ToneMap, modes, 3);
            ImGui::Checkbox("Gamma correction", &m_Renderer->Post.Gamma);
            ImGui::Checkbox("Temporal anti-aliasing (TAA)", &m_Renderer->Post.TAA);
            ImGui::SetItemTooltip("Each frame is drawn shifted by a fraction of a pixel and blended with the frames\n"
                "before it: smooth, steady edges, leaves and fog in motion. Replaces FXAA. Rendered view only.");
            ImGui::BeginDisabled(m_Renderer->Post.TAA);
            ImGui::Checkbox("FXAA (anti-aliasing)", &m_Renderer->Post.FXAA);
            ImGui::EndDisabled();
            if (m_Renderer->Post.TAA) ImGui::SetItemTooltip("Used when TAA is off");
            ImGui::Checkbox("Order-independent transparency", &m_Renderer->Post.OIT);
            ImGui::SetItemTooltip("See-through surfaces are blended in any order, weighted by how much they cover and how near\n"
                "they are: intersecting or interleaved glass shows no sorting errors (the front layer is a little less\n"
                "distinct than with sorting). Off: sorted far to near per object. Desktop only.");

            ImGui::SeparatorText("Color grading");
            auto& grade = m_Renderer->Post;
            ImGui::SliderFloat("Contrast", &grade.Contrast, 0.5f, 2.0f);
            ImGui::SetItemTooltip("Above 1: deeper shadows and brighter lights (around mid grey)");
            ImGui::SliderFloat("Saturation", &grade.Saturation, 0.0f, 2.0f);
            ImGui::SliderFloat("Temperature", &grade.Temperature, -1.0f, 1.0f);
            ImGui::SetItemTooltip("White balance: left cooler (blue), right warmer (orange)");
            ImGui::SliderFloat("Tint", &grade.Tint, -1.0f, 1.0f);
            ImGui::SetItemTooltip("Left green, right magenta");
            ImGui::ColorEdit3("Shadow tint", &grade.ShadowTint.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            ImGui::ColorEdit3("Highlight tint", &grade.HighlightTint.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            ImGui::SetItemTooltip("Cool shadows with warm highlights is the classic film look (white = none)");
            ImGui::SliderFloat("Vignette", &grade.Vignette, 0.0f, 1.0f);
            ImGui::SliderFloat("Film grain", &grade.Grain, 0.0f, 0.1f, "%.3f");
            if (ImGui::Button("Reset grading")) {
                const Engine::PostSettings d;
                grade.Contrast = d.Contrast; grade.Saturation = d.Saturation; grade.Temperature = d.Temperature; grade.Tint = d.Tint;
                grade.ShadowTint = d.ShadowTint; grade.HighlightTint = d.HighlightTint; grade.Vignette = d.Vignette; grade.Grain = d.Grain;
            }

            ImGui::SeparatorText("Ambient occlusion");
            ImGui::Checkbox("Enabled##ao", &m_Renderer->Post.AOEnabled);
            ImGui::BeginDisabled(!m_Renderer->Post.AOEnabled);
            ImGui::SliderFloat("Strength##ao", &m_Renderer->Post.AOStrength, 0.0f, 1.0f);
            ImGui::SliderFloat("Radius##ao", &m_Renderer->GetSSAO().Radius, 0.1f, 2.0f);
            ImGui::SliderFloat("Bias##ao", &m_Renderer->GetSSAO().Bias, 0.0f, 0.1f, "%.3f");
            ImGui::SliderInt("Samples##ao", &m_Renderer->GetSSAO().Samples, 4, 32);
            ImGui::EndDisabled();

            ImGui::SeparatorText("Bloom");
            ImGui::Checkbox("Enabled##bloom", &m_Renderer->Post.BloomEnabled);
            ImGui::BeginDisabled(!m_Renderer->Post.BloomEnabled);
            ImGui::SliderFloat("Intensity##bloom", &m_Renderer->Post.BloomIntensity, 0.0f, 1.0f);
            ImGui::SliderFloat("Threshold##bloom", &m_Renderer->GetBloom().Threshold, 0.0f, 5.0f);
            ImGui::SliderFloat("Knee##bloom", &m_Renderer->GetBloom().Knee, 0.0f, 1.0f);
            ImGui::SliderFloat("Radius##bloom", &m_Renderer->GetBloom().Radius, 0.5f, 2.0f);
            ImGui::SliderFloat("Max brightness##bloom", &m_Renderer->GetBloom().MaxBrightness, 1.0f, 30.0f);
            ImGui::EndDisabled();
        }

        if (ImGui::CollapsingHeader("Wind")) {
            auto& w = m_Scene.Wind;
            ImGui::SliderFloat("Direction##wind", &w.Direction, 0.0f, 360.0f, "%.0f deg");
            ImGui::SetItemTooltip("Around Y: 0 blows towards +X, 90 towards +Z");
            ImGui::DragFloat("Speed##wind", &w.Speed, 0.01f, 0.0f, 5.0f);
            ImGui::DragFloat("Strength##wind", &w.Strength, 0.01f, 0.0f, 5.0f);
            ImGui::TextDisabled("Sways Mesh Renderers with Wind > 0 (trees).\nGrass fields have their own wind.");
        }

        if (ImGui::CollapsingHeader("Sky and Time of Day")) {
            auto& k = m_Scene.Sky;
            ImGui::PushID("sky");
            ImGui::Checkbox("Physical sky", &k.Physical);
            ImGui::SetItemTooltip("An atmosphere lit by the sun light (it reddens at sunset, darkens at night) instead of\nthe environment map. The ambient light is baked from it as the sun moves");
            if (k.Physical) {
                ImGui::DragFloat("Haze", &k.Haze, 0.01f, 0.0f, 20.0f, "%.2f");
                ImGui::SetItemTooltip("Dust and moisture in the air: 1 = a clear day, more = a whiter, hazier sky and redder sunsets");
                ImGui::DragFloat("Sky brightness", &k.Exposure, 0.01f, 0.0f, 10.0f, "%.2f");
                ImGui::DragFloat("Sun size", &k.SunSize, 0.01f, 0.05f, 20.0f, "%.2f");
                ImGui::SliderFloat("Clouds", &k.Clouds, 0.0f, 1.0f, "%.2f");
                if (k.Clouds > 0.0f) {
                    ImGui::SliderFloat(k.VolumetricClouds ? "Cloud density" : "Cloud thickness", &k.CloudDensity, 0.0f, 2.0f, "%.2f");
                    ImGui::DragFloat("Cloud speed", &k.CloudSpeed, 0.01f, -10.0f, 10.0f, "%.2f");
                    ImGui::SetItemTooltip("Times the scene wind (Wind > Speed, Direction)");
                    ImGui::Checkbox("Volumetric clouds", &k.VolumetricClouds);
                    ImGui::SetItemTooltip("Real clouds with depth, lit by the sun through themselves, casting moving shadows on the\n"
                        "ground, instead of the flat painted layer (about 0.5-1.5 ms, depending on the screen size)");
                    if (k.VolumetricClouds) {
                        ImGui::DragFloat("Cloud base", &k.CloudBottom, 10.0f, 0.0f, 20000.0f, "%.0f m");
                        ImGui::SetItemTooltip("Metres above y = 0 where the layer starts");
                        ImGui::DragFloat("Layer depth", &k.CloudThickness, 10.0f, 50.0f, 10000.0f, "%.0f m");
                        ImGui::SetItemTooltip("How tall the cloud layer is (towering cumulus need 2-4 km)");
                        ImGui::DragFloat("Cloud size", &k.CloudScale, 0.01f, 0.1f, 10.0f, "x %.2f");
                        ImGui::SliderFloat("Cloud shadows", &k.CloudShadows, 0.0f, 1.0f, "%.2f");
                        ImGui::SetItemTooltip("How dark the clouds' shadows on the ground are (0 = none)");
                    }
                }
                ImGui::Checkbox("Moon and stars", &k.Stars);
            }
            ImGui::Separator();
            ImGui::Checkbox("Time of day", &k.TimeOfDay);
            ImGui::SetItemTooltip("The first Directional Light follows the clock: where it is, its colour and brightness\n(at night it becomes the moon). Rotating it by hand does nothing while this is on");
            if (k.TimeOfDay) {
                int hh = (int)k.Hour, mm = (int)((k.Hour - (float)hh) * 60.0f);
                char label[32];
                std::snprintf(label, sizeof(label), "%02d:%02d", hh % 24, mm);
                ImGui::SliderFloat("Hour", &k.Hour, 0.0f, 24.0f, label);
                ImGui::DragFloat("Day length", &k.DayMinutes, 0.1f, 0.0f, 1440.0f, k.DayMinutes > 0.0f ? "%.1f min" : "stopped");
                ImGui::SetItemTooltip("Real minutes a whole day takes during Play (0: the clock stands still)");
                ImGui::SliderFloat("Latitude", &k.Latitude, -90.0f, 90.0f, "%.0f deg");
                ImGui::SliderFloat("Day of year", &k.DayOfYear, 1.0f, 365.0f, "%.0f");
                ImGui::SetItemTooltip("172: midsummer in the north (the sun highest, the longest day); 355: midwinter");
                ImGui::SliderFloat("North", &k.North, -180.0f, 180.0f, "%.0f deg");
                ImGui::SetItemTooltip("Turns the sun's path about Y (0: it rises in +X)");
                ImGui::DragFloat("Sun intensity", &k.SunIntensity, 0.01f, 0.0f, 20.0f, "%.2f");
                ImGui::DragFloat("Moon intensity", &k.MoonIntensity, 0.001f, 0.0f, 2.0f, "%.3f");
                const glm::vec3 sd = Engine::SkySunDirection(k);
                ImGui::TextDisabled("Sun %.0f deg above the horizon", glm::degrees(std::asin(std::clamp(sd.y, -1.0f, 1.0f))));
            }
            ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Minimap")) {
            ImGui::PushID("minimap");
            auto& m = m_Scene.Map;
            ImGui::TextWrapped("A picture of the level from straight above (north = -Z up) for minimaps: minimap.lua draws it with the "
                               "map markers and quest markers. Save the scene to keep it.");
            if (m.Size > 0.0f) {
                ImGui::TextDisabled("%s", m.Image.c_str());
                float c[2] = { m.Center.x, m.Center.y };
                if (ImGui::DragFloat2("Middle (x, z)", c, 0.5f)) m.Center = glm::vec2(c[0], c[1]);
                ImGui::DragFloat("Size", &m.Size, 0.5f, 1.0f, 100000.0f, "%.0f m");
                ImGui::Checkbox("Fog of war on the map", &m.Fog);
                ImGui::SetItemTooltip("The minimap and the world map show only what the player has explored: the map is\n"
                                      "uncovered round the player as they go, and remembered with the campaign (saves)");
                if (m.Fog) ImGui::DragFloat("Uncovered round the player", &m.Reveal, 0.5f, 1.0f, 10000.0f, "%.0f m");
            } else ImGui::TextDisabled("No map yet");
            ImGui::SetNextItemWidth(120.0f);
            const int sizes[] = { 256, 512, 1024, 2048 };
            if (ImGui::BeginCombo("Pixels", std::to_string(m_MapPixels).c_str())) {
                for (int s : sizes) if (ImGui::Selectable(std::to_string(s).c_str(), s == m_MapPixels)) m_MapPixels = s;
                ImGui::EndCombo();
            }
            if (ImGui::Button(m.Size > 0.0f ? "Bake again" : "Bake the map")) {
                glm::vec3 lo, hi;
                if (m.Size <= 0.0f && m_Scene.LevelBounds(lo, hi)) {      // first bake: the whole level
                    m.Center = glm::vec2((lo.x + hi.x) * 0.5f, (lo.z + hi.z) * 0.5f);
                    m.Size = std::max(hi.x - lo.x, hi.z - lo.z) * 1.05f + 2.0f;
                }
                const std::string stem = m_SceneFile.empty() ? std::string("map") : std::filesystem::path(m_SceneFile).stem().string();
                const std::string rel = m.Image.empty() ? "Maps/" + stem + ".png" : m.Image;
                const std::string err = m.Size > 0.0f ? Engine::BakeLevelMap(*m_Renderer, m_Scene, Projects::Current().AssetDir() + rel, m.Center, m.Size, m_MapPixels)
                                                      : std::string("the level has nothing to draw");
                if (err.empty()) { m.Image = rel; m.Revision++; m_MapStatus = "Baked " + rel; }
                else m_MapStatus = "Not baked: " + err;
            }
            ImGui::SameLine();
            if (ImGui::Button("Fit to the level")) {
                glm::vec3 lo, hi;
                if (m_Scene.LevelBounds(lo, hi)) {
                    m.Center = glm::vec2((lo.x + hi.x) * 0.5f, (lo.z + hi.z) * 0.5f);
                    m.Size = std::max(hi.x - lo.x, hi.z - lo.z) * 1.05f + 2.0f;
                }
            }
            if (m.Size > 0.0f) { ImGui::SameLine(); if (ImGui::Button("Remove")) m = Engine::Scene::MapSettings{ {}, {}, 0.0f, m.Revision + 1 }; }
            if (!m_MapStatus.empty()) ImGui::TextDisabled("%s", m_MapStatus.c_str());
            if (m.Size > 0.0f && !m.Image.empty()) {
                const std::string key = m.Image + "?" + std::to_string(m.Revision);
                if (key != m_MapPreviewKey) {
                    m_MapPreviewKey = key;
                    const std::string file = Projects::Current().AssetDir() + m.Image;
                    m_MapPreview = std::filesystem::exists(file) ? std::make_shared<Engine::Texture2D>(file, false, false) : nullptr;
                }
                if (m_MapPreview && m_MapPreview->GetID()) {
                    const float w = std::min(StableAvailWidth(), 260.0f);
                    ImGui::Image((ImTextureID)(intptr_t)m_MapPreview->GetID(), ImVec2(w, w), ImVec2(0, 1), ImVec2(1, 0));
                }
            }
            ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Screen-Space Reflections")) {
            auto& r = m_Scene.Reflections;
            ImGui::Checkbox("Enabled##ssr", &r.Enabled);
            ImGui::SetItemTooltip("Smooth surfaces reflect what is on screen (from the frame before), in place of the\n"
                "environment or a reflection probe where a ray finds something. Needs TAA, the depth pre-pass\n"
                "and the Rendered view; not in the web build.");
            ImGui::BeginDisabled(!r.Enabled);
            ImGui::SliderFloat("Intensity##ssr", &r.Intensity, 0.0f, 1.0f);
            ImGui::SliderFloat("Max distance##ssr", &r.MaxDistance, 1.0f, 100.0f, "%.0f m", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat("Max roughness##ssr", &r.MaxRoughness, 0.05f, 1.0f);
            ImGui::SetItemTooltip("Rougher surfaces keep the environment's reflection (faded in from 60% of this)");
            ImGui::SliderFloat("Thickness##ssr", &r.Thickness, 0.01f, 2.0f, "%.2f m");
            ImGui::SetItemTooltip("How far behind what is seen a ray still counts as hitting it: thin objects need more,\n"
                "too much makes reflections stretch behind objects");
            ImGui::EndDisabled();
            if (r.Enabled && !m_Renderer->Post.TAA) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Turn TAA on (Post Processing)");
        }
        if (ImGui::CollapsingHeader("Camera Effects")) {
            auto& c = m_Scene.CameraFx;
            ImGui::PushID("camfx");
            if (!m_EditCameraFx && (c.DepthOfField || c.MotionBlur))
                ImGui::TextWrapped("Depth of field and motion blur show in the Game view, and in the Scene view with its View > Camera Effects.");
            ImGui::Checkbox("Depth of field", &c.DepthOfField);
            ImGui::BeginDisabled(!c.DepthOfField);
            ImGui::Checkbox("Auto focus", &c.AutoFocus);
            ImGui::SetItemTooltip("Focus on what is in the middle of the view, eased");
            if (c.AutoFocus) {
                ImGui::SliderFloat("Focus speed", &c.AutoFocusSpeed, 0.1f, 20.0f, "%.1f /s", ImGuiSliderFlags_Logarithmic);
                ImGui::Text("Focused at %.2f m", m_Scene.CameraFxFocus);
            }
            else ImGui::DragFloat("Focus distance", &c.FocusDistance, 0.05f, 0.05f, 10000.0f, "%.2f m", ImGuiSliderFlags_Logarithmic);
            ImGui::DragFloat("Focus range", &c.FocusRange, 0.05f, 0.0f, 1000.0f, "%.2f m");
            ImGui::SetItemTooltip("Metres either side of the focus that stay sharp");
            ImGui::SliderFloat("Blur size", &c.BlurSize, 0.0f, 64.0f, "%.1f px");
            ImGui::SetItemTooltip("The largest blur radius (far away), in pixels at 1080 lines");
            ImGui::SliderFloat("Near blur", &c.NearBlur, 0.0f, 1.0f);
            ImGui::SetItemTooltip("How much what is in front of the focus blurs (0 = only behind it)");
            ImGui::EndDisabled();
            ImGui::Separator();
            ImGui::Checkbox("Motion blur", &c.MotionBlur);
            ImGui::BeginDisabled(!c.MotionBlur);
            ImGui::SliderFloat("Shutter", &c.Shutter, 0.05f, 1.0f);
            ImGui::SetItemTooltip("Share of a frame the shutter is open: 0.5 = a 180 degree shutter");
            ImGui::SliderFloat("Longest streak", &c.MaxBlur, 1.0f, 128.0f, "%.0f px");
            ImGui::EndDisabled();
            ImGui::Separator();
            ImGui::SliderFloat("Chromatic aberration", &c.ChromaticAberration, 0.0f, 1.0f);
            ImGui::SetItemTooltip("Red and blue fringes towards the edges of the picture");
            ImGui::SliderFloat("Sharpen", &c.Sharpen, 0.0f, 1.0f);
            ImGui::SetItemTooltip("Contrast-adaptive sharpening of the finished picture (TAA softens it a little)");
            if (ImGui::Button("Reset")) c = Engine::Scene::CameraEffectSettings{};
            ImGui::PopID();
        }
        if (ImGui::CollapsingHeader("Post Shaders")) {
            auto& list = m_Scene.PostShaders;
            ImGui::PushID("postshaders");
            ImGui::TextWrapped("The project's own full-screen passes over the finished picture, in order (Rendered view and "
                               "the game). Shaders are saved files under Assets; they compile again when saved.");
            int remove = -1, up = -1;
            for (int i = 0; i < (int)list.size(); i++) {
                auto& p = list[i];
                ImGui::PushID(i);
                ImGui::Separator();
                ImGui::Checkbox("##on", &p.Enabled);
                ImGui::SameLine();
                char buf[256];
                std::snprintf(buf, sizeof(buf), "%s", p.Path.c_str());
                ImGui::SetNextItemWidth(-90.0f);
                if (ImGui::InputText("##path", buf, sizeof(buf))) p.Path = buf;
                if (std::string dropped = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Shader, AssetBrowser::Kind::Other }); !dropped.empty()) p.Path = dropped;
                ImGui::SameLine();
                ImGui::BeginDisabled(i == 0);
                if (ImGui::ArrowButton("##up", ImGuiDir_Up)) up = i;
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) remove = i;
                int removeParam = -1;
                for (int k = 0; k < (int)p.Params.size(); k++) {
                    auto& q = p.Params[k];
                    ImGui::PushID(k);
                    if (q.Size == 0) {
                        char tb[256];
                        std::snprintf(tb, sizeof(tb), "%s", q.Texture.c_str());
                        if (ImGui::InputText(q.Name.c_str(), tb, sizeof(tb))) q.Texture = tb;
                        if (std::string dropped = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Texture }); !dropped.empty()) q.Texture = dropped;
                    }
                    else if (q.Size == 1) ImGui::DragFloat(q.Name.c_str(), &q.Value.x, 0.005f);
                    else if (q.Size == 2) ImGui::DragFloat2(q.Name.c_str(), &q.Value.x, 0.005f);
                    else if (q.Size == 3) ImGui::DragFloat3(q.Name.c_str(), &q.Value.x, 0.005f);
                    else ImGui::DragFloat4(q.Name.c_str(), &q.Value.x, 0.005f);
                    if (ImGui::BeginPopupContextItem()) {
                        if (ImGui::MenuItem("Remove param")) removeParam = k;
                        ImGui::EndPopup();
                    }
                    ImGui::PopID();
                }
                if (removeParam >= 0) p.Params.erase(p.Params.begin() + removeParam);
                static char newParam[64] = "";
                static int newKind = 1;
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputTextWithHint("##pname", "uniform name", newParam, sizeof(newParam));
                ImGui::SameLine();
                ImGui::SetNextItemWidth(90.0f);
                ImGui::Combo("##pkind", &newKind, "texture\0float\0vec2\0vec3\0vec4\0");
                ImGui::SameLine();
                ImGui::BeginDisabled(newParam[0] == 0);
                if (ImGui::SmallButton("Add param")) {
                    Engine::Scene::PostShaderParam q;
                    q.Name = newParam;
                    q.Size = newKind;
                    p.Params.push_back(q);
                    newParam[0] = 0;
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            if (remove >= 0) list.erase(list.begin() + remove);
            if (up > 0) std::swap(list[up], list[up - 1]);
            ImGui::Separator();
            if (ImGui::Button("Add post shader")) list.push_back({ "Shaders/Post/new.frag", true, {} });
            ImGui::PopID();
        }
        if (ImGui::CollapsingHeader("Navigation Mesh")) {
            ImGui::PushID("navmesh");
            auto& n = m_Scene.NavMeshConfig;
            ImGui::TextWrapped("How the navigation mesh (navmesh.*, move_to with Navigation mesh) is baked from the level's "
                "static bodies when first used in Play. Viewport > View > Navigation Mesh shows it while playing.");
            ImGui::DragFloat("Agent radius", &n.AgentRadius, 0.01f, 0.0f, 5.0f, "%.2f m");
            ImGui::SetItemTooltip("Walls are kept this far from the mesh's edge");
            ImGui::DragFloat("Agent height", &n.AgentHeight, 0.01f, 0.1f, 10.0f, "%.2f m");
            ImGui::SetItemTooltip("Free space needed above a walkable surface");
            ImGui::DragFloat("Max climb", &n.MaxClimb, 0.01f, 0.0f, 3.0f, "%.2f m");
            ImGui::SetItemTooltip("The highest step walked up (stairs, kerbs)");
            ImGui::SliderFloat("Max slope", &n.MaxSlope, 0.0f, 89.0f, "%.0f deg");
            ImGui::DragFloat("Cell size", &n.CellSize, 0.005f, 0.02f, 2.0f, "%.3f m");
            ImGui::SetItemTooltip("Voxel size across: smaller fits walls more tightly but bakes slower (about radius / 2)");
            ImGui::DragFloat("Cell height", &n.CellHeight, 0.005f, 0.01f, 1.0f, "%.3f m");
            ImGui::SliderInt("Tile size", &n.TileSize, 16, 256, "%d cells");
            ImGui::SetItemTooltip("Changes rebuild whole tiles: smaller tiles re-bake faster, larger ones bake a little faster");
            ImGui::DragFloat("Smallest island", &n.MinRegion, 0.1f, 0.0f, 100.0f, "%.1f m2");
            ImGui::SetItemTooltip("Smaller walkable patches are dropped (table tops, crate lids)");
            ImGui::DragFloat("Height detail", &n.DetailDistance, 0.05f, 0.0f, 10.0f, n.DetailDistance > 0.0f ? "%.2f m" : "corners only");
            ImGui::SetItemTooltip("Spacing of the height samples that make the mesh follow uneven ground");
            ImGui::Checkbox("Re-bake where the level changes", &n.AutoRebake);
            ImGui::SetItemTooltip("Static bodies added, removed or moved, Nav obstacle bodies moving: their tiles are rebuilt");
            if (ImGui::Button("Reset")) n = Engine::NavMeshSettings{};
            if (m_PlayState != PlayState::Edit) {
                const Engine::NavMesh& mesh = m_Session->NavigationMesh();
                if (mesh.IsBaked()) {
                    ImGui::TextDisabled("Baked: %d tiles, %d polygons, %.0f ms (%u re-bakes)", mesh.TileCount(), mesh.PolygonCount(),
                        mesh.LastBakeMs(), mesh.RebakeCount());
                    if (ImGui::Button("Bake again")) m_Session->NavigationMesh().Bake(m_Session->Physics(), n);
                }
                else if (ImGui::Button("Bake now")) m_Session->NavigationMesh().Bake(m_Session->Physics(), n);
            }
            ImGui::PopID();
        }
        if (ImGui::CollapsingHeader("Baked Lighting")) {
            auto& l = m_Scene.Lightmap;
            auto& b = m_Scene.LightmapBake;
            ImGui::TextWrapped("Lightmaps hold the light that bounces round the level (and the sky's) on Static, opaque "
                "meshes; the sun and lamps stay real-time. Bake after moving the level's static parts or its lights.");
            ImGui::Checkbox("Use lightmaps", &l.Enabled);
            ImGui::Text("File: %s", l.File.empty() ? "(none)" : l.File.c_str());
            if (m_Scene.Lightmaps) {
                const LightmapSet& s = *m_Scene.Lightmaps;
                ImGui::TextDisabled("%d objects, %d page(s) of %d, %.0f texels/m, %d samples, %d bounces, %.1f s",
                    (int)s.Entries.size(), s.PageCount, s.PageSize, s.TexelsPerMetre, s.Samples, s.Bounces, s.Seconds);
                if (s.SunMask || s.MaskLayers())
                    ImGui::TextDisabled("Shadowmask: %s%d lamp(s)", s.SunMask ? "the sun, " : "", (int)s.MaskLamps.size());
                if (s.DirLayer()) ImGui::TextDisabled("Directional");
                static double hashAt = -10.0; static uint64_t hashNow = 0;   // (the hash walks the scene: twice a second)
                if (ImGui::GetTime() - hashAt > 0.5) { hashAt = ImGui::GetTime(); hashNow = ReflectionProbes::WorldHash(m_Scene, &m_Renderer->GetEnvironment()); }
                if (s.WorldHash != hashNow)
                    ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "The level changed since the bake: bake again");
            }
            else if (!m_Scene.LightmapError.empty()) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", m_Scene.LightmapError.c_str());
            ImGui::SliderFloat("Texels per metre##lm", &l.TexelsPerMetre, 1.0f, 64.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
            ImGui::SetItemTooltip("Lightmap detail (x each Mesh Renderer's Lightmap scale). More = sharper bounce light, longer bakes.");
            ImGui::SliderInt("Samples##lm", &l.Samples, 16, 2048, "%d", ImGuiSliderFlags_Logarithmic);
            ImGui::SetItemTooltip("Rays per texel: more = less noise");
            ImGui::SliderInt("Bounces##lm", &l.Bounces, 0, 4);
            int page = l.PageSize == 512 ? 0 : l.PageSize == 2048 ? 2 : l.PageSize == 4096 ? 3 : 1;
            if (ImGui::Combo("Page size##lm", &page, "512\0" "1024\0" "2048\0" "4096\0")) l.PageSize = 512 << page;
            ImGui::Checkbox("Shadowmask##lm", &l.Shadowmask);
            ImGui::SetItemTooltip("Also bake how much of the sun (and of lamps with Baked shadows) each texel sees: lightmapped\n"
                                  "surfaces keep their shadows past the sun's shadow distance, with shadows turned off, and\n"
                                  "from those lamps when they have no shadow maps.");
            ImGui::Checkbox("Directional##lm", &l.Directional);
            ImGui::SetItemTooltip("Also bake the direction the light mostly comes from, so normal maps shade the baked light\n"
                                  "(off: it lights them evenly from every side). Unticking it also stops using a bake's directions.");
            if (b.Running) {
                ImGui::ProgressBar(b.Progress, ImVec2(-80.0f, 0.0f));
                ImGui::SameLine();
                if (ImGui::Button("Cancel##lm")) b.Cancel++;
            }
            else {
                if (ImGui::Button("Bake lightmaps")) {
                    const std::string stem = m_SceneFile.empty() ? std::string("scene") : std::filesystem::path(m_SceneFile).stem().string();
                    b.Out = l.File.empty() ? "Lightmaps/" + stem + ".lightmap" : l.File;
                    b.Request++;
                    b.Running = true;
                    b.Progress = 0.0f;
                }
                if (!l.File.empty()) {
                    ImGui::SameLine();
                    if (ImGui::Button("Remove##lm")) { l.File.clear(); }
                    ImGui::SetItemTooltip("Stop using the bake (the file stays; save the scene to keep the change)");
                }
            }
            if (!b.Error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", b.Error.c_str());
            else if (!b.Status.empty()) ImGui::TextDisabled("Last bake: %s", b.Status.c_str());
        }
        if (ImGui::CollapsingHeader("Levels of Detail")) {
            ImGui::SliderFloat("Distance scale##lod", &m_Scene.Lod.DistanceScale, 0.25f, 4.0f, "x %.2f", ImGuiSliderFlags_Logarithmic);
            m_Scene.Lod.DistanceScale = std::max(m_Scene.Lod.DistanceScale, 0.01f);
            ImGui::SetItemTooltip("Multiplies every Mesh Renderer's level-of-detail and cull distances:\n"
                "2 keeps detail twice as far out, 0.5 switches to coarser levels at half the distance");
            ImGui::SliderFloat("Terrain error##lod", &m_Scene.Lod.TerrainError, 0.0f, 8.0f, "%.1f px");
            ImGui::Checkbox("Morph terrain levels##lod", &m_Scene.Lod.TerrainMorph);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Terrain chunks slide into their next level of detail instead of popping");
            m_Scene.Lod.TerrainError = std::max(m_Scene.Lod.TerrainError, 0.0f);
            ImGui::SetItemTooltip("Terrain chunks use coarser triangles where the ground is off the full surface by at most\n"
                "this many pixels (at 1080 lines). 0 draws every terrain at full detail.");
            ImGui::TextDisabled("Levels are set per Mesh Renderer (Inspector).\nViewport > Debug > LOD Levels colours them\n(terrain chunks too).");
        }

        if (ImGui::CollapsingHeader("Volumetric Fog")) {
            auto& v = m_Renderer->VolFog;
            ImGui::PushID("volfog");
            ImGui::Checkbox("Enabled", &v.Enabled);
            ImGui::BeginDisabled(!v.Enabled);
            ImGui::SeparatorText("Shape");
            ImGui::SliderFloat("Density", &v.Density, 0.0f, 0.3f, "%.3f");
            ImGui::SetItemTooltip("How thick the fog is at and below the base height (per metre)");
            ImGui::DragFloat("Base height", &v.BaseHeight, 0.05f, -100.0f, 100.0f, "%.2f m");
            ImGui::SliderFloat("Height falloff", &v.HeightFalloff, 0.1f, 50.0f, "%.1f m");
            ImGui::SetItemTooltip("Above the base height the fog thins to about a third every this many metres");
            ImGui::SliderFloat("Wisps", &v.NoiseAmount, 0.0f, 1.0f);
            ImGui::SetItemTooltip("0 = even fog, 1 = patchy");
            ImGui::SliderFloat("Wisp scale", &v.NoiseScale, 0.01f, 1.0f, "%.3f / m");
            ImGui::DragFloat("Wind speed", &v.WindSpeed, 0.01f, 0.0f, 10.0f, "%.2f m/s");
            ImGui::SliderFloat("Wind direction", &v.WindDirection, 0.0f, 360.0f, "%.0f deg");
            ImGui::SeparatorText("Light");
            ImGui::ColorEdit3("Color", &v.Color.x);
            ImGui::SliderFloat("Sun shafts", &v.SunIntensity, 0.0f, 5.0f);
            ImGui::SliderFloat("Forward scattering", &v.Anisotropy, -0.9f, 0.9f);
            ImGui::SetItemTooltip("Towards 1 the fog glows when you look towards the sun");
            ImGui::SliderFloat("Sky light", &v.AmbientIntensity, 0.0f, 5.0f);
            ImGui::SliderFloat("Lamp glow", &v.PointLightIntensity, 0.0f, 5.0f);
            ImGui::Checkbox("Lamp shafts", &v.PointShadows);
            ImGui::SetItemTooltip("Shadowed point lights cut shafts in the fog too (spot lights always do).\n"
                "A shadow lookup per light per step: about 0.7 ms with 4 lamps on an RTX 2060.");
            ImGui::SeparatorText("Quality");
            ImGui::SliderFloat("Distance", &v.MaxDistance, 5.0f, 500.0f, "%.0f m");
            ImGui::SliderInt("Steps", &v.Steps, 8, 96);
            ImGui::SetItemTooltip("Samples along each view ray (marched at half resolution)");
            ImGui::EndDisabled();
            ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Physics")) {
            if (ImGui::SliderFloat("Gravity", &m_Gravity, 0.0f, 30.0f, "%.2f m/s2")) m_Session->Physics().SetGravity(m_Gravity);
            ImGui::TextDisabled("Bodies: %u (they exist during Play)", m_Session->Physics().BodyCount());
        }

        if (ImGui::CollapsingHeader("Audio")) {
            AudioEngine& audio = m_Session->Audio();
            if (!audio.IsReady()) ImGui::TextDisabled("No audio device: sound is off");
            AudioMix mix = audio.GetMix();
            bool changed = false;
            auto row = [&](const char* label, const char* id, float& volume, bool& muted, uint32_t voices, bool showVoices) {
                ImGui::PushID(id);
                changed |= ImGui::Checkbox("##on", &muted);   // ticked = muted
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mute");
                ImGui::SameLine();
                ImGui::BeginDisabled(muted);
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
                float pct = volume * 100.0f;
                if (ImGui::SliderFloat(label, &pct, 0.0f, 100.0f, "%.0f%%")) { volume = pct / 100.0f; changed = true; }
                ImGui::EndDisabled();
                if (showVoices) { ImGui::SameLine(); ImGui::TextDisabled("%u", voices); }
                ImGui::PopID();
            };
            row("Master", "master", mix.Master, mix.MasterMuted, audio.VoiceCount(), true);
            for (int i = 0; i < kAudioBusCount; i++)
                row(AudioBusLabel((AudioBus)i), AudioBusName((AudioBus)i), mix.Volume[i], mix.Muted[i], audio.VoiceCount((AudioBus)i), true);
            if (ImGui::Checkbox("Binaural 3D sound (headphones)", &mix.Hrtf)) changed = true;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("3D sounds get a delay and a head-shadow filter per ear (a spherical head model),\n"
                                  "so they sound from left, right and behind on headphones. Players turn it on in the pause menu.");
            if (changed) {
                audio.SetMix(mix);
                if (m_PlayState != PlayState::Edit) m_PlayMix = mix;   // a change made here outlives Stop
            }
            ImGui::TextDisabled("Ticked = muted; numbers are sounds playing. Kept in %%APPDATA%%/MDB Engine/audio.json.");
            ImGui::TextDisabled("A built game keeps the player's own settings (pause menu > Settings).");
            ImGui::SeparatorText("Music");
            {
                auto& mu = m_Scene.Music;
                char buf[256];
                std::snprintf(buf, sizeof(buf), "%s", mu.Track.c_str());
                if (ImGui::InputText("Level music", buf, sizeof(buf))) mu.Track = buf;
                if (std::string dropped = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Sound, AssetBrowser::Kind::Other }); !dropped.empty()) mu.Track = dropped;
                ImGui::SetItemTooltip("Music/<name>.json (layers by intensity) or a sound; played on the next bar when Play starts.\n"
                                      "A level change to the same track keeps it going; \"\" = whatever plays keeps playing.");
                ImGui::SliderFloat("Start intensity", &mu.Intensity, 0.0f, 1.0f);
                ImGui::DragFloat("Cross-fade", &mu.Fade, 0.05f, 0.0f, 30.0f, "%.2f s");
                if (m_PlayState != PlayState::Edit) {
                    const MusicState s = audio.GetMusicState();
                    if (s.Track.empty()) ImGui::TextDisabled("No music playing");
                    else {
                        ImGui::TextDisabled("%s %s  bar %d, beat %d  (%.0f bpm)", s.Pending ? "Waiting:" : "Playing:", s.Track.c_str(),
                            s.Bar + 1, s.Beat % std::max(s.BeatsPerBar, 1) + 1, s.Bpm);
                        float in = s.IntensityTarget;
                        if (ImGui::SliderFloat("Intensity now", &in, 0.0f, 1.0f)) audio.SetMusicIntensity(in, 1.0f);
                        for (const MusicLayerState& l : s.Layers) {
                            ImGui::ProgressBar(l.Level, ImVec2(ImGui::GetContentRegionAvail().x * 0.55f, 0.0f), "");
                            ImGui::SameLine();
                            ImGui::TextUnformatted(l.Name.c_str());
                        }
                        if (ImGui::Button("Stop music")) audio.StopMusic(1.0f, MusicSync::Bar);
                    }
                }
            }
            if (m_PlayState != PlayState::Edit) {
                const auto slots = audio.ReverbSlots();
                if (!slots.empty()) {
                    ImGui::SeparatorText("Reverbs heard");
                    for (const AudioReverbSlot& s : slots) {
                        const bool alive = s.Zone != entt::null && m_Scene.Registry().valid(s.Zone);
                        ImGui::TextDisabled("%-20s %3.0f%%  room %.2f  wet %.2f", alive ? m_Scene.Registry().get<TagComponent>(s.Zone).Tag.c_str() : "(ringing out)",
                            s.Weight * 100.0f, s.Room, s.Wet);
                    }
                }
            }
        }

        if (ImGui::CollapsingHeader("Scripts")) {
            if (m_Session->Scripts().IsRunning()) {
                ImGui::Text("Running: %u", m_Session->Scripts().InstanceCount());
                ImGui::SameLine();
                if (ImGui::SmallButton("Reload (F5)")) m_ReloadScripts = true;
            }
            else ImGui::TextDisabled("Scripts load when Play starts");
            ImGui::TextDisabled("Errors appear in the Console");
        }
        ImGui::PopItemWidth();
        ImGui::End();
    }

    // ------------------------------------------------------------------ Console panel
    // Every log line (engine, game, scripts), with level filters, a search box and auto-scroll
    void DrawConsolePanel() {
        if (!ImGui::Begin("Console", &m_ShowConsole)) { ImGui::End(); return; }
        const uint64_t count = Engine::Log::HistoryCount();
        if (count != m_ConsoleSeen) { m_ConsoleLines = Engine::Log::History(); m_ConsoleSeen = count; }

        if (ImGui::Button("Clear")) { Engine::Log::ClearHistory(); m_ConsoleLines.clear(); }
        ImGui::SameLine();
        int infos = 0, warns = 0, errors = 0;
        for (const auto& l : m_ConsoleLines) (l.Level >= 4 ? errors : l.Level == 3 ? warns : infos)++;
        char label[48];
        std::snprintf(label, sizeof(label), "Info %d", infos);
        ImGui::Checkbox(label, &m_ConsoleInfo);
        ImGui::SameLine();
        std::snprintf(label, sizeof(label), "Warnings %d", warns);
        ImGui::Checkbox(label, &m_ConsoleWarn);
        ImGui::SameLine();
        std::snprintf(label, sizeof(label), "Errors %d", errors);
        ImGui::Checkbox(label, &m_ConsoleError);
        ImGui::SameLine();
        ImGui::Checkbox("Auto-scroll", &m_ConsoleAutoScroll);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##consolefilter", "Search", m_ConsoleFilter, sizeof(m_ConsoleFilter));
        ImGui::Separator();

        ImGui::BeginChild("##lines", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
        if (m_MonoFont) ImGui::PushFont(m_MonoFont);
        const std::string filter = Lower(m_ConsoleFilter);
        for (const auto& l : m_ConsoleLines) {
            if (l.Level >= 4 ? !m_ConsoleError : l.Level == 3 ? !m_ConsoleWarn : !m_ConsoleInfo) continue;
            if (!filter.empty() && Lower(l.Text).find(filter) == std::string::npos) continue;
            const ImVec4 col = l.Level >= 4 ? ImVec4(1.0f, 0.42f, 0.38f, 1.0f) : l.Level == 3 ? ImVec4(1.0f, 0.8f, 0.35f, 1.0f)
                : l.Logger == "GAME" ? ImVec4(0.85f, 0.87f, 0.9f, 1.0f) : ImVec4(0.6f, 0.63f, 0.68f, 1.0f);
            ImGui::TextDisabled("%s", l.Time.c_str());
            ImGui::SameLine();
            ImGui::TextColored(col, "%s", l.Text.c_str());
        }
        if (m_ConsoleAutoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f) ImGui::SetScrollHereY(1.0f);
        if (m_MonoFont) ImGui::PopFont();
        ImGui::EndChild();
        ImGui::End();
    }

    static std::string Lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        return s;
    }

    // ------------------------------------------------------------------ dialogs
    void DrawDialogs() {
        // Save As
        if (m_OpenSaveAs) { ImGui::OpenPopup("Save Scene As"); m_OpenSaveAs = false; }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (ImGui::BeginPopupModal("Save Scene As", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("File name in Assets/Scenes:");
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            ImGui::SetNextItemWidth(280.0f);
            const bool enter = ImGui::InputTextWithHint("##saveasname", "new_level", m_SaveAsName, sizeof(m_SaveAsName),
                ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::BeginDisabled(m_SaveAsName[0] == '\0');
            if (ImGui::Button("Save", ImVec2(120, 0)) || (enter && m_SaveAsName[0] != '\0')) {
                std::string name = m_SaveAsName;
                if (std::filesystem::path(name).extension() != ".json") name += ".json";
                if (SaveScene(name)) { m_SceneFile = name; m_SaveAsName[0] = '\0'; }
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }

        // About
        if (m_OpenCrashNotice) { ImGui::OpenPopup("Crashed last time"); m_OpenCrashNotice = false; }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (ImGui::BeginPopupModal("Crashed last time", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("The editor stopped unexpectedly last time. A report was saved:");
            ImGui::TextDisabled("%s", m_PreviousCrash.c_str());
            for (const auto& r : Engine::CrashHandler::Reports())
                if (r.Text == m_PreviousCrash) { ImGui::TextWrapped("%s", r.Reason.c_str()); break; }
            if (ImGui::Button("Show the report", ImVec2(160, 0))) { Platform::ShowInExplorer(m_PreviousCrash); ImGui::CloseCurrentPopup(); }
            ImGui::SameLine();
            if (ImGui::Button("Close", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (m_OpenAbout) { ImGui::OpenPopup("About MDB Engine"); m_OpenAbout = false; }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (ImGui::BeginPopupModal("About MDB Engine", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("MDB Engine editor");
            ImGui::TextDisabled("C++20, OpenGL 4.5, EnTT, Jolt Physics, Lua 5.4, miniaudio, Dear ImGui");
            ImGui::TextDisabled("%s (%s)", Engine::Gfx::DeviceName().c_str(), Engine::Gfx::IsVulkan() ? "Vulkan" : "OpenGL");
            if (ImGui::Button("Close", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }

        // Controls (a normal window, so it can stay open while working)
        if (m_ShowControls) {
            ImGui::SetNextWindowSize(ImVec2(440, 0), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
            if (ImGui::Begin("Controls", &m_ShowControls, ImGuiWindowFlags_NoDocking)) {
                auto row = [](const char* keys, const char* what) {
                    ImGui::TextUnformatted(keys);
                    ImGui::SameLine(170.0f);
                    ImGui::TextDisabled("%s", what);
                };
                ImGui::SeparatorText("Viewport camera");
                row("Alt + Left drag", "Orbit");
                row("Alt + Middle drag", "Pan");
                row("Alt + Right drag / wheel", "Zoom");
                row("F", "Frame the selection");
                row("Model preview", "The same (Alt optional); F frames the model or fitted bone");
                row("1 / 2 / 3 / 4", "Wireframe / Solid / Textured / Rendered");
                ImGui::SeparatorText("Tools");
                row("Q / W / E / R", "Select / Move / Rotate / Scale");
                row("N", "Spawn a cube");
                row("Del", "Delete the selection");
                row("Ctrl / Shift + click", "Add to or remove from the selection");
                row("Drag on the scene", "Box select (Ctrl / Shift: add)");
                row("Shift + click (Hierarchy)", "Select a range of rows");
                row("H / Alt + H", "Hide the selection in the Viewport (again: show) / show everything");
                row("Ctrl+G / Ctrl+A", "Group the selection / Select all");
                ImGui::SeparatorText("Edit");
                row("Ctrl+Z / Ctrl+Y", "Undo / Redo");
                row("Ctrl+D", "Duplicate");
                row("Ctrl+N / Ctrl+S", "New scene / Save");
                row("Ctrl+Shift+S", "Save as");
                ImGui::SeparatorText("Play");
                row("Ctrl+P", "Play / Stop");
                row("T", "Throw a ball (while playing)");
                row("F5", "Reload shaders (and scripts while playing)");
                ImGui::SeparatorText("Window");
                row("F1", "Hide the panels");
                row("F11", "Full screen on / off");
                row("Esc", "Stop Play, or quit");
            }
            ImGui::End();
        }
    }

    // ------------------------------------------------------------------ new scene
    void RequestNewScene() {
        if (!m_Stages.empty()) { LOG_WARN("Leave prefab mode before starting a new scene"); return; }
        if (m_History.IsDirty()) m_Confirm = ConfirmAction::New;
        else m_PendingNewScene = true;
    }

    // An empty level: a sun and a floor. Settings (sky, post...) are kept as they are.
    void NewScene() {
        using namespace Engine;
        m_Scene.Clear();
        m_Selected = entt::null;
        m_Spawned.clear();
        {
            Entity e = m_Scene.CreateEntity("Sun");
            auto& t = e.Get<TransformComponent>();
            t.Position = glm::vec3(0.0f, 6.0f, 0.0f);
            t.Rotation = glm::vec3(-0.9f, 0.5f, 0.0f);
            e.Add<DirectionalLightComponent>();       // shown in the editor as arrows, never rendered
        }
        m_Renderer->VolFog = Engine::VolumetricFogSettings{};   // a new scene has no fog (not the last scene's)
        m_Scene.Lod = Engine::Scene::LodSettings{};             // nor its level-of-detail scale
        m_Scene.Reflections = Engine::Scene::ReflectionSettings{};
        m_Scene.CameraFx = Engine::Scene::CameraEffectSettings{};
        m_Scene.PostShaders.clear();
        m_Scene.Sky = Engine::SkySettings{};
        m_Scene.Map = Engine::Scene::MapSettings{};
        m_Scene.Music = Engine::Scene::MusicSettings{};
        m_Scene.NavMeshConfig = Engine::NavMeshSettings{};
        {
            Entity e = m_Scene.CreateEntity("Floor");
            e.Get<TransformComponent>().Position = glm::vec3(0.0f, -1.0f, 0.0f);
            auto& mr = e.Add<MeshRendererComponent>();
            mr.Geometry = m_Plane;
            SetLook(mr, "Floor", glm::vec3(0.8f), 0.85f, 0.0f, glm::vec3(0.0f), "checker");
            mr.Static = true;
            auto& rb = e.Add<RigidBodyComponent>();
            rb.Type = BodyType::Static;
            rb.Size = glm::vec3(12.0f, 1.0f, 12.0f);
            rb.Center = glm::vec3(0.0f, -0.5f, 0.0f);
        }
        m_SceneFile = "untitled.json";
        m_History.Reset(m_Scene, m_Selected, m_Resources->Registry());
        LOG_INFO("New scene (File > Save As to name it)");
    }

    // ------------------------------------------------------------------ assets (the Assets panel's actions)
    // A model file on a Mesh Renderer: 2 m across, standing on the entity's origin, its own materials
    bool AssignModel(Engine::MeshRendererComponent& mr, const std::string& path) {
        auto model = m_Resources->LoadModel(path);
        if (!model) { LOG_WARN("Can't load the model {}", path); return false; }
        DropFileLods(mr);
        mr.Geometry = model;
        mr.LocalOffset = model->GetPlacementMatrix(2.0f);
        mr.UseModelMaterials = model->HasTexturedMaterials();
        if (model->HasVertexWind() && mr.Wind == 0.0f) mr.Wind = 1.0f;   // vegetation with painted wind weights sways
        if (Engine::AssignModelLods(mr, *model))           // the file has its own levels of detail
            LOG_INFO("{}: {} level(s) of detail from the file, from {:.1f} m", path, model->LodCount(), mr.Lods.front().Distance);
        return true;
    }

    // Before the main geometry changes: remove the levels that are the old model file's own (#lod<k>), which belong
    // with it. Levels picked by hand (other files, shapes) stay.
    static void DropFileLods(Engine::MeshRendererComponent& mr) {
        const auto* old = dynamic_cast<const Engine::Model*>(mr.Geometry.get());
        if (!old || old->LodCount() == 0) return;
        std::erase_if(mr.Lods, [&](const Engine::MeshLod& l) {
            for (uint32_t k = 1; k <= old->LodCount(); k++) if (l.Geometry == old->Lod(k)) return true;
            return false;
        });
        mr.LodLevel = 0;
    }

    // Model files under Assets/Models, subfolders included, as "Models/..." (the Geometry pickers), sorted
    // The look of an object the editor builds: a material file with these values (an existing one under
    // Materials/Generated with the same values, else a new one named after `name`), in every part's slot
    void SetLook(Engine::MeshRendererComponent& mr, const std::string& name, const glm::vec3& color, float roughness = 0.5f,
                 float metallic = 0.0f, const glm::vec3& emissive = glm::vec3(0.0f), const std::string& albedoMap = "") {
        Engine::MaterialDesc d;
        d.Color = color;
        d.Roughness = roughness;
        d.Metallic = metallic;
        d.Emissive = emissive;
        d.AlbedoMap = albedoMap;
        Engine::MaterialSlot slot;
        slot.Path = m_Resources->MaterialForLook(name, d);
        if (slot.Path.empty()) return;
        slot.Asset = m_Resources->LoadMaterial(slot.Path);
        mr.Materials.assign(mr.Geometry ? std::max<size_t>(mr.Geometry->SubmeshCount(), 1) : 1, slot);
    }

    // Every material file (.mat) under Assets, any folder
    std::vector<std::string> ListMaterialFiles() const {
        std::error_code ec;
        std::vector<std::string> files;
        const std::filesystem::path assets = std::filesystem::u8path(Projects::Current().AssetDir());
        for (auto it = std::filesystem::recursive_directory_iterator(assets, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            std::string ext = it->path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            if (ext != ".mat") continue;
            const auto rel = std::filesystem::relative(it->path(), assets, ec).generic_u8string();
            files.emplace_back(rel.begin(), rel.end());
        }
        std::sort(files.begin(), files.end());
        return files;
    }

    // A material file picker (combo + drop from Assets + Edit). True when the path changed.
    bool MaterialFilePicker(const char* label, Engine::MaterialSlot& slot, const char* empty = "(none)") {
        bool changed = false;
        ImGui::PushID(label);
        const float editW = ImGui::CalcTextSize("Edit").x + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x;
        ImGui::SetNextItemWidth(ImGui::CalcItemWidth() - (slot.Path.empty() ? 0.0f : editW));
        const bool missing = slot.Asset && slot.Asset->Missing;
        if (missing) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
        if (ImGui::BeginCombo("##mat", slot.Path.empty() ? empty : slot.Path.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (missing) ImGui::PopStyleColor();
            if (ImGui::Selectable(empty, slot.Path.empty())) { slot = {}; changed = true; }
            const auto files = ListMaterialFiles();
            if (files.empty()) ImGui::TextDisabled("No .mat files (Assets: right-click > New Material)");
            for (const auto& file : files)
                if (ImGui::Selectable(file.c_str(), file == slot.Path)) { slot.Path = file; changed = true; }
            ImGui::EndCombo();
        }
        else if (missing) ImGui::PopStyleColor();
        if (missing) ImGui::SetItemTooltip("No such file: drawn magenta");
        if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Material }); !drop.empty()) { slot.Path = drop; changed = true; }
        if (changed) slot.Asset = slot.Path.empty() ? nullptr : m_Resources->LoadMaterial(slot.Path);
        if (!slot.Path.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("Edit")) { m_MaterialEditor.Open(slot.Path); m_ShowMaterialEditor = true; ImGui::SetWindowFocus("Material Editor"); }
        }
        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::TextUnformatted(label);
        ImGui::PopID();
        return changed;
    }

    // Inspector > Mesh Renderer > Materials: the look, a material file per part (a model's submeshes; a shape has one).
    // An empty slot draws with the model's own material (Use model materials) or the built-in Default.
    void DrawMaterialSlots(Engine::Entity e, Engine::MeshRendererComponent& mr) {
        using namespace Engine;
        if (!mr.Geometry) return;
        const uint32_t parts = std::max(mr.Geometry->SubmeshCount(), 1u);
        ImGui::SeparatorText("Materials");
        ImGui::SetItemTooltip("Material files (.mat) give this object its look, one per part. Drop a material from Assets on a\n"
            "slot, or on the object in the Viewport (every part). Edit opens it in the Material Editor.");
        bool changed = false;
        if (mr.Materials.size() < parts) mr.Materials.resize(parts);
        for (uint32_t i = 0; i < parts; i++) {
            std::string label = parts == 1 ? std::string("Material") : "Part " + std::to_string(i);
            const Material* own = mr.UseModelMaterials ? mr.Geometry->GetSubmeshMaterial(i) : nullptr;
            if (parts > 1 && own && !own->Name.empty()) label += " (" + own->Name + ")";
            changed |= MaterialFilePicker(label.c_str(), mr.Materials[i], own ? "(the model's own)" : "(Default)");
            if (mr.Materials[i].Path.empty()) {
                ImGui::SameLine();
                ImGui::PushID((int)i);
                if (ImGui::SmallButton("Make")) { MakeMaterialFromPart(e, mr, i); changed = true; }
                ImGui::SetItemTooltip("Save this part's current look as a new material file (Assets/Materials) and use it");
                ImGui::PopID();
            }
        }
        if (parts > 1 && !mr.Materials.empty() && !mr.Materials[0].Path.empty() && ImGui::SmallButton("Use part 0's for every part")) {
            for (auto& s : mr.Materials) s = mr.Materials[0];
            changed = true;
        }
        if (mr.Geometry->GetSubmeshMaterial(0)) {
            if (ImGui::Checkbox("Use model materials", &mr.UseModelMaterials)) changed = true;
            ImGui::SetItemTooltip("Parts without a material file use the model file's own materials (else the Default)");
        }
        // Values a script set on this object (MeshOverrides): shown, not edited here
        if (mr.Overrides.Any()) {
            std::string what;
            if (mr.Overrides.Color) what += "colour ";
            if (mr.Overrides.Emissive) what += "emissive ";
            if (mr.Overrides.Metallic) what += "metallic ";
            if (mr.Overrides.Roughness) what += "roughness ";
            ImGui::TextDisabled("Overrides: %s", what.c_str());
            ImGui::SetItemTooltip("Per-object values on top of the material, set by a script (e.mesh.color = ...) or an older\n"
                                  "scene. Change the look with a material instead; Clear removes them.");
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear##overrides")) { mr.Overrides = {}; changed = true; }
        }
        // Trailing empty slots aren't kept, so an untouched object keeps no list
        while (!mr.Materials.empty() && mr.Materials.back().Path.empty()) mr.Materials.pop_back();
        if (changed) m_MaybeChanged = true;
    }

    // A new material file with a part's current look (its material, with any overrides baked in)
    void MakeMaterialFromPart(Engine::Entity e, Engine::MeshRendererComponent& mr, uint32_t part) {
        using namespace Engine;
        const Material& mat = PartMaterialOf(mr, part);
        MaterialDesc d;
        d.Color = mr.Overrides.Color.value_or(mat.Color);
        d.Metallic = mr.Overrides.Metallic.value_or(mat.Metallic);
        d.Roughness = mr.Overrides.Roughness.value_or(mat.Roughness);
        d.Emissive = mr.Overrides.Emissive.value_or(mat.EmissiveColor);
        d.Specular = mat.Specular; d.Unlit = mat.Unlit; d.CastShadows = mat.CastShadows;
        d.Mode = mat.Mode; d.Alpha = mat.Alpha; d.AlphaCutoff = mat.AlphaCutoff; d.DoubleSided = mat.DoubleSided;
        // A safe file name from the entity's name
        std::string base = e.Get<TagComponent>().Tag;
        for (char& c : base) if (!std::isalnum((unsigned char)c) && c != '_' && c != '-') c = '_';
        if (base.empty()) base = "Material";
        if (mr.Geometry->SubmeshCount() > 1) base += "_" + std::to_string(part);
        std::string path;
        for (int n = 0; n < 1000; n++) {
            path = "Materials/" + base + (n ? "_" + std::to_string(n) : "") + ".mat";
            std::error_code ec;
            if (!std::filesystem::exists(std::filesystem::u8path(Projects::Current().AssetDir() + path), ec)) break;
        }
        std::string error;
        if (!m_Resources->SaveMaterial(path, MaterialDescToJson(d), &error)) { LOG_ERROR("Make material: {}", error); return; }
        mr.Materials.resize(std::max<size_t>(mr.Materials.size(), part + 1));
        mr.Materials[part].Path = path;
        mr.Materials[part].Asset = m_Resources->LoadMaterial(path);
        mr.Overrides = {};                            // baked into the file
        LOG_INFO("Made {}{}", path, mat.Albedo || mat.Normal ? " (texture maps embedded in a model file are not copied)" : "");
    }

    std::vector<std::string> ListModelFiles() const {
        std::error_code ec;
        std::vector<std::string> files;
        const std::filesystem::path assets = std::filesystem::u8path(Projects::Current().AssetDir());
        for (auto it = std::filesystem::recursive_directory_iterator(assets / "Models", ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            std::string ext = it->path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            if (ext != ".glb" && ext != ".gltf" && ext != ".fbx" && ext != ".obj") continue;
            const auto rel = std::filesystem::relative(it->path(), assets, ec).generic_u8string();
            files.emplace_back(rel.begin(), rel.end());
        }
        std::sort(files.begin(), files.end());
        return files;
    }

    // A geometry picker for a level of detail: the built-in shapes and every model file under Assets/Models (listed
    // when opened), or a model dropped from Assets. Unlike the main Geometry it leaves the LocalOffset alone: a level
    // is drawn in the main geometry's place and size. True when it changed.
    // owner: the main geometry; when it is a model file with levels of detail inside, those are listed first.
    bool LodGeometryCombo(const char* id, std::shared_ptr<Engine::Renderable>& geometry, const Engine::Renderable* owner) {
        const auto registry = m_Resources->Registry();
        std::string current = registry.GeometryName(geometry);
        if (current.rfind("model:", 0) == 0) current = current.substr(6);
        bool changed = false;
        std::string preview = current.empty() ? "(missing)" : current;
        if (geometry) preview += "  (" + std::to_string(geometry->TriangleCount()) + " triangles)";
        if (ImGui::BeginCombo(id, preview.c_str())) {
            if (const auto* model = dynamic_cast<const Engine::Model*>(owner); model && !model->SimplifiedLevels().empty()) {
                ImGui::TextDisabled("Simplified from the main model");
                for (auto it = model->SimplifiedLevels().rbegin(); it != model->SimplifiedLevels().rend(); ++it) {
                    if (!it->second) continue;
                    char label[64];
                    std::snprintf(label, sizeof label, "%d%%  (%u triangles)", it->first, it->second->TriangleCount());
                    if (ImGui::Selectable(label, geometry == it->second)) { geometry = it->second; changed = true; }
                }
                ImGui::Separator();
            }
            if (const auto* model = dynamic_cast<const Engine::Model*>(owner); model && model->LodCount() > 0) {
                ImGui::TextDisabled("Levels inside the main model's file");
                for (uint32_t k = 1; k <= model->LodCount(); k++) {
                    const auto& level = model->Lod(k);
                    char label[64];
                    std::snprintf(label, sizeof label, "LOD %u  (%u triangles)", k, level->TriangleCount());
                    if (ImGui::Selectable(label, geometry == level)) { geometry = level; changed = true; }
                }
                ImGui::Separator();
            }
            for (const char* builtin : { "cube", "sphere", "plane", "grid", "capsule", "cylinder", "cone" })
                if (ImGui::Selectable(builtin, current == builtin)) { geometry = registry.FindGeometry(builtin); changed = true; }
            ImGui::Separator();
            for (const auto& file : ListModelFiles()) {
                if (!ImGui::Selectable(file.c_str(), current == file)) continue;
                if (auto model = m_Resources->LoadModel(file)) { geometry = model; changed = true; }
                else LOG_WARN("Can't load the model {}", file);
            }
            ImGui::EndCombo();
        }
        if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Model }); !drop.empty()) {
            if (auto model = m_Resources->LoadModel(drop)) { geometry = model; changed = true; }
            else LOG_WARN("Can't load the model {}", drop);
        }
        return changed;
    }
    // Inspector > Mesh Renderer > Levels of detail
    // Inspector > Mesh Renderer > Blend shapes: a slider per morph target of the model (the weight added: BlendShapes),
    // with the weight drawn now beside it (the animation's + this + lip sync)
    void DrawBlendShapes(Engine::Entity e, Engine::MeshRendererComponent& mr) {
        const Engine::Model* model = dynamic_cast<const Engine::Model*>(mr.Geometry.get());
        if (!model || model->MorphCount() == 0) return;
        if (!ImGui::TreeNode("Blend shapes")) return;
        std::vector<float> now;
        m_Scene.BlendShapeWeights(e.GetHandle(), mr, now);
        const auto& names = model->MorphNames();
        for (size_t i = 0; i < names.size(); i++) {
            auto it = std::find_if(mr.BlendShapes.begin(), mr.BlendShapes.end(), [&](const auto& p) { return p.first == names[i]; });
            float w = it != mr.BlendShapes.end() ? it->second : 0.0f;
            ImGui::PushID((int)i);
            ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - 150.0f, 80.0f));
            if (ImGui::SliderFloat(names[i].c_str(), &w, -1.0f, 1.0f, "%.2f")) {
                if (w == 0.0f) { if (it != mr.BlendShapes.end()) mr.BlendShapes.erase(it); }
                else if (it != mr.BlendShapes.end()) it->second = w;
                else mr.BlendShapes.emplace_back(names[i], w);
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {     // right-click: back to 0
                auto at = std::find_if(mr.BlendShapes.begin(), mr.BlendShapes.end(), [&](const auto& p) { return p.first == names[i]; });
                if (at != mr.BlendShapes.end()) mr.BlendShapes.erase(at);
            }
            ImGui::SetItemTooltip("Added to the weight the animation gives (else the file's default %.2f); right-click: 0",
                model->MorphDefault((int)i));
            ImGui::SameLine();
            ImGui::TextDisabled("now %.2f", i < now.size() ? now[i] : 0.0f);
            ImGui::PopID();
        }
        if (!mr.BlendShapes.empty() && ImGui::SmallButton("Reset all")) mr.BlendShapes.clear();
        ImGui::TreePop();
    }

    // Inspector > Mesh Renderer > Levels of detail
    void DrawLodSettings(Engine::MeshRendererComponent& mr) {
        using namespace Engine;
        char label[64];
        if (mr.Lods.empty() && mr.CullDistance <= 0.0f && mr.ImpostorDistance <= 0.0f) std::snprintf(label, sizeof label, "Levels of detail###lods");
        else std::snprintf(label, sizeof label, "Levels of detail (%zu%s)###lods", mr.Lods.size(), mr.CullDistance > 0.0f ? ", culled" : "");
        if (!ImGui::TreeNode(label)) return;
        ImGui::TextDisabled("Coarser geometry from a distance (camera to the object's middle,\n"
            "at a 60 degree lens, x Scene Settings > Levels of Detail scale)");

        int remove = -1;
        bool sort = false;
        const float distWidth = 90.0f;
        ImGui::TextDisabled("0");
        ImGui::SameLine(30.0f);
        ImGui::Text("main geometry  (%u triangles)", mr.Geometry ? mr.Geometry->TriangleCount() : 0u);
        if (mr.LodLevel == 0) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "drawn"); }
        for (size_t i = 0; i < mr.Lods.size(); i++) {
            MeshLod& l = mr.Lods[i];
            ImGui::PushID((int)i);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%zu", i + 1);
            ImGui::SameLine(30.0f);
            ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - distWidth - 70.0f, 80.0f));
            if (LodGeometryCombo("##geo", l.Geometry, mr.Geometry.get())) mr.LodLevel = 0;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(distWidth);
            ImGui::DragFloat("##dist", &l.Distance, 0.1f, 0.0f, 10000.0f, "from %.1f m");
            l.Distance = std::max(l.Distance, 0.0f);
            if (ImGui::IsItemDeactivatedAfterEdit()) sort = true;   // not while dragging: rows would swap under the mouse
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) remove = (int)i;
            ImGui::SetItemTooltip("Remove this level");
            if (mr.LodLevel == i + 1) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "drawn"); }
            // Skinned: a level is posed with the main model's bones (Scene::BuildDrawList keeps the main one otherwise)
            if (const Model* main = dynamic_cast<const Model*>(mr.Geometry.get()); main && main->IsSkinned()) {
                const Model* m = dynamic_cast<const Model*>(l.Geometry.get());
                if (!m || !m->IsSkinned() || m->BoneCount() != main->BoneCount())
                    ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "    Not skinned with the same %u bones: the main model is drawn instead", main->BoneCount());
            }
            if (!l.Geometry) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "    No geometry: the level before is drawn");
            ImGui::PopID();
        }
        if (remove >= 0) { mr.Lods.erase(mr.Lods.begin() + remove); mr.LodLevel = 0; }
        if (sort) SortLods(mr);

        // A model file with its own levels inside: one click puts them all in (with distances from its size)
        const Model* fileModel = dynamic_cast<const Model*>(mr.Geometry.get());
        if (fileModel && fileModel->LodCount() > 0) {
            bool same = mr.Lods.size() == fileModel->LodCount();
            for (uint32_t k = 1; same && k <= fileModel->LodCount(); k++) same = mr.Lods[k - 1].Geometry == fileModel->Lod(k);
            if (!same) {
                char use[64];
                std::snprintf(use, sizeof use, "Use the file's %u level(s)", fileModel->LodCount());
                if (ImGui::Button(use)) AssignModelLods(mr, *fileModel);
                ImGui::SetItemTooltip("The model file has levels of detail inside (nodes named _LOD1, _LOD2 ...):\n"
                    "replace this list with them, at distances from the model's size");
            }
            else if (ImGui::SmallButton("Reset distances")) AssignModelLods(mr, *fileModel);
        }

        // Generated levels: the main model simplified (Model::Simplified, "model:<path>#simplify<percent>")
        if (const std::string name = m_Resources->Registry().GeometryName(mr.Geometry); fileModel && name.find('#') == std::string::npos) {
            ImGui::SetNextItemWidth(70.0f);
            ImGui::SliderInt("##genlevels", &m_GenLodLevels, 1, 4, "%d levels");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90.0f);
            ImGui::SliderFloat("##genratio", &m_GenLodRatio, 0.1f, 0.9f, "x %.2f each");
            ImGui::SetItemTooltip("Each level keeps this share of the triangles of the one before");
            ImGui::SameLine();
            if (ImGui::Button("Generate levels")) {
                std::vector<std::shared_ptr<Renderable>> made;
                std::string list;
                for (int p : GeneratedLodPercents(m_GenLodLevels, m_GenLodRatio))
                    if (auto g = m_Resources->Registry().FindGeometry(name + "#simplify" + std::to_string(p))) {
                        made.push_back(g);
                        list += (list.empty() ? "" : ", ") + std::to_string(g->TriangleCount());
                    }
                if (AssignGeneratedLods(mr, *mr.Geometry, made))
                    LOG_INFO("{}: {} generated level(s) of detail ({} -> {} triangles)", name.substr(6), made.size(), mr.Geometry->TriangleCount(), list);
                else LOG_WARN("{}: nothing to simplify", name.substr(6));
            }
            ImGui::SetItemTooltip("Replace this list with simplified copies of the model (made once per run, kept in memory),\n"
                "at distances from the model's size. Seams, creases and the edges between parts are kept.");
        }

        if (ImGui::Button("+ Add level")) {
            // Starts as a copy of the last level, twice as far out (pick its geometry next): the file's next level if it has one
            MeshLod l;
            l.Geometry = mr.Lods.empty() ? mr.Geometry : mr.Lods.back().Geometry;
            if (fileModel && mr.Lods.size() < fileModel->LodCount()) l.Geometry = fileModel->Lod((uint32_t)mr.Lods.size() + 1);
            l.Distance = mr.Lods.empty() ? 20.0f : std::max(mr.Lods.back().Distance * 2.0f, 1.0f);
            mr.Lods.push_back(l);
        }
        ImGui::SetItemTooltip("A level uses the same LocalOffset as the main geometry, so make model levels\n"
            "in the same units and pivot as the main model (e.g. exported from the same Blender file).\n"
            "Colour, alpha and the rest are shared; with model materials each level uses its own file's.");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - 110.0f, 80.0f));
        ImGui::DragFloat("Cull distance", &mr.CullDistance, 0.5f, 0.0f, 10000.0f, mr.CullDistance > 0.0f ? "%.1f m" : "never");
        mr.CullDistance = std::max(mr.CullDistance, 0.0f);
        ImGui::SetItemTooltip("Beyond this distance nothing is drawn, not even its shadow (0 = never)");
        if (mr.CullDistance > 0.0f && mr.LodLevel == mr.Lods.size() + 1)
            ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "Culled: beyond the cull distance");
        ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - 110.0f, 80.0f));
        ImGui::DragFloat("Impostor from", &mr.ImpostorDistance, 0.5f, 0.0f, 10000.0f, mr.ImpostorDistance > 0.0f ? "%.1f m" : "never");
        mr.ImpostorDistance = std::max(mr.ImpostorDistance, 0.0f);
        ImGui::SetItemTooltip("Beyond this distance the object is one camera-facing card: its main geometry baked\n"
            "from 8 x 8 directions over the upper half (a few ms the first time). Shadows use the card too.\n"
            "0 = never. Not for skinned models; a selected object is always drawn whole.");
        if (mr.ImpostorShown) ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "Drawn as its impostor");
        if (mr.Static && (!mr.Lods.empty() || mr.CullDistance > 0.0f || mr.ImpostorDistance > 0.0f))
            ImGui::TextDisabled("Static, but not merged at Play: levels are picked every frame");
        ImGui::TreePop();
    }

    // Put a model or prefab into the scene at a world position (as a child of `parent` if given)
    // A kit piece (a model whose folder has kit.json): placed at its own size, snapped to the 0.5 m grid
    static bool IsKitPiece(Engine::Entity e) {
        if (!e.Has<Engine::MeshRendererComponent>()) return false;
        const auto* model = dynamic_cast<const Engine::Model*>(e.Get<Engine::MeshRendererComponent>().Geometry.get());
        return model && model->NativeSize;
    }

    // An instance of a model or prefab at the origin, unparented and not selected (PlaceAsset, the Scatter brush).
    // A kit piece becomes still level geometry: Static, with a static mesh body.
    Engine::Entity CreateAsset(const std::string& path) {
        using namespace Engine;
        Entity e;
        if (AssetBrowser::KindOf(path) == AssetBrowser::Kind::Prefab) {
            e = m_Session->Prefabs().Instantiate(m_Scene, path);
            if (!e) { LOG_WARN("Can't load the prefab {}", path); return {}; }
        }
        else {
            e = m_Scene.CreateEntity(std::filesystem::path(path).stem().string());
            auto& mr = e.Add<MeshRendererComponent>();
            if (!AssignModel(mr, path)) { m_Scene.DestroyEntity(e); return {}; }
            // An animated model gets an Animator playing its first clip
            if (const auto* model = dynamic_cast<const Model*>(mr.Geometry.get()); model && model->IsSkinned()) {
                auto& an = e.Add<AnimatorComponent>();
                if (!model->AnimationNames().empty()) an.Clip = model->AnimationNames().front();
            }
        }
        if (IsKitPiece(e)) {
            e.Get<MeshRendererComponent>().Static = true;
            if (!e.Has<RigidBodyComponent>()) {
                auto& rb = e.Add<RigidBodyComponent>();
                rb.Type = BodyType::Static;
                rb.Shape = ColliderShape::Mesh;
            }
        }
        return e;
    }

    void PlaceAsset(const std::string& path, const glm::vec3& position, entt::entity parent = entt::null) {
        using namespace Engine;
        Entity e = CreateAsset(path);
        if (!e) return;
        glm::vec3 at = position;
        if (IsKitPiece(e)) {
            at.x = std::round(at.x * 2.0f) * 0.5f;
            at.z = std::round(at.z * 2.0f) * 0.5f;
        }
        m_Scene.SetWorldPosition(e.GetHandle(), at);
        if (parent != entt::null && m_Scene.Registry().valid(parent)) m_Scene.SetParent(e.GetHandle(), parent, true);
        m_Selected = e.GetHandle();
        m_MaybeChanged = true;
    }

    // A texture, script or sound dropped on an entity
    void ApplyAssetToEntity(const std::string& path, entt::entity target) {
        using namespace Engine;
        if (target == entt::null || !m_Scene.Registry().valid(target)) return;
        Entity e(target, &m_Scene);
        const std::string& name = e.Get<TagComponent>().Tag;
        switch (AssetBrowser::KindOf(path)) {
        case AssetBrowser::Kind::Texture:
            if (!e.Has<MeshRendererComponent>()) { LOG_WARN("{} has no Mesh Renderer to put {} on", name, path); return; }
            if (auto tex = m_Resources->LoadTexture(path)) {
                auto& mr = e.Get<MeshRendererComponent>();
                (void)tex;
                LOG_WARN("{}: a texture goes into a material now. Drop a material (.mat) on it, or Inspector > Mesh Renderer > Materials > Make, then set the map", name);
                return;
                LOG_INFO("{}: texture {}", name, path);
            }
            break;
        case AssetBrowser::Kind::Material: {
            if (!e.Has<MeshRendererComponent>()) {
                if (e.Has<TerrainComponent>()) LOG_WARN("{}: set a material on a layer in Inspector > Terrain > Layers", name);
                else LOG_WARN("{} has no Mesh Renderer to put {} on", name, path);
                return;
            }
            auto& mr = e.Get<MeshRendererComponent>();
            MaterialSlot slot;
            slot.Path = path;
            slot.Asset = m_Resources->LoadMaterial(path);
            mr.Materials.assign(mr.Geometry ? std::max<size_t>(mr.Geometry->SubmeshCount(), 1) : 1, slot);   // every part
            LOG_INFO("{}: material {}", name, path);
            break;
        }
        case AssetBrowser::Kind::Script:
        case AssetBrowser::Kind::VisualScript:
            if (e.Has<ScriptComponent>()) e.Get<ScriptComponent>().Path = path;
            else e.Add<ScriptComponent>().Path = path;
            LOG_INFO("{}: script {}", name, path);
            break;
        case AssetBrowser::Kind::Sound:
            if (e.Has<AudioSourceComponent>()) e.Get<AudioSourceComponent>().Clip = path;
            else e.Add<AudioSourceComponent>().Clip = path;
            LOG_INFO("{}: sound {}", name, path);
            break;
        default: return;
        }
        m_Selected = target;
        m_MaybeChanged = true;
    }

    // ------------------------------------------------------------ renamed / moved assets (AssetReferences)
    // "" if the files may move now, else why not
    std::string CanMoveAssets(const AssetRefs::Plan& plan) {
        if (m_PlayState != PlayState::Edit) return "Stop Play first: the running game is using these files.";
        if (!m_Stages.empty()) return "Leave prefab mode first (the breadcrumb above the Viewport): the scene below it is put away.";
        const auto& moves = plan.Moves;
        auto touched = [&](const std::string& path) {                 // moved, or its contents rewritten
            if (path.empty()) return false;
            if (plan.MoveFiles && AssetRefs::MovedPath(path, moves)) return true;
            return std::find(plan.ChangedFiles.begin(), plan.ChangedFiles.end(), "Assets/" + path) != plan.ChangedFiles.end();
        };
        if (plan.MoveFiles)
            for (const char* fixed : { Engine::GameDatabase::kPath, Engine::InputMap::kPath, Engine::QuestBook::kPath })
                if (AssetRefs::MovedPath(fixed, moves)) return std::string("The engine reads Assets/") + fixed + " at that path: it can't move.";
        if (plan.MoveFiles)
            if (auto to = AssetRefs::MovedPath("Scenes/" + m_SceneFile, moves); to && to->rfind("Scenes/", 0) != 0)
                return "The open scene must stay in Assets/Scenes.";
        struct Open { const char* Window; std::string Path; bool Dirty; };
        const Open open[] = {
            { "Material Editor", m_MaterialEditor.Path(), m_MaterialEditor.IsDirty() },
            { "Shader Graph Editor", m_ShaderGraph.Path(), m_ShaderGraph.IsDirty() },
            { "Visual Script Editor", m_VisualScript.Path(), m_VisualScript.IsDirty() },
            { "Dialogue Editor", m_Dialogue.Path(), m_Dialogue.IsDirty() },
            { "AnimGraph Editor", m_AnimGraph.Path(), m_AnimGraph.IsDirty() },
            { "Behavior Tree Editor", m_BehaviorTree.Path(), m_BehaviorTree.IsDirty() },
            { "UI Editor", m_UIEditor.Path(), m_UIEditor.IsDirty() },
            { "Sequencer", m_Sequencer.Path(), m_Sequencer.IsDirty() },
            { "Database window", Engine::GameDatabase::kPath, m_Database.IsDirty() },
            { "Quests window", Engine::QuestBook::kPath, m_Quests.IsDirty() },
        };
        for (const Open& o : open)
            if (o.Dirty && touched(o.Path))
                return std::string("Save or revert ") + o.Path + " in the " + o.Window + " first: it has unsaved changes.";
        return {};
    }

    // After the files moved and their references were rewritten: bring what is in memory along
    void AssetsMoved(const AssetRefs::Plan& plan) {
        const auto& moves = plan.Moves;
        auto changed = [&](const std::string& path) {
            return std::find(plan.ChangedFiles.begin(), plan.ChangedFiles.end(), "Assets/" + path) != plan.ChangedFiles.end();
        };
        // Caches: the same objects under the new names (meshes and textures held by pointer are then saved with them)
        m_Resources->RenameAssets([&](const std::string& p) { return AssetRefs::MovedPath(p, moves); });

        // The paths the open scene keeps as text, in the scene and in every undo state
        auto patch = [&](std::string& path, Engine::MaterialSlot* slot) {
            auto to = AssetRefs::MovedReference(path, moves);
            if (!to) return;
            path = *to;
            if (slot && (!slot->Asset || slot->Asset->Path != path)) slot->Asset = m_Resources->LoadMaterial(path);
        };
        Engine::ForEachAssetPath(m_Scene, patch);
        m_History.RewritePaths([&](Engine::EntitySnapshot& e) { Engine::ForEachAssetPath(e, patch); },
            [&](const std::string& key) { return AssetRefs::RewriteJsonText(key, moves); });
        if (plan.MoveFiles) {
            if (auto to = AssetRefs::MovedPath("Scenes/" + m_SceneFile, moves); to && to->rfind("Scenes/", 0) == 0) { if (m_HistoryFor == m_SceneFile) m_HistoryFor = to->substr(7); m_SceneFile = to->substr(7); }
            const std::string sky = m_Renderer->CurrentEnvironment();
            if (!sky.empty())
                if (auto to = AssetRefs::MovedPath("Environments/" + sky, moves); to && to->rfind("Environments/", 0) == 0)
                    m_Renderer->RequestEnvironment(to->substr(13));
        }

        // Open editors (none of them has unsaved changes in what moved: CanMoveAssets): read their file again
        auto reopen = [&](auto& editor) {
            const std::string path = editor.Path();
            if (path.empty()) return;
            const auto to = plan.MoveFiles ? AssetRefs::MovedPath(path, moves) : std::nullopt;
            if (to || changed(path)) editor.Reopen(to ? *to : path);
        };
        reopen(m_MaterialEditor);
        reopen(m_ShaderGraph);
        reopen(m_VisualScript);
        reopen(m_Dialogue);
        reopen(m_AnimGraph);
        reopen(m_BehaviorTree);
        reopen(m_UIEditor);
        reopen(m_Sequencer);
        if (changed(Engine::GameDatabase::kPath) && !m_Database.IsDirty()) m_Database.Reload();
        if (changed(Engine::QuestBook::kPath) && !m_Quests.IsDirty()) m_Quests.Reload();

        // Material and graph files whose contents were rewritten
        m_Resources->RefreshShaderGraphs([this](const std::string& p) { return m_ShaderGraph.Holds(p); });
        m_Resources->RefreshMaterials([this](const Engine::MaterialAsset& m) { return m_MaterialEditor.Holds(m); });

        // Relinked: the open scene may name files it failed to load before. Read it again if nothing is unsaved.
        if (!plan.MoveFiles && changed("Scenes/" + m_SceneFile)) {
            if (!m_History.IsDirty()) LoadScene(m_SceneFile);
            else LOG_WARN("{} was relinked on disk; it has unsaved changes, so reopen it to load the relinked files", m_SceneFile);
        }
    }

    // A database id renamed in the Database window: every scene / prefab file naming it (npc ids, pickups, NPCs' saved
    // inventories), the open scene and its undo states. One step of the Assets panel's undo.
    void RenameIdEverywhere(const std::string& kind, const std::string& from, const std::string& to) {
        AssetRefs::Plan plan = AssetRefs::PlanIdRename(Projects::Current().Root, Projects::Current().AssetDir(), kind, from, to);
        if (!plan.Problems.empty()) { LOG_WARN("Rename {} {}: {}", kind, from, plan.Problems[0]); return; }
        if (const std::string why = CanMoveAssets(plan); !why.empty()) {
            LOG_WARN("Renamed {} '{}' to '{}' in the database only: {}", kind, from, to, why);
            return;
        }
        AssetRefs::Undo undo;
        undo.IdKind = kind; undo.IdFrom = from; undo.IdTo = to;
        undo.Label = "Rename of " + kind + " " + from;
        std::vector<std::string> errors;
        AssetRefs::Apply(plan, Projects::Current().Root, Projects::Current().AssetDir(), errors, &undo);
        for (const auto& e : errors) LOG_WARN("Rename {} {}: {}", kind, from, e);
        IdsRenamed(kind, from, to, plan.ChangedFiles);
        LOG_INFO("Renamed {} '{}' to '{}': {} reference(s) in {} file(s) updated", kind, from, to, plan.Changes.size(), plan.ChangedFiles.size());
        for (const auto& m : plan.Mentions) LOG_INFO("  check {}:{}  {}", m.File, m.Line, m.Text);
        if (!plan.Mentions.empty()) LOG_WARN("{} other mention(s) of '{}' (scripts, dialogues, names) were left as they are: listed above", plan.Mentions.size(), from);
        m_Assets.PushUndo(std::move(undo));
    }

    // The ids in memory: the open scene and every undo state
    void IdsRenamed(const std::string& kind, const std::string& from, const std::string& to, const std::vector<std::string>& changedFiles) {
        using namespace Engine;
        auto npc = [&](NpcComponent& n) {
            if (kind == "npc" && n.Id == from) n.Id = to;
            if (kind == "item") for (auto& it : n.Inventory) if (it.Item == from) it.Item = to;
        };
        auto pickup = [&](PickupComponent& p) { if (kind == "item" && p.Item == from) p.Item = to; };
        for (auto [e, n] : m_Scene.Registry().view<NpcComponent>().each()) npc(n);
        for (auto [e, p] : m_Scene.Registry().view<PickupComponent>().each()) pickup(p);
        m_History.RewritePaths([&](EntitySnapshot& s) { if (s.Npc) npc(*s.Npc); if (s.Pickup) pickup(*s.Pickup); },
            [&](const std::string& key) { return AssetRefs::RewriteIdText(key, kind, from, to); });
        if (std::find(changedFiles.begin(), changedFiles.end(), std::string("Assets/") + QuestBook::kPath) != changedFiles.end() && !m_Quests.IsDirty())
            m_Quests.Reload();                 // its givers and kill targets were renamed on disk
    }

    void HandleAssetActions(const std::vector<AssetBrowser::Action>& actions) {
        const bool playing = m_PlayState != PlayState::Edit;
        for (const auto& a : actions) {
            switch (a.What) {
            case AssetBrowser::Action::OpenScene:
                if (playing) { LOG_WARN("Stop Play before opening another scene"); break; }
                if (a.Path.rfind("Scenes/", 0) == 0) RequestLoad(a.Path.substr(7));
                else LOG_WARN("Scenes open from Assets/Scenes ({} is elsewhere)", a.Path);
                break;
            case AssetBrowser::Action::Place:
                PlaceAsset(a.Path, m_Camera->Position + m_Camera->GetFront() * 4.0f);
                break;
            case AssetBrowser::Action::OpenPrefab:
                OpenPrefabStage(a.Path);
                break;
            case AssetBrowser::Action::PlaySound:
                m_Session->Audio().Play(a.Path);
                break;
            case AssetBrowser::Action::SetSky:
                if (a.Path.rfind("Environments/", 0) == 0) m_Renderer->RequestEnvironment(a.Path.substr(13));
                else LOG_WARN("Sky maps load from Assets/Environments ({} is elsewhere)", a.Path);
                break;
            case AssetBrowser::Action::OpenShaderGraph:
                m_ShaderGraph.Open(a.Path);
                m_ShowShaderGraph = true;
                ImGui::SetWindowFocus("###ShaderGraph");
                break;
            case AssetBrowser::Action::NewShaderGraph:
                m_ShaderGraph.New(a.Path);
                m_ShowShaderGraph = true;
                break;
            case AssetBrowser::Action::OpenVisualScript:
                m_VisualScript.Open(a.Path);
                m_ShowVisualScript = true;
                ImGui::SetWindowFocus("###VisualScript");
                break;
            case AssetBrowser::Action::NewVisualScript:
                m_VisualScript.New(a.Path);
                m_ShowVisualScript = true;
                break;
            case AssetBrowser::Action::OpenMaterial:
                m_MaterialEditor.Open(a.Path);
                m_ShowMaterialEditor = true;
                ImGui::SetWindowFocus("Material Editor");
                break;
            case AssetBrowser::Action::OpenSequence:
                m_Sequencer.Open(a.Path);
                m_ShowSequencer = true;
                ImGui::SetWindowFocus("###Sequencer");
                break;
            case AssetBrowser::Action::OpenUILayout:
                m_UIEditor.Open(a.Path);
                m_ShowUIEditor = true;
                ImGui::SetWindowFocus("###UIEditor");
                break;
            case AssetBrowser::Action::OpenAnimGraph:
                m_AnimGraph.Open(a.Path);
                m_ShowAnimGraph = true;
                break;
            case AssetBrowser::Action::OpenBehaviorTree:
                m_BehaviorTree.Open(a.Path);
                m_ShowBehaviorTree = true;
                ImGui::SetWindowFocus("###BehaviorTreeEditor");
                break;
            case AssetBrowser::Action::OpenDialogue:
                m_Dialogue.Open(a.Path);
                m_ShowDialogue = true;
                ImGui::SetWindowFocus("###DialogueEditor");
                break;
            case AssetBrowser::Action::OpenScript:
                m_DebuggerWin.OpenFile(a.Path);
                m_DebuggerWin.Editor().Focus();
                m_ShowDebugger = true;
                m_FocusDebugger = true;
                break;
            case AssetBrowser::Action::OpenExternal:
                if (a.Path == Engine::GameDatabase::kPath) { m_ShowDatabase = true; ImGui::SetWindowFocus("###DatabaseEditor"); break; }
                if (a.Path == Engine::QuestBook::kPath) { m_ShowQuests = true; ImGui::SetWindowFocus("###QuestEditor"); break; }
                if (a.Path.rfind("Localization/", 0) == 0 && a.Path.find('/', 13) == std::string::npos && a.Path.size() > 18 &&
                    a.Path.compare(a.Path.size() - 5, 5, ".json") == 0) { m_ShowStrings = true; ImGui::SetWindowFocus("###StringTables"); break; }
                if (!Platform::OpenWithSystem(m_Assets.Absolute(a.Path))) LOG_WARN("No program opens {}", a.Path);
                break;
            }
        }
    }

    // Where the mouse points in the scene: the surface under it (from last frame's depth buffer), or
    // a few metres along the ray when it is over the sky. Also the entity under it, if any.
    glm::vec3 PointUnderMouse(const ImVec2& origin, const ImVec2& size, entt::entity* hit = nullptr) {
        return PointAt(ImGui::GetMousePos(), origin, size, hit);
    }
    glm::vec3 PointAt(const ImVec2& mouse, const ImVec2& origin, const ImVec2& size, entt::entity* hit = nullptr) {
        const float u = (mouse.x - origin.x) / std::max(size.x, 1.0f), v = (mouse.y - origin.y) / std::max(size.y, 1.0f);
        const int px = (int)(mouse.x - origin.x);
        const int py = (int)m_Renderer->GetFramebuffer().GetHeight() - 1 - (int)(mouse.y - origin.y);
        if (hit) {
            const int id = m_Renderer->GetFramebuffer().ReadEntityID(px, py);
            const entt::entity e = id < 0 ? entt::null : static_cast<entt::entity>(id);
            *hit = (e != entt::null && m_Scene.Registry().valid(e)) ? e : entt::null;
        }
        const Engine::Camera& cam = ViewCamera();
        const glm::mat4 inv = glm::inverse(cam.GetViewProjection());
        const float depth = m_Renderer->GetFramebuffer().ReadDepth(px, py);
        const glm::vec2 ndc(u * 2.0f - 1.0f, 1.0f - v * 2.0f);
        if (depth < 0.99999f) {
            const glm::vec4 p = inv * glm::vec4(ndc, depth * 2.0f - 1.0f, 1.0f);
            return glm::vec3(p) / p.w;
        }
        const glm::vec4 far = inv * glm::vec4(ndc, 1.0f, 1.0f);
        const glm::vec3 dir = glm::normalize(glm::vec3(far) / far.w - cam.Position);
        return cam.Position + dir * 6.0f;
    }

    // An asset dropped on the viewport image (call right after the image item)
    void AcceptViewportDrop(const ImVec2& origin, const ImVec2& size) {
        using K = AssetBrowser::Kind;
        if (ImGui::BeginDragDropTarget()) {                  // an NPC or item from the Database window
            std::string npc, item;
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(DatabaseEditor::NpcPayload)) npc.assign((const char*)p->Data, p->DataSize);
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(DatabaseEditor::ItemPayload)) item.assign((const char*)p->Data, p->DataSize);
            ImGui::EndDragDropTarget();
            if (!npc.empty()) PlaceNpc(npc, PointUnderMouse(origin, size));
            if (!item.empty()) PlacePickup(item, PointUnderMouse(origin, size));
        }
        const std::string path = AssetBrowser::AcceptDrop({ K::Model, K::Prefab, K::Texture, K::Script, K::Sound, K::Environment, K::Material });
        if (path.empty()) return;
        entt::entity hit = entt::null;
        const glm::vec3 point = PointUnderMouse(origin, size, &hit);
        switch (AssetBrowser::KindOf(path)) {
        case K::Model: case K::Prefab: PlaceAsset(path, point); break;
        case K::Environment:
            if (path.rfind("Environments/", 0) == 0) m_Renderer->RequestEnvironment(path.substr(13));
            break;
        default:
            if (hit == entt::null) LOG_WARN("Drop {} on an object to give it to that object", path);
            else ApplyAssetToEntity(path, hit);
            break;
        }
    }

    // ---- Multiple selection. m_Selection holds every selected entity in the order picked; m_Selected is the
    // active one (the last picked): the Inspector shows it and the gizmo sits on it. Code that sets m_Selected
    // to something not in the selection makes it the only selection (SyncSelection), so single-select paths
    // (spawn, place, undo...) need nothing extra.
    void SyncSelection() {
        auto& reg = m_Scene.Registry();
        std::erase_if(m_Selection, [&](entt::entity e) { return !reg.valid(e); });
        if (m_Selected != entt::null && !reg.valid(m_Selected))
            m_Selected = m_Selection.empty() ? entt::null : m_Selection.back();
        if (m_Selected == entt::null) m_Selection.clear();
        else if (!IsSelected(m_Selected)) m_Selection = { m_Selected };
    }
    bool IsSelected(entt::entity e) const { return std::find(m_Selection.begin(), m_Selection.end(), e) != m_Selection.end(); }
    void SelectOnly(entt::entity e) {
        m_Selected = (e != entt::null && m_Scene.Registry().valid(e)) ? e : entt::null;
        m_Selection.clear();
        if (m_Selected != entt::null) m_Selection.push_back(m_Selected);
    }
    void AddToSelection(entt::entity e) {
        if (e == entt::null || !m_Scene.Registry().valid(e)) return;
        if (!IsSelected(e)) m_Selection.push_back(e);
        m_Selected = e;
    }
    void ToggleSelected(entt::entity e) {
        if (e == entt::null || !m_Scene.Registry().valid(e)) return;
        if (IsSelected(e)) {
            std::erase(m_Selection, e);
            if (m_Selected == e) m_Selected = m_Selection.empty() ? entt::null : m_Selection.back();
        }
        else AddToSelection(e);
    }
    void ClearSelection() { m_Selected = entt::null; m_Selection.clear(); }
    bool HasSelection() { return m_Selected != entt::null && m_Scene.Registry().valid(m_Selected); }

    // The selected entities that have no selected ancestor: moving, deleting, duplicating or re-parenting these
    // handles the whole selection once (a selected child goes along with its selected parent)
    std::vector<entt::entity> SelectionRoots() {
        SyncSelection();
        std::vector<entt::entity> roots;
        if (m_Selection.size() == 1) return m_Selection;
        const std::unordered_set<entt::entity> selected(m_Selection.begin(), m_Selection.end());
        for (entt::entity e : m_Selection) {
            bool under = false;
            int guard = 0;
            for (entt::entity p = m_Scene.GetParent(e); p != entt::null && guard++ < 256; p = m_Scene.GetParent(p))
                if (selected.count(p)) { under = true; break; }
            if (!under) roots.push_back(e);
        }
        return roots;
    }

    void DeleteSelected() {
        for (entt::entity e : SelectionRoots())
            if (m_Scene.Registry().valid(e)) m_Scene.DestroyEntity(Engine::Entity(e, &m_Scene));
        ClearSelection();
    }

    void UnparentSelected() {
        for (entt::entity e : SelectionRoots()) m_Scene.SetParent(e, entt::null, true);
    }

    // Put the selection under a new empty entity "Group" at the middle of their positions. The group goes
    // under the selection's common parent when they all share one, else it is a root. Selects the group.
    void GroupSelected() {
        using namespace Engine;
        const auto roots = SelectionRoots();
        if (roots.empty() || m_PlayState != PlayState::Edit) return;
        entt::entity parent = m_Scene.GetParent(roots.front());
        glm::vec3 center(0.0f);
        for (entt::entity e : roots) {
            center += glm::vec3(m_Scene.GetWorldMatrix(e)[3]);
            if (m_Scene.GetParent(e) != parent) parent = entt::null;
        }
        center /= (float)roots.size();
        Entity group = m_Scene.CreateEntity("Group");
        m_Scene.SetWorldPosition(group.GetHandle(), center);
        if (parent != entt::null) m_Scene.SetParent(group.GetHandle(), parent, true);
        for (entt::entity e : roots) m_Scene.SetParent(e, group.GetHandle(), true);
        m_HierarchyExpanded.insert(m_Scene.GetID(group.GetHandle()));   // show what went into it
        SelectOnly(group.GetHandle());
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry(), "Group " + std::to_string(roots.size()) + " objects");
    }

    void SelectAll() {
        m_Selection.clear();
        for (auto e : m_Scene.Registry().view<Engine::TagComponent>()) m_Selection.push_back(e);
        m_Selected = m_Selection.empty() ? entt::null : m_Selection.back();
    }

    // Viewport > Debug > Shadow Atlas: the atlas texture in the lower-right corner (depth as grey, dark = near the light),
    // each light's squares outlined (orange: cube faces, blue: a spot's view) and named where they are big enough
    void DrawShadowAtlas(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        const ShadowContext& ctx = m_Renderer->ShadowState();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float side = std::floor(std::min(size.x, size.y) * 0.45f);
        const ImVec2 p0(origin.x + size.x - side - 10.0f, origin.y + size.y - side - 10.0f), p1(p0.x + side, p0.y + side);
        dl->AddRectFilled(ImVec2(p0.x - 4, p0.y - 22), ImVec2(p1.x + 4, p1.y + 4), IM_COL32(15, 16, 20, 220), 4.0f);
        const uint32_t view = m_Renderer->ShadowAtlasView();
        const uint32_t atlasSize = ctx.Atlas ? ctx.Atlas->Size() : 0;
        char title[96];
        std::snprintf(title, sizeof title, "Shadow atlas %u x %u, %u lights, %.0f%% used", atlasSize, atlasSize, ctx.AtlasLightsHeld,
            atlasSize ? 100.0 * (double)ctx.Atlas->UsedArea() / ((double)atlasSize * atlasSize) : 0.0);
        dl->AddText(ImVec2(p0.x, p0.y - 19), IM_COL32(220, 220, 225, 255), title);
        if (!view) {
            dl->AddText(ImVec2(p0.x + 8, p0.y + 8), IM_COL32(160, 160, 170, 255), "Not in use (no shadowed point or spot lights yet)");
            return;
        }
        // GL's origin is the bottom left: flip
        dl->AddImage((ImTextureID)(intptr_t)view, p0, p1, ImVec2(0, 1), ImVec2(1, 0));
        const float scale = side / (float)atlasSize;
        for (const auto& e : ctx.AtlasEntries) {
            if (e.Tile == 0) continue;
            const ImU32 col = e.Cube ? IM_COL32(255, 160, 60, 255) : IM_COL32(90, 170, 255, 255);
            std::string name;
            const entt::entity ent = (entt::entity)e.Entity;
            if (m_Scene.Registry().valid(ent))
                if (auto* tag = m_Scene.Registry().try_get<TagComponent>(ent)) name = tag->Tag;
            for (int f = 0; f < (e.Cube ? 6 : 1); f++) {
                if (e.Cube && !(e.FaceMask & (1u << f))) continue;
                const ImVec2 a(p0.x + (float)e.At[f].x * scale, p1.y - (float)(e.At[f].y + e.Tile) * scale);
                const ImVec2 b(a.x + (float)e.Tile * scale, a.y + (float)e.Tile * scale);
                dl->AddRect(a, b, col, 0.0f, 0, 1.0f);
                if (f == (e.Cube ? std::countr_zero((unsigned)e.FaceMask) : 0) && b.x - a.x > 46.0f && !name.empty()) {
                    dl->PushClipRect(a, b, true);
                    dl->AddText(ImVec2(a.x + 3, a.y + 2), col, name.c_str());
                    dl->PopClipRect();
                }
            }
        }
    }

    // Stats drawn over the top-right corner of the viewport image
    void DrawStatsOverlay(const ImVec2& origin, const ImVec2& size) {
        using namespace Engine;
        const double now = ImGui::GetTime();
        m_StatsFrames++;
        if (now >= m_StatsNext) {
            const double span = now - m_StatsFrameStart;
            const float fps = span > 0.0 && m_StatsFrameStart > 0.0 ? (float)(m_StatsFrames / span) : ImGui::GetIO().Framerate;
            m_StatsFrames = 0;
            m_StatsFrameStart = now;
            m_StatsNext = now + 0.25;
            BuildStatsLines(fps, now);
        }
        if (m_StatsShown.empty()) return;

        if (m_MonoFont) ImGui::PushFont(m_MonoFont);
        float need = 0.0f;
        for (const std::string& l : m_StatsShown) need = std::max(need, ImGui::CalcTextSize(l.c_str()).x);
        if (need >= m_StatsWidth) { m_StatsWidth = need; m_StatsNarrowSince = -1.0; }
        else if (m_StatsNarrowSince < 0.0) m_StatsNarrowSince = now;
        else if (now - m_StatsNarrowSince > 3.0) { m_StatsWidth = need; m_StatsNarrowSince = -1.0; }
        const float w = m_StatsWidth;
        const int n = (int)m_StatsShown.size();
        const float lh = ImGui::GetTextLineHeight();
        const ImVec2 pad(8.0f, 6.0f);
        const ImVec2 mx(origin.x + size.x - 8.0f, origin.y + 8.0f + pad.y * 2 + lh * n);
        const ImVec2 mn(mx.x - w - pad.x * 2, origin.y + 8.0f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(mn, mx, IM_COL32(15, 16, 20, 175), 4.0f);
        for (int i = 0; i < n; i++)
            dl->AddText(ImVec2(mn.x + pad.x, mn.y + pad.y + lh * i), i == 0 ? IM_COL32(255, 255, 255, 235) : IM_COL32(205, 210, 220, 215),
                        m_StatsShown[(size_t)i].c_str());
        if (m_MonoFont) ImGui::PopFont();
    }

    void BuildStatsLines(float fps, double now) {
        using namespace Engine;
        char lines[28][96];
        int n = 0;
        std::snprintf(lines[n++], 96, "%.0f FPS  (%.2f ms)", fps, 1000.0f / std::max(fps, 1.0f));
        std::snprintf(lines[n++], 96, "Draw calls  %u", RenderStats::DrawCalls);
        std::snprintf(lines[n++], 96, "Triangles   %u", RenderStats::Triangles);
        std::snprintf(lines[n++], 96, "Instances   %u", RenderStats::Instances);
        std::snprintf(lines[n++], 96, "Culled      %u", RenderStats::Culled);
        std::snprintf(lines[n++], 96, "Shadow skip %u", RenderStats::ShadowSkipped);
        if (m_Scene.StaticBatchCount() > 0)
            std::snprintf(lines[n++], 96, "Static      %u batches / %u objects", m_Scene.StaticBatchCount(), m_Scene.StaticMergedCount());
        if (RenderStats::Particles > 0) std::snprintf(lines[n++], 96, "Particles   %u", RenderStats::Particles);
        if (RenderStats::Foliage > 0) std::snprintf(lines[n++], 96, "Foliage     %u clumps", RenderStats::Foliage);
        if (RenderStats::LodReduced + RenderStats::LodCulled > 0)
            std::snprintf(lines[n++], 96, "LOD         %u lower / %u culled", RenderStats::LodReduced, RenderStats::LodCulled);
        if (RenderStats::OcclusionTested > 0)
            std::snprintf(lines[n++], 96, "Occlusion   %u / %u hidden (%u + %u drawn)", RenderStats::OcclusionCulled, RenderStats::OcclusionTested,
                RenderStats::OcclusionPhase0, RenderStats::OcclusionPhase1);
        if (RenderStats::GpuSceneParts > 0)
            std::snprintf(lines[n++], 96, "GPU scene   %u parts, %u drawn, %u in shadows", RenderStats::GpuSceneParts, RenderStats::GpuSceneDrawn,
                RenderStats::GpuSceneCasters);
        if (RenderStats::ShadowCastersTested > 0)
            std::snprintf(lines[n++], 96, "Casters     %u / %u culled", RenderStats::ShadowCastersCulled, RenderStats::ShadowCastersTested);
        if (RenderStats::Lights > 0)
            std::snprintf(lines[n++], 96, "Lights      %u / %u seen, %u max (%s)", RenderStats::LightsVisible, RenderStats::Lights, RenderStats::LightsPerCluster,
                m_Scene.GpuLightBinning && Engine::LightClusters::GpuAvailable() ? "GPU" : "CPU");
        if (RenderStats::AtlasLights > 0)
            std::snprintf(lines[n++], 96, "Shadow atlas %u lights, %u-%u px, %u%% used", RenderStats::AtlasLights, RenderStats::AtlasSmallest,
                RenderStats::AtlasLargest, RenderStats::AtlasUsed / 10);
        if (RenderStats::AtlasLightsStill > 0 || RenderStats::AtlasLightsHidden > 0)
            std::snprintf(lines[n++], 96, "  kept: %u still, %u behind walls", RenderStats::AtlasLightsStill, RenderStats::AtlasLightsHidden);
        std::snprintf(lines[n++], 96, "Entities    %zu", m_Scene.Registry().view<TagComponent>().size());
        std::snprintf(lines[n++], 96, "Camera      %.1f, %.1f, %.1f", m_Camera->Position.x, m_Camera->Position.y, m_Camera->Position.z);

        // rows by their label (the first 12 characters): present ones take the new text; a row missing now keeps its last
        // text for 3 s (stats that come and go, e.g. occlusion culling resting, don't make the box jump)
        for (int i = 0; i < n; i++) {
            const std::string text = lines[i];
            const std::string key = i == 0 ? std::string("FPS") : text.substr(0, 12);
            auto it = std::find_if(m_StatsRows.begin(), m_StatsRows.end(), [&](const auto& r) { return r.first == key; });
            if (it == m_StatsRows.end()) {
                // a new row goes after the row before it in this frame's order
                auto at = m_StatsRows.end();
                if (i > 0) {
                    const std::string prev = lines[i - 1];
                    const std::string pk = i - 1 == 0 ? std::string("FPS") : prev.substr(0, 12);
                    at = std::find_if(m_StatsRows.begin(), m_StatsRows.end(), [&](const auto& r) { return r.first == pk; });
                    if (at != m_StatsRows.end()) ++at;
                }
                it = m_StatsRows.insert(at, { key, StatsRow{} });
            }
            it->second.Text = text;
            it->second.Seen = now;
        }
        m_StatsRows.erase(std::remove_if(m_StatsRows.begin(), m_StatsRows.end(), [&](const auto& r) { return now - r.second.Seen > 3.0; }),
                          m_StatsRows.end());
        m_StatsShown.clear();
        for (const auto& r : m_StatsRows) m_StatsShown.push_back(r.second.Text);
    }

    void DrawHierarchyPanel() {
        using namespace Engine;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) m_EyeDrag = EyeDrag::None;   // an eye drag ends on release
        ImGui::SetNextWindowPos(ImVec2(10, 230), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(300, 280), ImGuiCond_FirstUseEver);
        ImGui::Begin("Hierarchy", &m_ShowHierarchy);

        // "+" opens the Create menu; the box filters the list by name
        if (ImGui::Button("+", ImVec2(ImGui::GetFrameHeight() * 1.4f, 0.0f))) ImGui::OpenPopup("HierarchyCreate");
        ImGui::SetItemTooltip("Create (also in the Create menu, or right-click the list)");
        if (ImGui::BeginPopup("HierarchyCreate")) { DrawCreateMenuItems(); ImGui::EndPopup(); }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##hierarchyfilter", "Search", m_HierarchyFilter, sizeof(m_HierarchyFilter));
        ImGui::Separator();

        auto& reg = m_Scene.Registry();
        m_Reparent = { entt::null, entt::null, false };
        m_RowAction = { RowAction::None, entt::null };
        const std::string filter = Lower(m_HierarchyFilter);
        ImGui::BeginChild("##entities");
        // Only the rows in view are drawn (ImGuiListClipper): a forest of 700 entities cost 8 ms a frame in Debug
        // drawing every row. The tree is flattened into rows first, following the open nodes.
        if (!filter.empty()) {
            // Searching: a flat list of the matches
            std::vector<entt::entity> matches;
            for (auto handle : reg.view<TagComponent>())
                if (Lower(reg.get<TagComponent>(handle).Tag).find(filter) != std::string::npos) matches.push_back(handle);
            m_RowOrder = matches;
            ImGuiListClipper clipper;
            clipper.Begin((int)matches.size());
            while (clipper.Step())
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++) {
                    const entt::entity handle = matches[i];
                    ImGui::PushID((int)entt::to_integral(handle));
                    const bool hidden = m_Scene.IsEditorHidden(handle);
                    if (hidden) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.45f);
                    ImGui::Selectable(reg.get<TagComponent>(handle).Tag.c_str(), IsSelected(handle), ImGuiSelectableFlags_AllowOverlap);
                    if (hidden) ImGui::PopStyleVar();
                    const ImVec2 rowMin = ImGui::GetItemRectMin(), rowMax = ImGui::GetItemRectMax();
                    if (ImGui::IsItemClicked() && !OverEye(rowMin, rowMax)) RowClicked(handle);
                    DrawRowContextMenu(handle);
                    DrawEyeToggle(handle, rowMin, rowMax);
                    ImGui::PopID();
                }
        }
        else {
            // A tree: roots first, children nested. Drag an entity onto another to make it a child,
            // or onto the empty space below the list to make it a root again.
            std::unordered_map<entt::entity, std::vector<entt::entity>> children;
            for (auto [child, p] : reg.view<ParentComponent>().each()) {
                const entt::entity parent = m_Scene.GetParent(child);
                if (parent != entt::null && parent != child) children[parent].push_back(child);
            }
            // Something newly selected (in the Viewport, say) inside folded groups: unfold its parents so its row shows
            if (m_Selected != m_HierarchyRevealed) {
                m_HierarchyRevealed = m_Selected;
                if (m_Selected != entt::null && reg.valid(m_Selected)) {
                    int guard = 0;
                    for (entt::entity p = m_Scene.GetParent(m_Selected); p != entt::null && guard++ < 64; p = m_Scene.GetParent(p))
                        m_HierarchyExpanded.insert(m_Scene.GetID(p));
                }
            }
            m_HierarchyRows.clear();
            std::function<void(entt::entity, int)> add = [&](entt::entity e, int depth) {
                auto it = children.find(e);
                const bool hasChildren = it != children.end();
                m_HierarchyRows.push_back({ e, depth, hasChildren });
                if (hasChildren && depth < 64 && m_HierarchyExpanded.count(m_Scene.GetID(e)))
                    for (auto c : it->second) add(c, depth + 1);
            };
            for (auto handle : reg.view<TagComponent>())
                if (m_Scene.GetParent(handle) == entt::null) add(handle, 0);
            m_RowOrder.clear();
            for (const auto& r : m_HierarchyRows) m_RowOrder.push_back(r.E);
            ImGuiListClipper clipper;
            clipper.Begin((int)m_HierarchyRows.size());
            while (clipper.Step())
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++) DrawHierarchyRow(m_HierarchyRows[i]);
        }

        ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, std::max(ImGui::GetContentRegionAvail().y, 30.0f)));
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MDB_ENTITY"))
                m_Reparent = { *(const entt::entity*)p->Data, entt::null, true };
            ImGui::EndDragDropTarget();
        }
        {   // a model or prefab dropped below the list: a new root entity in front of the camera
            using K = AssetBrowser::Kind;
            const std::string asset = AssetBrowser::AcceptDrop({ K::Model, K::Prefab });
            if (!asset.empty()) m_AssetDrop = { asset, entt::null, true };
        }
        if (ImGui::IsItemClicked() && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift) ClearSelection();   // a click on empty space deselects
        // A plain click on a row that was already part of a multiple selection selects only it on release,
        // unless the press started a drag (dragging moves the whole selection)
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            if (m_PendingRowClick != entt::null && !m_RowDragged) SelectOnly(m_PendingRowClick);
            m_PendingRowClick = entt::null;
            m_RowDragged = false;
        }
        if (ImGui::BeginPopupContextWindow("HierarchyEmpty", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
            DrawCreateMenuItems();
            ImGui::EndPopup();
        }
        ImGui::EndChild();
        ImGui::End();

        // Applied after the tree is drawn, so the views above aren't changed while being walked
        if (m_Reparent.Pending && reg.valid(m_Reparent.Child)) {
            // Dragging a selected row moves the whole selection; any other row moves alone
            std::vector<entt::entity> moving = IsSelected(m_Reparent.Child) ? SelectionRoots() : std::vector<entt::entity>{ m_Reparent.Child };
            int refused = 0;
            for (entt::entity e : moving)
                if (e != m_Reparent.Parent && !m_Scene.SetParent(e, m_Reparent.Parent, true)) refused++;
            if (refused) LOG_WARN("Can't parent an entity to itself or to one of its own children");
        }
        if (m_AssetDrop.Pending) {
            m_AssetDrop.Pending = false;
            const auto kind = AssetBrowser::KindOf(m_AssetDrop.Path);
            if (kind == AssetBrowser::Kind::Model || kind == AssetBrowser::Kind::Prefab) {
                // On a row: a child of that entity, at its position. Below the list: in front of the camera.
                const bool onRow = m_AssetDrop.Target != entt::null && reg.valid(m_AssetDrop.Target);
                const glm::vec3 at = onRow ? glm::vec3(m_Scene.GetWorldMatrix(m_AssetDrop.Target)[3])
                                           : m_Camera->Position + m_Camera->GetFront() * 4.0f;
                PlaceAsset(m_AssetDrop.Path, at, onRow ? m_AssetDrop.Target : entt::null);
            }
            else ApplyAssetToEntity(m_AssetDrop.Path, m_AssetDrop.Target);
        }
        if (m_RowAction.Kind != RowAction::None && reg.valid(m_RowAction.Target)) {
            // the menu acts on the whole selection (right-clicking a row outside it selected that row alone)
            if (m_RowAction.Kind == RowAction::Duplicate) DuplicateSelected();
            else if (m_RowAction.Kind == RowAction::Delete) DeleteSelected();
            else if (m_RowAction.Kind == RowAction::Unparent) UnparentSelected();
            else if (m_RowAction.Kind == RowAction::Group) GroupSelected();
        }
    }

    // A left click on a Hierarchy row. Ctrl: add or remove it. Shift: select the rows from the last clicked one
    // to this one (Ctrl+Shift adds them). Plain: select only it (on release when it is part of a selection).
    void RowClicked(entt::entity e) {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.KeyShift && m_RowAnchor != entt::null && m_Scene.Registry().valid(m_RowAnchor)) {
            auto a = std::find(m_RowOrder.begin(), m_RowOrder.end(), m_RowAnchor);
            auto b = std::find(m_RowOrder.begin(), m_RowOrder.end(), e);
            if (a != m_RowOrder.end() && b != m_RowOrder.end()) {
                if (a > b) std::swap(a, b);
                if (!io.KeyCtrl) m_Selection.clear();
                for (auto it = a; it <= b; ++it) if (!IsSelected(*it)) m_Selection.push_back(*it);
                std::erase(m_Selection, e);
                m_Selection.push_back(e);        // the clicked row is the active one
                m_Selected = e;
                return;
            }
        }
        m_RowAnchor = e;
        if (io.KeyCtrl) ToggleSelected(e);
        else if (IsSelected(e) && m_Selection.size() > 1) { m_PendingRowClick = e; m_Selected = e; std::erase(m_Selection, e); m_Selection.push_back(e); }
        else SelectOnly(e);
    }
    std::vector<entt::entity> m_RowOrder;               // the rows of the list as shown (for Shift ranges)
    entt::entity m_RowAnchor = entt::null;              // where a Shift range starts
    entt::entity m_PendingRowClick = entt::null;        // plain click inside a selection, applied on release
    bool m_RowDragged = false;

    // Right-click on a row: actions on the selection (applied after the list is drawn). A row outside the
    // selection becomes the only selected one first.
    void DrawRowContextMenu(entt::entity e) {
        if (!ImGui::BeginPopupContextItem()) return;     // keyed to the row just drawn
        if (!IsSelected(e)) SelectOnly(e);
        const bool playing = m_PlayState != PlayState::Edit;
        const size_t n = m_Selection.size();
        if (n > 1) ImGui::TextDisabled("%zu objects", n);
        bool anyParent = false;
        for (entt::entity s : m_Selection) if (m_Scene.GetParent(s) != entt::null) anyParent = true;
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, !playing)) m_RowAction = { RowAction::Duplicate, e };
        if (ImGui::MenuItem("Delete", "Del")) m_RowAction = { RowAction::Delete, e };
        if (ImGui::MenuItem("Group", "Ctrl+G", false, !playing)) m_RowAction = { RowAction::Group, e };
        if (ImGui::MenuItem("Unparent", nullptr, false, anyParent)) m_RowAction = { RowAction::Unparent, e };
        ImGui::Separator();
        if (ImGui::MenuItem("Frame", "F")) FrameSelected();
        ImGui::EndPopup();
    }

    enum class RowAction { None, Duplicate, Delete, Unparent, Group };
    struct PendingRowAction { RowAction Kind; entt::entity Target; };
    PendingRowAction m_RowAction{ RowAction::None, entt::null };

    struct PendingReparent { entt::entity Child, Parent; bool Pending; };
    PendingReparent m_Reparent{ entt::null, entt::null, false };

    // ------------------------------------------------------------ hiding in the Viewport (the Hierarchy's eye)
    // An editor view, like the shading mode: kept by entity ID (so it survives undo, Play / Stop and level reloads),
    // never saved, not an undo step, and Edit mode only (the game, and Play, show everything). A hidden entity hides
    // its whole subtree: mesh parts, terrain chunks, grass fields, gizmos and collider outlines. Lights still light.
    std::unordered_set<uint64_t> m_HiddenIDs;

    bool HiddenBySelf(entt::entity e) const { return m_HiddenIDs.count(m_Scene.GetID(e)) != 0; }
    void SetHidden(entt::entity e, bool hide) {
        if (hide) m_HiddenIDs.insert(m_Scene.GetID(e));
        else m_HiddenIDs.erase(m_Scene.GetID(e));
    }
    // A drag that started on an eye: every eye it passes gets the state the first press gave (until release)
    enum class EyeDrag { None, Hide, Show };
    EyeDrag m_EyeDrag = EyeDrag::None;

    // Hide them all, or show them all if every one is already hidden
    void ToggleHidden(const std::vector<entt::entity>& es) {
        if (es.empty()) return;
        bool all = true;
        for (auto e : es) all = all && HiddenBySelf(e);
        for (auto e : es) {
            if (all) m_HiddenIDs.erase(m_Scene.GetID(e));
            else m_HiddenIDs.insert(m_Scene.GetID(e));
        }
    }

    // Scene::EditorHidden for this frame: every entity that is hidden or under a hidden one (Edit mode only)
    void UpdateEditorHidden() {
        auto& out = m_Scene.EditorHidden;
        out.clear();
        if (m_HiddenIDs.empty() || m_PlayState != PlayState::Edit) return;
        auto& reg = m_Scene.Registry();
        for (auto e : reg.view<Engine::IDComponent>()) {
            int guard = 0;
            for (entt::entity p = e; p != entt::null && guard++ < 256; p = m_Scene.GetParent(p))
                if (HiddenBySelf(p)) { out.push_back((uint32_t)entt::to_integral(e)); break; }
        }
        std::sort(out.begin(), out.end());
    }

    // The eye at the right end of a Hierarchy row (drawn after the row, which allows the overlap). Open: shown;
    // closed: hidden by its own eye; dim: hidden by a parent. Clicking the eye of a selected row toggles the whole
    // selection.
    // The eye button's size (DrawEyeToggle) and whether the pointer is on it: the row is drawn first and would
    // otherwise take the click too (its hover test runs before the eye exists this frame)
    static ImVec2 EyeSize(ImVec2 rowMin, ImVec2 rowMax) {
        const float h = std::min(ImGui::GetFrameHeight() * 0.8f, rowMax.y - rowMin.y);
        return ImVec2(h * 1.3f, h);
    }
    static bool OverEye(ImVec2 rowMin, ImVec2 rowMax) {
        const ImVec2 m = ImGui::GetMousePos();
        return m.x >= rowMax.x - 2.0f - EyeSize(rowMin, rowMax).x && m.x <= rowMax.x && m.y >= rowMin.y && m.y < rowMax.y;
    }
    void DrawEyeToggle(entt::entity e, ImVec2 rowMin, ImVec2 rowMax) {
        const ImVec2 eye = EyeSize(rowMin, rowMax);
        const float h = eye.y, w = eye.x;
        const float right = rowMax.x - 2.0f;
        const float y = rowMin.y + (rowMax.y - rowMin.y - h) * 0.5f;
        const ImVec2 next = ImGui::GetCursorScreenPos();   // the next row starts here: the clipper needs even rows
        ImGui::SetCursorScreenPos(ImVec2(right - w, y));
        ImGui::PushID((int)entt::to_integral(e));
        ImGui::InvisibleButton("##eye", ImVec2(w, h));
        const bool pressed = ImGui::IsItemActivated();
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool editing = m_PlayState == PlayState::Edit;
        if (pressed && editing) {
            // The press decides the state (the opposite of this row's); dragging over other eyes gives them the same
            m_EyeDrag = HiddenBySelf(e) ? EyeDrag::Show : EyeDrag::Hide;
            std::vector<entt::entity> targets{ e };
            if (IsSelected(e) && m_Selection.size() > 1) targets = m_Selection;
            for (auto t : targets) SetHidden(t, m_EyeDrag == EyeDrag::Hide);
        }
        else if (editing && m_EyeDrag != EyeDrag::None && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            // Any row the pointer's height passed this frame (a fast drag skips rows between frames)
            const ImGuiIO& io = ImGui::GetIO();
            const float y0 = std::min(io.MousePos.y, io.MousePos.y - io.MouseDelta.y);
            const float y1 = std::max(io.MousePos.y, io.MousePos.y - io.MouseDelta.y);
            if (y1 >= rowMin.y && y0 < rowMax.y) SetHidden(e, m_EyeDrag == EyeDrag::Hide);
        }
        const bool self = HiddenBySelf(e);
        const bool inherited = !self && m_Scene.IsEditorHidden(e);
        if (hovered && m_EyeDrag == EyeDrag::None) ImGui::SetTooltip(!editing ? "Hiding works in Edit mode (Play shows everything)"
            : self ? "Hidden in the Viewport: click to show, drag over other eyes to show them too (Alt+H shows all)"
            : inherited ? "Hidden by a parent" : "Hide in the Viewport: click, or drag over several eyes (H)");

        // Shown eyes are faint until the row is hovered; hidden ones always show
        const bool rowHovered = ImGui::IsMouseHoveringRect(rowMin, rowMax);
        int alpha = self ? 230 : inherited ? 110 : (hovered ? 255 : rowHovered ? 150 : 45);
        if (!editing) alpha /= 2;
        const ImU32 col = IM_COL32(220, 220, 228, alpha);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 c(right - w * 0.5f, y + h * 0.5f);
        const float rx = w * 0.38f, ry = h * 0.26f;
        if (self) {                                   // closed: the lower lid and lashes
            ImVec2 pts[9];
            for (int i = 0; i < 9; i++) {
                const float a = 3.1415927f * i / 8;
                pts[i] = ImVec2(c.x - rx * std::cos(a), c.y + ry * 0.6f * std::sin(a) - ry * 0.3f);
            }
            dl->AddPolyline(pts, 9, col, 0, 1.5f);
            for (int i = 1; i < 4; i++) {
                const ImVec2 p = pts[i * 2];
                dl->AddLine(p, ImVec2(p.x + (p.x - c.x) * 0.25f, p.y + ry * 0.5f), col, 1.2f);
            }
        }
        else {                                        // open: two lids and a pupil
            ImVec2 top[9], bottom[9];
            for (int i = 0; i < 9; i++) {
                const float a = 3.1415927f * i / 8;
                top[i] = ImVec2(c.x - rx * std::cos(a), c.y - ry * std::sin(a));
                bottom[i] = ImVec2(c.x - rx * std::cos(a), c.y + ry * std::sin(a));
            }
            dl->AddPolyline(top, 9, col, 0, 1.4f);
            dl->AddPolyline(bottom, 9, col, 0, 1.4f);
            dl->AddCircleFilled(c, ry * 0.62f, col);
        }
        ImGui::SetCursorScreenPos(next);
    }

    // One row of the flattened tree (DrawHierarchyPanel): indented by depth; open state kept in m_HierarchyExpanded
    struct HierarchyRow { entt::entity E; int Depth; bool HasChildren; };
    std::vector<HierarchyRow> m_HierarchyRows;
    std::unordered_set<uint64_t> m_HierarchyExpanded;     // entity IDs whose children are shown (everything starts folded)
    entt::entity m_HierarchyRevealed = entt::null;        // the selection whose parents were last unfolded

    void DrawHierarchyRow(const HierarchyRow& row) {
        using namespace Engine;
        auto& reg = m_Scene.Registry();
        const entt::entity e = row.E;
        const uint64_t id = m_Scene.GetID(e);

        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth
            | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_AllowOverlap;
        if (!row.HasChildren) flags |= ImGuiTreeNodeFlags_Leaf;
        if (IsSelected(e)) flags |= ImGuiTreeNodeFlags_Selected;

        if (row.Depth > 0) ImGui::Indent(row.Depth * ImGui::GetStyle().IndentSpacing);
        const bool instance = reg.all_of<PrefabComponent>(e);
        if (instance) ImGui::PushStyleColor(ImGuiCol_Text, kPrefabColor);
        const bool hidden = m_Scene.IsEditorHidden(e);   // hidden in the Viewport (the eye): a dimmer name
        if (hidden) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.45f);
        const bool wasOpen = row.HasChildren && m_HierarchyExpanded.count(id);
        if (row.HasChildren) ImGui::SetNextItemOpen(wasOpen);
        const bool open = ImGui::TreeNodeEx((void*)(uintptr_t)id, flags, "%s", reg.get<TagComponent>(e).Tag.c_str());
        if (instance) ImGui::PopStyleColor();
        if (hidden) ImGui::PopStyleVar();
        const ImVec2 rowMin = ImGui::GetItemRectMin(), rowMax = ImGui::GetItemRectMax();
        if (row.Depth > 0) ImGui::Unindent(row.Depth * ImGui::GetStyle().IndentSpacing);
        if (row.HasChildren && open != wasOpen) {
            if (open) m_HierarchyExpanded.insert(id);
            else m_HierarchyExpanded.erase(id);
        }
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen() && !OverEye(rowMin, rowMax)) RowClicked(e);
        DrawRowContextMenu(e);

        if (ImGui::BeginDragDropSource()) {
            m_RowDragged = true;
            ImGui::SetDragDropPayload("MDB_ENTITY", &e, sizeof(e));
            if (IsSelected(e) && m_Selection.size() > 1) ImGui::Text("%zu objects", m_Selection.size());
            else ImGui::Text("%s", reg.get<TagComponent>(e).Tag.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MDB_ENTITY"))
                m_Reparent = { *(const entt::entity*)p->Data, e, true };
            ImGui::EndDragDropTarget();
        }
        {   // an asset dropped on this row (applied after the tree)
            using K = AssetBrowser::Kind;
            const std::string asset = AssetBrowser::AcceptDrop({ K::Model, K::Prefab, K::Texture, K::Script, K::Sound, K::Material });
            if (!asset.empty()) m_AssetDrop = { asset, e, true };
        }
        DrawEyeToggle(e, rowMin, rowMax);
    }

    static constexpr ImVec4 kPrefabColor{ 0.45f, 0.75f, 1.0f, 1.0f };   // prefab instances in the UI

    // ------------------------------------------------------------ prefab mode
    // A prefab opened on its own (double-click it in Assets, Inspector > Open Prefab, or Open <nested> on a part
    // from a nested prefab): what the Viewport showed (the scene, or the prefab mode below) is put away in a level
    // of m_Stages, with its undo history, selection, hidden entities and camera, and the scene holds one instance of
    // the prefab at the origin. Save writes it (PrefabLibrary::Apply). Going back restores the level below and brings
    // its instances of every prefab saved meanwhile up to date: each keeps its overrides, as noted when the level was
    // put away (RememberInstances / RefreshInstances). Levels stack for nested prefabs (a breadcrumb above the Viewport).
    struct PrefabStage {
        std::string Path;                       // the prefab this level edits
        Engine::SceneSnapshot Below;            // what was shown before it
        int BelowSelected = -1;
        EditorHistory BelowHistory;
        std::unordered_set<uint64_t> BelowHidden, BelowExpanded;
        std::vector<uint64_t> BelowSelection;   // entity IDs, the active one last
        glm::vec3 CamPos{ 0.0f };
        float CamYaw = 0.0f, CamPitch = 0.0f, CamFocus = 0.0f;
        nlohmann::json Memo;                    // the instances below, against the prefabs as they were
        std::vector<std::string> Saved;         // prefabs written while this level (or one above it) was open
        uint64_t Root = 0;                      // the instance's root (entity ID) in this level
    };
    std::vector<PrefabStage> m_Stages;
    int  m_StageTarget = -1;                    // going back until this many levels are left (-1: not going back)
    bool m_StageQuit = false;                   // ... then quit
    bool m_StageAsking = false;                 // the "unsaved prefab" question is up
    std::string m_StageOpenLater;               // the Inspector asked to open this (done outside its drawing)

    bool OpenPrefabStage(const std::string& path) {
        using namespace Engine;
        if (m_PlayState != PlayState::Edit) { LOG_WARN("Stop Play before opening a prefab"); return false; }
        if (m_StageTarget >= 0) return false;                    // going back right now
        auto& prefabs = m_Session->Prefabs();
        if (!prefabs.CanLoad(path)) { LOG_WARN("Can't read the prefab {}", path); return false; }
        for (const auto& s : m_Stages)
            if (s.Path == path) { LOG_WARN("{} is open already (see the breadcrumb above the Viewport)", path); return false; }
        m_Sequencer.EndPreview(m_Scene);
        SyncSelection();
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry());   // an edit not recorded yet stays with the level below

        PrefabStage st;
        st.Path = path;
        st.Memo = prefabs.RememberInstances(m_Scene);
        for (auto h : m_Selection) if (m_Scene.Registry().valid(h)) st.BelowSelection.push_back(m_Scene.GetID(h));
        st.Below = m_Scene.Capture(m_Selected, st.BelowSelected);
        st.BelowHistory = std::move(m_History);
        st.BelowHidden = std::move(m_HiddenIDs);
        st.BelowExpanded = std::move(m_HierarchyExpanded);
        st.CamPos = m_Camera->Position;
        st.CamYaw = m_Camera->GetYaw();
        st.CamPitch = m_Camera->GetPitch();
        st.CamFocus = m_Camera->FocusDistance;

        ClearSelection();
        m_Spawned.clear();
        m_HiddenIDs.clear();
        m_HierarchyExpanded.clear();
        m_Scene.Clear();
        Entity root = prefabs.Instantiate(m_Scene, path);
        st.Root = root ? m_Scene.GetID(root.GetHandle()) : 0;
        m_Stages.push_back(std::move(st));
        m_History = EditorHistory();
        if (root) m_Selected = root.GetHandle();
        m_History.Reset(m_Scene, m_Selected, m_Resources->Registry());   // undo reaches back to the prefab as it is
        if (root) FrameSelected();
        m_Renderer->ResetTemporalHistory();
        m_MaybeChanged = false;
        LOG_INFO("Prefab mode: {} (level {})", path, m_Stages.size());
        return true;
    }

    // The root of the prefab this level edits: the instance made on opening, else any root linked to the file
    Engine::Entity PrefabStageRoot() {
        using namespace Engine;
        if (m_Stages.empty()) return {};
        const auto& st = m_Stages.back();
        const entt::entity h = m_Scene.FindByID(st.Root);
        auto isRoot = [&](entt::entity e) {
            if (e == entt::null || !m_Scene.Registry().all_of<PrefabComponent>(e)) return false;
            const auto& pc = m_Scene.Registry().get<PrefabComponent>(e);
            return pc.Path == st.Path && pc.Node == 0;
        };
        if (isRoot(h)) return Entity(h, &m_Scene);
        for (auto [e, pc] : m_Scene.Registry().view<PrefabComponent>().each())
            if (isRoot(e)) return Entity(e, &m_Scene);
        return {};
    }

    bool SavePrefabStage() {
        using namespace Engine;
        if (m_Stages.empty() || m_PlayState != PlayState::Edit) return false;
        auto& st = m_Stages.back();
        Entity root = PrefabStageRoot();
        if (!root) { LOG_ERROR("Prefab mode: {} has no root here any more (undo the delete): not saved", st.Path); return false; }
        int outside = 0;     // top-level entities beside the root are not part of it
        for (auto [e, tag] : m_Scene.Registry().view<TagComponent>().each())
            if (e != root.GetHandle() && m_Scene.GetParent(e) == entt::null) outside++;
        if (outside) LOG_WARN("Prefab mode: {} entit{} beside '{}' not saved (make them its children to keep them)",
                              outside, outside == 1 ? "y is" : "ies are", root.Get<TagComponent>().Tag);
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry());
        if (m_Session->Prefabs().Apply(m_Scene, root) < 0) { LOG_ERROR("Could not write the prefab {}", st.Path); return false; }
        NotePrefabSaved(st.Path);
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry());   // saving links new parts to the file
        m_History.MarkSaved();
        m_PrefabStatus = "Saved " + st.Path;
        m_PrefabStatusUntil = m_RunTime + 4.0f;
        return true;
    }

    // A prefab file was written while in prefab mode: the levels below must bring their instances up to date
    void NotePrefabSaved(const std::string& path) {
        if (m_Stages.empty()) return;
        auto& saved = m_Stages.back().Saved;
        if (std::find(saved.begin(), saved.end(), path) == saved.end()) saved.push_back(path);
    }

    // Go back until `keep` levels are left (0 = the scene), asking about each level's unsaved changes on the way
    void RequestStageBack(size_t keep, bool thenQuit = false) {
        if (keep >= m_Stages.size()) return;
        m_StageTarget = (int)keep;
        m_StageQuit = m_StageQuit || thenQuit;
    }

    // Close the top level (its changes saved or given up): the level below comes back, its instances refreshed
    void CloseTopPrefabStage() {
        if (m_Stages.empty()) return;
        PrefabStage st = std::move(m_Stages.back());
        m_Stages.pop_back();
        m_Sequencer.EndPreview(m_Scene);
        m_Selection.clear();
        m_Spawned.clear();
        m_Selected = m_Scene.Restore(st.Below, st.BelowSelected);
        m_History = std::move(st.BelowHistory);
        m_HiddenIDs = std::move(st.BelowHidden);
        m_HierarchyExpanded = std::move(st.BelowExpanded);
        m_Camera->Position = st.CamPos;
        m_Camera->FocusDistance = st.CamFocus;
        m_Camera->SetOrientation(st.CamYaw, st.CamPitch);
        for (uint64_t id : st.BelowSelection)
            if (const entt::entity h = m_Scene.FindByID(id); h != entt::null && h != m_Selected) m_Selection.push_back(h);
        if (m_Selected != entt::null) m_Selection.push_back(m_Selected);
        if (!st.Saved.empty()) {
            const bool wasDirty = m_History.IsDirty();
            const int n = m_Session->Prefabs().RefreshInstances(m_Scene, st.Memo, st.Saved);
            // An instance is stored as its overrides, so following the prefab changes nothing to save
            if (m_History.Track(m_Scene, m_Selected, m_Resources->Registry(), "Prefab " + std::filesystem::path(st.Path).filename().string() + " changed")
                && !wasDirty) m_History.MarkSaved();
            for (const auto& p : st.Saved) NotePrefabSaved(p);    // a level below may hold instances of them too
            LOG_INFO("Back from prefab {}: {} instance(s) brought up to date", st.Path, n);
        }
        m_Renderer->ResetTemporalHistory();
        m_MaybeChanged = false;
    }

    // Every frame (Edit mode, nothing held): carry out a pending Open, and going back level by level
    void UpdatePrefabStages() {
        if (!m_StageOpenLater.empty()) { const std::string p = std::move(m_StageOpenLater); m_StageOpenLater.clear(); OpenPrefabStage(p); }
        if (m_StageTarget < 0 || m_StageAsking) return;
        while ((int)m_Stages.size() > m_StageTarget) {
            if (m_History.IsDirty()) { m_StageAsking = true; return; }   // DrawPrefabStageModal answers
            CloseTopPrefabStage();
        }
        m_StageTarget = -1;
        if (m_StageQuit) { m_StageQuit = false; RequestQuit(); }
    }

    void DrawPrefabStageModal() {
        if (m_StageAsking && !ImGui::IsPopupOpen("Unsaved prefab")) ImGui::OpenPopup("Unsaved prefab");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal("Unsaved prefab", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        const std::string path = m_Stages.empty() ? std::string() : m_Stages.back().Path;
        ImGui::Text("%s has unsaved changes.", path.c_str());
        ImGui::TextDisabled("Save them before going back?");
        ImGui::Spacing();
        auto done = [this] { m_StageAsking = false; ImGui::CloseCurrentPopup(); };
        if (ImGui::Button("Save", ImVec2(110, 0))) {
            if (SavePrefabStage()) { CloseTopPrefabStage(); done(); }
        }
        ImGui::SameLine();
        if (ImGui::Button("Don't save", ImVec2(110, 0))) { CloseTopPrefabStage(); done(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            m_StageTarget = -1;
            m_StageQuit = false;
            m_SwitchProject.clear();
            done();
        }
        ImGui::EndPopup();
    }

    // Above the Viewport in prefab mode: Back, the breadcrumb (scene > prefab > nested prefab), Save
    void DrawPrefabStageBar() {
        const float h = ImGui::GetFrameHeight() + 8.0f;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.11f, 0.20f, 0.33f, 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
        ImGui::BeginChild("##prefabstage", ImVec2(0.0f, h), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
        if (ImGui::Button("< Back")) RequestStageBack(m_Stages.size() - 1);
        ImGui::SetItemTooltip("Back to %s (Esc)", m_Stages.size() > 1 ? m_Stages[m_Stages.size() - 2].Path.c_str() : m_SceneFile.c_str());
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Prefab mode:");
        for (size_t i = 0; i <= m_Stages.size(); i++) {
            ImGui::SameLine();
            const std::string label = i == 0 ? m_SceneFile : std::filesystem::path(m_Stages[i - 1].Path).filename().string();
            ImGui::PushID((int)i);
            if (i == m_Stages.size()) {
                ImGui::TextColored(kPrefabColor, "%s%s", label.c_str(), m_History.IsDirty() ? " *" : "");
            }
            else {
                if (ImGui::SmallButton(label.c_str())) RequestStageBack(i);
                ImGui::SetItemTooltip(i == 0 ? "Back to the scene" : "Back to this prefab");
                ImGui::SameLine();
                ImGui::TextDisabled(">");
            }
            ImGui::PopID();
        }
        const float saveW = ImGui::CalcTextSize("Save prefab").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        const float lightW = ImGui::CalcTextSize("Studio light").x + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 12.0f, ImGui::GetWindowContentRegionMax().x - saveW - lightW - 16.0f));
        ImGui::Checkbox("Studio light", &m_StageStudioLight);
        ImGui::SetItemTooltip("Light the prefab with a sun of its own when it has no Directional Light\n"
            "(the scene's lights stay behind in the scene; its sky and settings are kept)");
        ImGui::SameLine();
        if (ImGui::Button("Save prefab")) SavePrefabStage();
        ImGui::SetItemTooltip("Write %s (Ctrl+S); instances follow when you go back", m_Stages.back().Path.c_str());
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    entt::entity FindNamed(const std::string& name) {   // the first entity of that name
        for (auto [e, tag] : m_Scene.Registry().view<Engine::TagComponent>().each()) if (tag.Tag == name) return e;
        return entt::null;
    }

    // Test hook MDB_PREFAB_STAGE_TEST=1 (Scripts/prefab_stage_test.lua checks the result in Play): makes
    // Prefabs/_test/stage_lamp.json (a lamp with a bulb light) and stage_post.json (a post nesting the lamp), two posts
    // and a lamp in the scene (Post A with an added Spin override), then edits the post in prefab mode (adds a Flag
    // child, saves), opens the nested lamp from there (bulb intensity 7, saves), and goes back level by level.
    // Logs prefab_stage_test: PASS / FAIL lines of its own for what only the editor can see.
    // The Sequencer's keying of several objects and merging of a recording (Scripts/sequence_record_test.lua runs it)
    // MDB_REFACTOR_TEST=1 (Scripts/refactor_test.lua): AssetRefs' own checks on a scratch project, then the editor's:
    // a move of a file the open scene uses, undone and redone (the scene's path follows), and an id rename across
    // the open scene, its undo states and a prefab file, undone. Works in Assets/_refactor_test (git-ignored).
    // Test hook MDB_HISTORY_TEST=1 (Scripts/history_test.lua): undo history written and read back (EditorHistory::WriteFile /
    // ReadFile) without touching the scene file: a few steps, one marked saved, written, the scene put back to that state,
    // read again (steps, labels, every state's text, undo / redo), a changed file hash refused, then the editor as before.
    void RunHistorySelfTest() {
        using namespace Engine;
        auto check = [](const std::string& name, bool ok, const std::string& detail = "") {
            LOG_INFO("history_test: {} {}{}", ok ? "PASS" : "FAIL", name, detail.empty() ? "" : "  (" + detail + ")");
        };
        const auto& res = m_Resources->Registry();
        const std::string path = Projects::Current().Root + "Library/History/_history_self_test.json";
        EditorHistory h;
        h.Reset(m_Scene, entt::null, res);
        Entity a = m_Scene.CreateEntity("History Box");
        a.Add<MeshRendererComponent>().Geometry = m_Cube;
        h.Track(m_Scene, a.GetHandle(), res);                                  // 1 Add
        a.Get<TransformComponent>().Position = glm::vec3(2.0f, 1.0f, -3.0f);
        h.Track(m_Scene, a.GetHandle(), res);                                  // 2 Move
        a.Add<PointLightComponent>().Intensity = 3.0f;
        h.Track(m_Scene, a.GetHandle(), res);                                  // 3 Edit
        h.MarkSaved();                                                         // "saved" here
        a.Get<TagComponent>().Tag = "History Lamp";
        h.Track(m_Scene, a.GetHandle(), res);                                  // 4 Rename (unsaved)
        Entity b = m_Scene.CreateEntity("History Child");
        m_Scene.SetParent(b.GetHandle(), a.GetHandle(), false);
        h.Track(m_Scene, b.GetHandle(), res);                                  // 5 Add child
        m_Scene.DestroyEntity(b);
        h.Track(m_Scene, a.GetHandle(), res);                                  // 6 Delete child
        const uint64_t boxId = m_Scene.GetID(a.GetHandle());
        std::vector<std::string> labels, keys;
        for (size_t i = 0; i < h.Size(); i++) { h.Undo(m_Scene); }
        for (size_t i = 0; i + 1 < h.Size() + 1; i++) {      // states 0..n-1, walking forward
            keys.push_back(EditorHistory::MakeKey(m_Scene, res));
            labels.push_back(h.Index() > 0 ? h.UndoLabel() : "");
            if (h.CanRedo()) h.Redo(m_Scene); else break;
        }
        check("six steps recorded", h.Size() == 7 && keys.size() == 7, std::to_string(h.Size()));
        auto t0 = std::chrono::steady_clock::now();
        std::string why;
        const bool wrote = h.WriteFile(path, "_history_self_test.json", "aaaa", res, &why);
        const double writeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        check("written", wrote, why);
        // As the editor finds things next time: the scene as saved (state 3), a fresh history
        while (h.Index() > 3) h.Undo(m_Scene);
        EditorHistory r;
        r.Reset(m_Scene, entt::null, res);
        check("a changed scene file is refused", !r.ReadFile(path, "bbbb", m_Scene, entt::null, res, &why) && why.find("changed") != std::string::npos, why);
        t0 = std::chrono::steady_clock::now();
        const bool read = r.ReadFile(path, "aaaa", m_Scene, m_Scene.FindByID(boxId), res, &why);
        const double readMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        check("read back", read, why);
        check("at the saved step, three to undo and three to redo", r.Index() == 3 && r.SavedIndex() == 3 && r.Size() == 7 && !r.IsDirty(),
            std::to_string(r.Index()) + " / " + std::to_string(r.Size()));
        bool same = read, labelsOk = read;
        if (read) {
            while (r.CanUndo()) r.Undo(m_Scene, &res);
            for (size_t i = 0; i < keys.size(); i++) {
                if (EditorHistory::MakeKey(m_Scene, res) != keys[i]) { same = false; LOG_WARN("history_test: state {} differs", i); }
                if (i > 0 && r.UndoLabel() != labels[i]) { labelsOk = false; LOG_WARN("history_test: label {} '{}' vs '{}'", i, r.UndoLabel(), labels[i]); }
                if (r.CanRedo()) r.Redo(m_Scene, &res);
            }
        }
        check("every state the same as before (undo all, redo all)", same);
        check("labels kept", labelsOk, labels.size() > 4 ? labels[4] : "");
        if (read) {   // after redoing everything: the child was added and deleted, the box renamed
            const entt::entity box = m_Scene.FindByID(boxId);
            check("the last state: the renamed lamp, no child", box != entt::null && m_Scene.Registry().get<TagComponent>(box).Tag == "History Lamp"
                && m_Scene.GetChildren(box).empty() && m_Scene.Registry().all_of<PointLightComponent>(box));
            r.Undo(m_Scene, &res);
            const entt::entity box2 = m_Scene.FindByID(boxId);
            check("one undo brings the child back", box2 != entt::null && m_Scene.GetChildren(box2).size() == 1);
            check("a new edit after undo drops the redo steps", [&] {
                m_Scene.Registry().get<TransformComponent>(box2).Position.y = 7.0f;
                r.Track(m_Scene, box2, res);
                return !r.CanRedo();
            }());
        }
        LOG_INFO("history_test: written in {:.0f} ms, read in {:.0f} ms", writeMs, readMs);
        // Scene settings are part of the states (the editor's hooks): a settings-only step, undone and redone, and kept in the file
        {
            const float exp0 = m_Renderer->Post.Exposure, haze0 = m_Scene.Sky.Haze;
            EditorHistory s;
            s.SettingsKey = m_History.SettingsKey;
            s.ApplySettings = m_History.ApplySettings;
            s.Reset(m_Scene, entt::null, res);
            m_Renderer->Post.Exposure = exp0 + 0.75f;
            m_Scene.Sky.Haze = haze0 + 2.0f;
            check("a settings change is a step", s.Track(m_Scene, entt::null, res) && s.Size() == 2);
            check("named after the sections", s.UndoLabel() == "Change Post Processing, Sky", s.UndoLabel());
            s.MarkSaved();
            s.Undo(m_Scene, &res);
            check("undo puts the settings back", m_Renderer->Post.Exposure == exp0 && m_Scene.Sky.Haze == haze0,
                std::to_string(m_Renderer->Post.Exposure) + " / " + std::to_string(m_Scene.Sky.Haze));
            check("undone settings don't count as a new step", !s.Track(m_Scene, entt::null, res) && s.CanRedo());
            s.Redo(m_Scene, &res);
            check("redo applies them again", m_Renderer->Post.Exposure == exp0 + 0.75f && m_Scene.Sky.Haze == haze0 + 2.0f);
            std::string w;
            const bool wroteS = s.WriteFile(path, "_history_self_test.json", "cccc", res, &w);
            EditorHistory t;
            t.SettingsKey = m_History.SettingsKey;
            t.ApplySettings = m_History.ApplySettings;
            t.Reset(m_Scene, entt::null, res);
            const bool readS = wroteS && t.ReadFile(path, "cccc", m_Scene, entt::null, res, &w);
            if (readS) t.Undo(m_Scene, &res);
            check("settings steps survive a restart", readS && t.UndoLabel().empty() && m_Renderer->Post.Exposure == exp0 && m_Scene.Sky.Haze == haze0, w);
            m_Renderer->Post.Exposure = exp0;
            m_Scene.Sky.Haze = haze0;
        }
        std::error_code ec;
        std::filesystem::remove(std::filesystem::u8path(path), ec);
        // The editor as it was: the box gone, its own history fresh
        if (entt::entity e = m_Scene.FindByID(boxId); e != entt::null) m_Scene.DestroyEntity(Entity(e, &m_Scene));
        m_Selected = entt::null;
        m_Selection.clear();
        m_History.Reset(m_Scene, m_Selected, res);
    }

    // Test hook MDB_MULTI_EDIT_TEST=1 (Scripts/multi_edit_test.lua): what the Inspector copies to the other selected objects
    // (InspectorValues / JsonDelta / ApplyInspectorDelta, as DrawInspectorPanel uses them) on three lamps, one without a mesh
    void RunMultiEditSelfTest() {
        using namespace Engine;
        auto check = [](const std::string& name, bool ok, const std::string& detail = "") {
            LOG_INFO("multi_edit_test: {} {}{}", ok ? "PASS" : "FAIL", name, detail.empty() ? "" : "  (" + detail + ")");
        };
        auto make = [&](const char* name, glm::vec3 pos, bool mesh) {
            Entity x = m_Scene.CreateEntity(name);
            x.Get<TransformComponent>().Position = pos;
            if (mesh) x.Add<MeshRendererComponent>().Geometry = m_Cube;
            x.Add<PointLightComponent>().Intensity = 1.0f + pos.x;
            return x;
        };
        Entity a = make("Multi A", glm::vec3(1, 0, 5), true), b = make("Multi B", glm::vec3(2, 0.5f, 6), true), c = make("Multi C", glm::vec3(3, 1, 7), false);
        auto edit = [&](const std::function<void()>& change) {      // the Inspector's step: a = active
            const nlohmann::json before = InspectorValues(a);
            change();
            const nlohmann::json delta = JsonDelta(before, InspectorValues(a));
            int n = 0;
            for (Entity o : { b, c }) n += ApplyInspectorDelta(o, delta) ? 1 : 0;
            return n;
        };
        auto pos = [](Entity x) { return x.Get<TransformComponent>().Position; };
        int n = edit([&] { a.Get<TransformComponent>().Position.y = 4.0f; });
        check("Y moved on all, X and Z each their own", n == 2 && pos(b) == glm::vec3(2, 4, 6) && pos(c) == glm::vec3(3, 4, 7));
        n = edit([&] { a.Get<PointLightComponent>().Intensity = 9.0f; });
        check("a component value on all", n == 2 && b.Get<PointLightComponent>().Intensity == 9.0f && c.Get<PointLightComponent>().Intensity == 9.0f);
        b.Get<PointLightComponent>().Color = glm::vec3(1, 0, 0);
        n = edit([&] { a.Get<PointLightComponent>().Range = 6.0f; });
        check("only the changed field (b keeps its colour)", b.Get<PointLightComponent>().Range == 6.0f && b.Get<PointLightComponent>().Color == glm::vec3(1, 0, 0));
        n = edit([&] { a.Get<MeshRendererComponent>().CastShadows = false; });
        check("a component one of them lacks: left alone there", n == 1 && !b.Get<MeshRendererComponent>().CastShadows && !c.Has<MeshRendererComponent>());
        n = edit([&] { a.Add<SpinComponent>().Speed = glm::vec3(0, 2.5f, 0); });
        check("a component added on all", n == 2 && b.Has<SpinComponent>() && c.Has<SpinComponent>() && c.Get<SpinComponent>().Speed.y == 2.5f);
        c.Get<SpinComponent>().Speed = glm::vec3(7.0f);
        n = edit([&] { a.Get<SpinComponent>().Speed.y = 3.0f; });
        check("then edited on all (only Y: c keeps its X and Z)", b.Get<SpinComponent>().Speed == glm::vec3(0, 3, 0) && c.Get<SpinComponent>().Speed == glm::vec3(7, 3, 7));
        n = edit([&] { a.Remove<SpinComponent>(); });
        check("a component removed from all, the others kept", n == 2 && !b.Has<SpinComponent>() && !c.Has<SpinComponent>()
            && b.Has<MeshRendererComponent>() && c.Has<PointLightComponent>() && c.Get<PointLightComponent>().Intensity == 9.0f);
        n = edit([&] { a.Get<TagComponent>().Tag = "Lamp"; });
        check("a name for all", b.Get<TagComponent>().Tag == "Lamp" && c.Get<TagComponent>().Tag == "Lamp");
        n = edit([] {});
        check("no change, nothing copied", n == 0);
        m_Selection = { b.GetHandle(), c.GetHandle(), a.GetHandle() };
        m_MixedAge = 0;
        UpdateMixedFields();
        auto has = [](const std::vector<std::string>& v, const char* s) { return std::find(v.begin(), v.end(), s) != v.end(); };
        check("different values listed", has(m_MixedFields, "transform.position") && has(m_MixedFields, "pointLight.color")
            && !has(m_MixedFields, "pointLight.intensity"), [&] { std::string s; for (auto& f : m_MixedFields) s += f + " "; return s; }());
        check("components not on all listed", has(m_PartlyShared, "meshRenderer"));
        for (Entity x : { a, b, c }) m_Scene.DestroyEntity(x);
        m_Selection.clear();
        m_Selected = entt::null;
        m_History.Reset(m_Scene, m_Selected, m_Resources->Registry());
    }

    // Test hook MDB_EDITOR_QOL_TEST=1 (Scripts/editor_qol_test.lua): the Sequencer's curves, prefab mode's studio light and the
    // Assets panel's thumbnails. Runs over frames (thumbnails are drawn one a frame): Start now, Step every Edit frame.
    int m_QolFrame = -1;
    int m_QolPassed = 0, m_QolFailed = 0;
    const std::vector<std::string> kQolThumbs = { "Models/Fox.glb", "Materials/gold.mat", "Prefabs/coin.json" };
    void QolCheck(const std::string& name, bool ok, const std::string& detail = "") {
        (ok ? m_QolPassed : m_QolFailed)++;
        LOG_INFO("editor_qol_test: {} {}{}", ok ? "PASS" : "FAIL", name, detail.empty() ? "" : "  (" + detail + ")");
    }
    void StartQolTest() {
        using namespace Engine;
        // Curves: a track with three keys, Y up then down, a turn past 180 degrees
        Sequence& seq = m_Sequencer.Seq();
        m_Sequencer.Discard();
        SeqTrack tr;
        tr.Kind = SeqTrackKind::Transform;
        tr.Target = "Floor";
        tr.Spline = false;
        for (int i = 0; i < 3; i++) {
            SeqKey k;
            k.Time = i * 1.0f;
            k.Ease = SeqEase::Linear;
            k.Position = glm::vec3(i, i == 1 ? 2.0f : 0.0f, 0);
            k.Rotation = glm::vec3(0, 150.0f + 30.0f * i, 0);   // 150, 180, 210
            tr.Keys.push_back(k);
        }
        seq.Tracks.push_back(tr);
        seq.Length = 2.0f;
        const SeqTrack& t0 = seq.Tracks[0];
        QolCheck("curves: a value between keys (linear)", std::fabs(SequenceEditor::CurveValue(t0, 0.5f, 1, 0.0f) - 1.0f) < 1e-3f,
            std::to_string(SequenceEditor::CurveValue(t0, 0.5f, 1, 0.0f)));
        glm::vec3 prevE(0.0f, 150.0f, 0.0f);
        float worst = 0.0f, last = 0.0f;
        for (int i = 0; i <= 40; i++) {
            const glm::vec3 e = SequenceEditor::CurveRotation(t0, 2.0f * i / 40, prevE);
            worst = std::max({ worst, std::fabs(e.y - prevE.y), std::fabs(e.x - prevE.x), std::fabs(e.z - prevE.z) });
            prevE = e;
            last = e.y;
        }
        QolCheck("curves: a turn past 180 degrees has no jump", worst < 5.0f && std::fabs(last - 210.0f) < 0.5f,
            "largest step " + std::to_string(worst) + ", ends at " + std::to_string(last));
        m_Sequencer.SetCurveView(true);
        m_Sequencer.SetSelection(0, 1);
        const bool set = m_Sequencer.SetKeyChannel(0, 1, 1, 3.5f);
        QolCheck("curves: dragging a key's value changes the key", set && seq.Tracks[0].Keys[1].Position.y == 3.5f
            && std::fabs(SequenceEditor::CurveValue(seq.Tracks[0], 1.0f, 1, 0.0f) - 3.5f) < 1e-3f);
        QolCheck("curves: not on a key that isn't there", !m_Sequencer.SetKeyChannel(0, 9, 1, 1.0f) && !m_Sequencer.SetKeyChannel(0, 1, 12, 1.0f));
        m_Sequencer.Discard();
        m_Sequencer.SetCurveView(false);

        // Studio light: a scene with no Directional Light gets one only when asked
        {
            Scene s;
            glm::vec3 dir, color;
            const bool none = !s.SunLight(dir, color);
            s.StudioLight.On = true;
            const bool lit = s.SunLight(dir, color) && color.r > 1.0f && dir.y < -0.5f;
            Entity sun = s.CreateEntity("Sun");
            sun.Add<DirectionalLightComponent>().Intensity = 0.5f;
            glm::vec3 c2;
            s.SunLight(dir, c2);
            QolCheck("studio light: none unless asked, on when asked, a real sun wins", none && lit && c2.r <= 0.51f);
        }
        // Thumbnails: forget the cached pictures of the test assets, then ask for them
        for (const auto& p : kQolThumbs) {
            std::error_code ec;
            std::filesystem::remove(std::filesystem::u8path(m_Thumbs.CacheFile(p)), ec);
            m_Thumbs.Get(p);
        }
        QolCheck("thumbnails: a scene file and a script get none", !AssetThumbnails::Supports("Scenes/demo.json") && !AssetThumbnails::Supports("Scripts/wander.lua")
            && AssetThumbnails::Supports("Prefabs/coin.json") && AssetThumbnails::Supports("Materials/gold.mat"));
        m_QolFrame = 0;
    }
    void StepQolTest() {
        if (m_QolFrame < 0) return;
        m_QolFrame++;
        int have = 0;
        for (const auto& p : kQolThumbs) have += m_Thumbs.Get(p) ? 1 : 0;
        if (m_QolFrame == 1) return;
        static int made = 0;
        if (have == (int)kQolThumbs.size() && made == 0) {
            made = m_QolFrame;
            QolCheck("thumbnails: all three drawn, one a frame", m_Thumbs.Made() >= 3, std::to_string(m_Thumbs.Made()) + " drawn in " + std::to_string(m_QolFrame) + " frames");
            float gold[3] = {}, fox[3] = {};
            const bool g = m_Thumbs.Mean("Materials/gold.mat", gold), f = m_Thumbs.Mean("Models/Fox.glb", fox);
            QolCheck("thumbnails: the gold material looks golden (red over blue)", g && gold[0] > gold[2] * 1.15f,
                std::to_string(gold[0]) + " " + std::to_string(gold[1]) + " " + std::to_string(gold[2]));
            QolCheck("thumbnails: pictures differ", f && std::fabs(fox[0] - gold[0]) + std::fabs(fox[2] - gold[2]) > 0.01f);
            bool files = true;
            for (const auto& p : kQolThumbs) files = files && std::filesystem::exists(std::filesystem::u8path(m_Thumbs.CacheFile(p)));
            QolCheck("thumbnails: kept in Library/Thumbnails", files);
            m_Thumbs.Clear();                       // as the next start: read back, not drawn
            for (const auto& p : kQolThumbs) m_Thumbs.Get(p);
            return;
        }
        if (made > 0 && have == (int)kQolThumbs.size()) {
            QolCheck("thumbnails: read back from the cache, none drawn again", m_Thumbs.Loaded() >= 3 && m_Thumbs.Made() == 3,
                std::to_string(m_Thumbs.Loaded()) + " read, " + std::to_string(m_Thumbs.Made()) + " drawn");
            float gold[3] = {};
            QolCheck("thumbnails: the cached picture is the same", m_Thumbs.Mean("Materials/gold.mat", gold) && gold[0] > gold[2] * 1.15f);
            m_QolFrame = -1;
            LOG_INFO("editor_qol_test: {} passed, {} failed", m_QolPassed, m_QolFailed);
            return;
        }
        if (m_QolFrame > 600) {
            QolCheck("thumbnails made in time", false, std::to_string(have) + " of 3, pending " + std::to_string(m_Thumbs.Pending()));
            m_QolFrame = -1;
            LOG_INFO("editor_qol_test: {} passed, {} failed", m_QolPassed, m_QolFailed);
        }
    }

    void RunRefactorSelfTest() {
        int pass = 0, fail = 0;
        auto check = [&](bool ok, const std::string& name) {
            (ok ? pass : fail)++;
            ENGINE_INFO("refactor_test: {} {}", ok ? "PASS" : "FAIL", name);
        };
        namespace fs = std::filesystem;
        const std::string root = Projects::Current().Root, assets = Projects::Current().AssetDir();
        AssetRefs::SelfTest(root + "Library/refactor_test/", check);

        std::error_code ec;
        const fs::path dir = fs::u8path(assets + "_refactor_test");
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        auto read = [](const fs::path& p) { std::ifstream in(p, std::ios::binary); std::ostringstream s; s << in.rdbuf(); return s.str(); };
        std::ofstream(dir / "a.mat", std::ios::binary) << "{ \"color\": [1.0, 0.5, 0.2] }\n";
        const std::string prefab = "{ \"version\": 2, \"name\": \"Probe loot\", \"components\": { \"pickup\": { \"item\": \"refactor_probe\", \"count\": 1 } } }\n";
        std::ofstream(dir / "loot.json", std::ios::binary) << prefab;
        Engine::Entity probe = m_Scene.CreateEntity("Refactor probe");
        auto& mr = probe.Add<Engine::MeshRendererComponent>();
        mr.Geometry = m_Resources->Cube();
        mr.Materials.push_back({ "_refactor_test/a.mat", m_Resources->LoadMaterial("_refactor_test/a.mat") });
        probe.Add<Engine::PickupComponent>().Item = "refactor_probe";
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry(), "Add refactor probe");
        auto find = [&]() {
            for (auto [e, t] : m_Scene.Registry().view<Engine::TagComponent>().each())
                if (t.Tag == "Refactor probe") return Engine::Entity(e, &m_Scene);
            return Engine::Entity();
        };
        auto slot = [&]() { return find().Get<Engine::MeshRendererComponent>().Materials[0].Path; };
        auto item = [&]() { Engine::Entity p = find(); return p ? p.Get<Engine::PickupComponent>().Item : std::string("(gone)"); };

        std::string why;
        check(m_Assets.MoveNow({ { "_refactor_test/a.mat", "_refactor_test/b.mat" } }, true, why) && fs::exists(dir / "b.mat") && slot() == "_refactor_test/b.mat",
              "editor: a move reaches the open scene (" + why + ")");
        check(m_Assets.UndoLabel() == "Rename a.mat", "editor: its undo step is named (" + m_Assets.UndoLabel() + ")");
        check(m_Assets.UndoMove(why) && fs::exists(dir / "a.mat") && !fs::exists(dir / "b.mat") && slot() == "_refactor_test/a.mat",
              "editor: undone, the scene's path back (" + why + ")");
        check(m_Assets.RedoLabel() == "Rename a.mat" && m_Assets.RedoMove(why) && fs::exists(dir / "b.mat") && slot() == "_refactor_test/b.mat",
              "editor: redone (" + why + ")");
        m_Assets.UndoMove(why);

        // Undo kept across restarts (Library/AssetUndo.json; MDB_ASSET_UNDO_TEST=1 turns it on in a test run): the user's
        // own file kept aside and put back at the end
        const fs::path undoFile = fs::u8path(root + "Library/AssetUndo.json");
        const bool hadUndoFile = fs::exists(undoFile);
        const std::string undoFileText = hadUndoFile ? read(undoFile) : std::string();
        check(AssetBrowser::PersistUndo(), "editor: asset undo is kept in a file");
        check(m_Assets.MoveNow({ { "_refactor_test/a.mat", "_refactor_test/c.mat" } }, true, why) && fs::exists(undoFile),
              "editor: a move writes the undo file (" + why + ")");
        m_Assets.ReloadUndoFile();                 // as the next start finds it
        check(m_Assets.UndoLabel() == "Rename a.mat", "editor: the step read back from the file (" + m_Assets.UndoLabel() + ")");
        check(m_Assets.UndoMove(why) && fs::exists(dir / "a.mat") && !fs::exists(dir / "c.mat") && slot() == "_refactor_test/a.mat",
              "editor: undone from the file, the scene's path back (" + why + ")");
        m_Assets.ReloadUndoFile();
        check(m_Assets.RedoLabel() == "Rename a.mat", "editor: the redo step kept too (" + m_Assets.RedoLabel() + ")");

        RenameIdEverywhere("item", "refactor_probe", "refactor_found");
        check(item() == "refactor_found", "editor: an item id rename reaches the open scene");
        check(read(dir / "loot.json").find("\"refactor_found\"") != std::string::npos, "editor: and a prefab file");
        check(m_Assets.UndoLabel() == "Rename of item refactor_probe", "editor: one undo step (" + m_Assets.UndoLabel() + ")");
        find().Get<Engine::TransformComponent>().Position.y += 1.0f;
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry(), "Lift refactor probe");
        UndoStep();                            // the scene's own undo: the state recorded before the rename, rewritten
        check(item() == "refactor_found", "editor: scene undo states were rewritten (" + item() + ")");
        RedoStep();
        check(m_Assets.UndoMove(why) && read(dir / "loot.json") == prefab, "editor: the rename undone in the files (" + why + ")");
        check(item() == "refactor_probe", "editor: and in the open scene (" + item() + ")");

        // clean up: the probe, the scratch folder, the undo steps
        if (hadUndoFile) std::ofstream(undoFile, std::ios::binary) << undoFileText; else fs::remove(undoFile, ec);
        m_Assets.ReloadUndoFile();
        if (Engine::Entity p = find()) m_Scene.DestroyEntity(p);
        ClearSelection();
        fs::remove_all(dir, ec);
        m_History.Reset(m_Scene, m_Selected, m_Resources->Registry());
        ENGINE_INFO("refactor_test: editor {} passed, {} failed", pass, fail);
    }

    void RunSequencerSelfTest() {
        int pass = 0, fail = 0;
        auto check = [&](const char* name, bool ok, const std::string& detail = std::string()) {
            (ok ? pass : fail)++;
            ENGINE_INFO("sequence_record_test: {} {}{}", ok ? "PASS" : "FAIL", name, detail.empty() ? std::string() : "  (" + detail + ")");
        };
        using Engine::SeqTrack;
        m_Sequencer.Discard();
        auto a = m_Scene.CreateEntity("SeqTestA"), b = m_Scene.CreateEntity("SeqTestB");
        a.Get<Engine::TransformComponent>().Position = glm::vec3(1, 0, 0);
        b.Get<Engine::TransformComponent>().Position = glm::vec3(0, 0, 5);
        SequenceEditor::Context sc;
        sc.Scene = &m_Scene;
        sc.Selection = { a.GetHandle(), b.GetHandle() };
        sc.Selected = b.GetHandle();
        m_Sequencer.SetTime(1.0f);
        check("keying two selected objects keys both", m_Sequencer.KeySelection(sc) == 2);
        auto& seq = m_Sequencer.Seq();
        check("a transform track each", seq.Tracks.size() == 2 && seq.Tracks[0].Target == "SeqTestA" && seq.Tracks[1].Target == "SeqTestB",
              std::to_string(seq.Tracks.size()));
        a.Get<Engine::TransformComponent>().Position = glm::vec3(3, 0, 0);
        m_Sequencer.SetTime(2.0f);
        m_Sequencer.KeySelection(sc);
        check("keying again adds to the same tracks", seq.Tracks.size() == 2 && seq.Tracks[0].Keys.size() == 2 && seq.Tracks[1].Keys.size() == 2);
        check("each key holds where its object was",
              seq.Tracks[0].Keys.size() == 2 && seq.Tracks[0].Keys[0].Position.x == 1.0f && seq.Tracks[0].Keys[1].Position.x == 3.0f &&
              seq.Tracks[1].Keys[1].Position.z == 5.0f);
        // a recording of A from 1.5 s for 1 s: its keys in that span replaced, B untouched, a new track for C
        SeqTrack rec;
        rec.Kind = Engine::SeqTrackKind::Transform;
        rec.Target = "SeqTestA";
        for (int i = 0; i < 3; i++) { Engine::SeqKey k; k.Time = 0.5f * i; k.Ease = Engine::SeqEase::Linear; k.Position = glm::vec3(10.0f + i, 0, 0); rec.Keys.push_back(k); }
        SeqTrack recC = rec;
        recC.Target = "SeqTestC";
        seq.Length = 2.0f;
        const int added = m_Sequencer.MergeRecording({ rec, recC }, 1.5f, 1.0f);
        check("a recording merges its keys", added == 6, std::to_string(added));
        const auto& ka = seq.Tracks[0].Keys;
        check("keys over the recorded span are replaced", ka.size() == 4 && ka[0].Time == 1.0f && std::fabs(ka[1].Time - 1.5f) < 1e-4f &&
              std::fabs(ka[3].Time - 2.5f) < 1e-4f && ka[2].Position.x == 11.0f, std::to_string(ka.size()) + " keys");
        check("a recorded track is straight lines", !seq.Tracks[0].Spline);
        check("others untouched, a new track for a new object", seq.Tracks[1].Keys.size() == 2 && seq.Tracks.size() == 3 && seq.Tracks[2].Target == "SeqTestC");
        check("the sequence grows to hold it", seq.Length >= 2.5f - 1e-4f, std::to_string(seq.Length));
        m_Scene.DestroyEntity(a);
        m_Scene.DestroyEntity(b);
        m_Sequencer.Discard();
        ENGINE_INFO("sequence_record_test: editor checks {} passed, {} failed", pass, fail);
    }

    void RunPrefabStageTest() {
        using namespace Engine;
        auto check = [](const char* name, bool ok) { LOG_INFO("prefab_stage_test: {} {}", ok ? "PASS" : "FAIL", name); };
        auto& prefabs = m_Session->Prefabs();
        const std::string lampPath = "Prefabs/_test/stage_lamp.json", postPath = "Prefabs/_test/stage_post.json";
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(Projects::Current().AssetDir() + "Prefabs/_test"), ec);
        auto makeCube = [&](const char* name, const glm::vec3& pos, const glm::vec3& scale) {
            Entity e = m_Scene.CreateEntity(name);
            e.Get<TransformComponent>().Position = pos;
            e.Get<TransformComponent>().Scale = scale;
            e.Add<MeshRendererComponent>().Geometry = m_Cube;
            return e;
        };
        {   // the prefabs, made from scratch entities
            Entity lamp = makeCube("Lamp", glm::vec3(0.0f), glm::vec3(0.4f));
            Entity bulb = m_Scene.CreateEntity("Bulb");
            bulb.Get<TransformComponent>().Position = glm::vec3(0.0f, 0.5f, 0.0f);
            bulb.Add<PointLightComponent>().Intensity = 2.0f;
            m_Scene.SetParent(bulb.GetHandle(), lamp.GetHandle(), false);
            check("lamp prefab written", prefabs.Save(lamp, lampPath));
            m_Scene.DestroyEntity(lamp);
            Entity post = makeCube("Post", glm::vec3(0.0f), glm::vec3(0.3f, 3.0f, 0.3f));
            Entity inner = prefabs.Instantiate(m_Scene, lampPath);
            inner.Get<TransformComponent>().Position = glm::vec3(0.0f, 0.6f, 0.0f);
            m_Scene.SetParent(inner.GetHandle(), post.GetHandle(), false);
            check("post prefab written (nesting the lamp)", prefabs.Save(post, postPath));
            m_Scene.DestroyEntity(post);
        }
        Entity a = prefabs.Instantiate(m_Scene, postPath);
        a.Get<TagComponent>().Tag = "Post A";
        a.Get<TransformComponent>().Position = glm::vec3(-3.0f, 0.0f, -6.0f);
        a.Add<SpinComponent>();                               // an override that must survive
        Entity b = prefabs.Instantiate(m_Scene, postPath);
        b.Get<TagComponent>().Tag = "Post B";
        b.Get<TransformComponent>().Position = glm::vec3(3.0f, 0.0f, -6.0f);
        Entity l = prefabs.Instantiate(m_Scene, lampPath);
        l.Get<TagComponent>().Tag = "Lone Lamp";
        l.Get<TransformComponent>().Position = glm::vec3(0.0f, 1.0f, -6.0f);
        m_Selected = b.GetHandle();
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry(), "Prefab stage test");
        const bool dirtyBefore = m_History.IsDirty();
        const size_t countBefore = m_Scene.Registry().view<TagComponent>().size();
        const std::string sceneBefore = EditorHistory::MakeKey(m_Scene, m_Resources->Registry());

        // Level 1: the post
        check("post opens", OpenPrefabStage(postPath));
        check("level 1: only the post (post, lamp, bulb)", m_Stages.size() == 1 && m_Scene.Registry().view<TagComponent>().size() == 3);
        check("level 1: a fresh undo history", !m_History.IsDirty() && !m_History.CanUndo());
        Entity root = PrefabStageRoot();
        check("level 1: the root is selected", root && m_Selected == root.GetHandle());
        Entity flag = makeCube("Flag", glm::vec3(0.0f, 1.6f, 0.3f), glm::vec3(0.6f, 0.4f, 0.05f));
        m_Scene.SetParent(flag.GetHandle(), root.GetHandle(), false);
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry());
        check("level 1: edited = unsaved", m_History.IsDirty());
        check("level 1: saved", SavePrefabStage() && !m_History.IsDirty());
        check("no second level of the same prefab", !OpenPrefabStage(postPath));

        // Level 2: the nested lamp, opened from its part
        entt::entity lampPart = FindNamed("Lamp");
        const auto nested = lampPart != entt::null ? prefabs.NestedInfo(Entity(lampPart, &m_Scene)) : nlohmann::json();
        check("the lamp part is from a nested prefab", nested.is_object() && nested.value("prefab", std::string()) == lampPath);
        check("lamp opens from the post", OpenPrefabStage(lampPath) && m_Stages.size() == 2);
        entt::entity bulb = FindNamed("Bulb");
        check("level 2: the bulb is there", bulb != entt::null && m_Scene.Registry().all_of<PointLightComponent>(bulb));
        if (bulb != entt::null) m_Scene.Registry().get<PointLightComponent>(bulb).Intensity = 7.0f;
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry());
        check("level 2: saved", SavePrefabStage());

        // Back to the post: its lamp follows, and nothing there needs saving
        RequestStageBack(1);
        UpdatePrefabStages();
        check("back to level 1", m_Stages.size() == 1 && m_Stages.back().Path == postPath);
        bulb = FindNamed("Bulb");
        check("level 1: the nested lamp's bulb followed",
              bulb != entt::null && m_Scene.Registry().get<PointLightComponent>(bulb).Intensity == 7.0f);
        check("level 1: following it is not an unsaved change", !m_History.IsDirty());
        check("level 1: the Flag is still there", FindNamed("Flag") != entt::null);

        // An unsaved edit, given up on the way back (as Don't save does)
        if (entt::entity f = FindNamed("Flag"); f != entt::null) m_Scene.Registry().get<TagComponent>(f).Tag = "Banner";
        m_History.Track(m_Scene, m_Selected, m_Resources->Registry());
        RequestStageBack(0);
        UpdatePrefabStages();
        check("an unsaved level asks before going back", m_StageAsking && m_Stages.size() == 1);
        CloseTopPrefabStage();
        m_StageAsking = false;
        UpdatePrefabStages();
        check("back in the scene", m_Stages.empty() && m_StageTarget == -1);
        check("the scene's entities came back (+1 Flag per post)", m_Scene.Registry().view<TagComponent>().size() == countBefore + 2);
        check("the scene's selection came back", m_Selected != entt::null && m_Scene.Registry().get<TagComponent>(m_Selected).Tag == "Post B");
        check("the scene's unsaved state is as it was", m_History.IsDirty() == dirtyBefore);
        check("the scene changed only by the prefabs", EditorHistory::MakeKey(m_Scene, m_Resources->Registry()) != sceneBefore);
        check("undo in the scene still works", m_History.CanUndo());
        check("the given-up rename was not saved", FindNamed("Banner") == entt::null);
    }

    // Inspector block: the prefab link (Apply / Revert / Unpack) or "Save as prefab"
    void DrawPrefabSection(Engine::Entity e) {
        using namespace Engine;
        const bool playing = m_PlayState != PlayState::Edit;

        if (e.Has<PrefabComponent>()) {
            const std::string path = e.Get<PrefabComponent>().Path;
            auto& prefabs = m_Session->Prefabs();
            const bool loadable = prefabs.CanLoad(path);
            const auto overrides = loadable ? prefabs.ListOverrides(e) : std::vector<std::string>{};
            const bool modified = !overrides.empty();
            const bool isPart = e.Get<PrefabComponent>().Node != 0;
            ImGui::TextColored(kPrefabColor, isPart ? "Part of prefab  %s" : "Prefab  %s",
                std::filesystem::path(path).filename().string().c_str());
            ImGui::SameLine();
            if (!loadable)     ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "(file missing or broken)");
            else if (modified) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "(%d override%s)", (int)overrides.size(), overrides.size() == 1 ? "" : "s");
            if (loadable) {
                const auto nested = prefabs.NestedInfo(e);
                if (nested.is_object()) {
                    ImGui::TextDisabled("  from nested %s%s", std::filesystem::path(nested.value("prefab", std::string())).filename().string().c_str(),
                        nested.value("inner", uint64_t(0)) == 0 ? " (its root)" : "");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("This part comes from a prefab nested in %s. Edits to %s reach it;\n"
                            "what you change here is kept as this prefab's override when you Apply.",
                            std::filesystem::path(path).filename().string().c_str(), nested.value("prefab", std::string()).c_str());
                }
            }

            // Apply works on the whole instance (its root and every part), whichever part is selected.
            // Always available: adding or deleting children changes the instance without overriding anything.
            ImGui::BeginDisabled(playing || !loadable);
            if (ImGui::Button("Apply to prefab")) {
                const int n = prefabs.Apply(m_Scene, e);
                if (n >= 0) NotePrefabSaved(path);   // in prefab mode: instances below follow when it closes
                m_PrefabStatus = n < 0 ? "Could not write the prefab" : "Applied: " + std::to_string(n) + " other instance(s) updated";
                m_PrefabStatusUntil = m_RunTime + 4.0f;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Write this whole instance (root, parts and their children) to %s.\n"
                    "Other instances follow, keeping their own overrides.", path.c_str());
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!modified);
            if (ImGui::Button("Revert all")) prefabs.Revert(e);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Drop every override of this entity: take its prefab node again");
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Unpack")) e.Remove<PrefabComponent>();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep the components, drop the link to the prefab");

            // Prefab mode: this prefab on its own, and the one a nested part comes from
            ImGui::BeginDisabled(playing || !loadable);
            const bool openHere = !m_Stages.empty() && m_Stages.back().Path == path;   // the prefab being edited
            if (!openHere) {
                if (ImGui::Button("Open Prefab")) m_StageOpenLater = path;
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("Edit %s on its own (prefab mode); Back brings every instance up to date", path.c_str());
            }
            if (loadable) {
                const auto nested = prefabs.NestedInfo(e);
                const std::string inner = nested.is_object() ? nested.value("prefab", std::string()) : std::string();
                if (!inner.empty()) {
                    if (!openHere) ImGui::SameLine();
                    if (ImGui::Button(("Open " + std::filesystem::path(inner).filename().string()).c_str())) m_StageOpenLater = inner;
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("Edit the nested prefab %s on its own: every prefab nesting it follows", inner.c_str());
                }
            }
            ImGui::EndDisabled();

            // Each override, readable, with its own revert
            if (modified && ImGui::TreeNodeEx("Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
                std::string revert;
                for (const auto& item : overrides) {
                    ImGui::PushID(item.c_str());
                    if (ImGui::SmallButton("Revert")) revert = item;
                    ImGui::SameLine();
                    if (item[0] == '+')      ImGui::Text("added %s", item.c_str() + 1);
                    else if (item[0] == '-') ImGui::Text("removed %s", item.c_str() + 1);
                    else                     ImGui::TextUnformatted(item.c_str());
                    ImGui::PopID();
                }
                ImGui::TreePop();
                if (!revert.empty()) prefabs.RevertOverride(e, revert);   // after the list: it rebuilds the components
            }
        }
        else {
            ImGui::BeginDisabled(playing);
            if (ImGui::Button("Save as prefab...")) {
                // Suggest a file name from the entity name: lower case, spaces to underscores
                std::string name;
                for (char c : e.Get<TagComponent>().Tag) {
                    if (std::isalnum((unsigned char)c) || c == '-' || c == '_') name += (char)std::tolower((unsigned char)c);
                    else if (c == ' ') name += '_';
                }
                std::snprintf(m_PrefabName, sizeof(m_PrefabName), "%s", name.empty() ? "prefab" : name.c_str());
                ImGui::OpenPopup("SavePrefab");
            }
            ImGui::EndDisabled();
            if (ImGui::BeginPopup("SavePrefab")) {
                ImGui::TextUnformatted("Assets/Prefabs/");
                ImGui::SameLine(0, 0);
                ImGui::SetNextItemWidth(160.0f);
                ImGui::InputText("##prefabname", m_PrefabName, sizeof(m_PrefabName));
                ImGui::SameLine(0, 0);
                ImGui::TextUnformatted(".json");
                const std::string path = PrefabLibrary::Resolve(m_PrefabName);
                const bool exists = m_Session->Prefabs().Exists(path);
                ImGui::BeginDisabled(m_PrefabName[0] == '\0');
                if (ImGui::Button(exists ? "Overwrite" : "Save")) {
                    if (m_Session->Prefabs().Save(e, path)) {
                        NotePrefabSaved(path);
                        m_PrefabStatus = "Saved " + path;
                        m_PrefabStatusUntil = m_RunTime + 4.0f;
                    }
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndDisabled();
                if (exists) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "A prefab with this name exists");
                ImGui::EndPopup();
            }
        }
        if (m_RunTime < m_PrefabStatusUntil) ImGui::TextDisabled("%s", m_PrefabStatus.c_str());
    }

    // The world axes as the editor camera sees them, in the Viewport's lower left corner (Viewport > View > Axis
    // Gizmo): X red, Y green, Z blue, a labelled ball on each positive axis and a plain one on each negative axis,
    // the nearer drawn over the farther. Clicking a ball looks along that axis, towards the orbit pivot (the X ball
    // gives the view from +X). Returns true while the pointer is over it, so the click doesn't also select.
    bool DrawAxisGizmo(const ImVec2& origin, const ImVec2& size, bool canClick) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float radius = 34.0f, ball = 9.0f;
        const ImVec2 c(origin.x + radius + ball + 10.0f, origin.y + size.y - radius - ball - 10.0f);
        if (size.x < 4.0f * radius || size.y < 4.0f * radius) return false;     // a tiny viewport: leave it alone

        struct Axis { glm::vec3 Dir; ImU32 Col; const char* Label; float Depth; ImVec2 P; };
        const ImU32 cols[3] = { IM_COL32(232, 72, 82, 255), IM_COL32(118, 196, 64, 255), IM_COL32(72, 132, 240, 255) };
        static const char* labels[3] = { "X", "Y", "Z" };
        const glm::mat3 rot(m_Camera->GetView());                 // world -> view: x right, y up, -z ahead
        Axis axes[6];
        for (int i = 0; i < 6; i++) {
            glm::vec3 d(0.0f);
            d[i % 3] = i < 3 ? 1.0f : -1.0f;
            const glm::vec3 v = rot * d;
            axes[i] = { d, cols[i % 3], i < 3 ? labels[i] : nullptr, v.z, ImVec2(c.x + v.x * radius, c.y - v.y * radius) };
        }

        // Hover: the nearest ball to the camera under the pointer
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const float dx = mouse.x - c.x, dy = mouse.y - c.y;
        const bool over = canClick && dx * dx + dy * dy <= (radius + ball + 4.0f) * (radius + ball + 4.0f);
        int hovered = -1;
        if (over)
            for (int i = 0; i < 6; i++) {
                const float hx = mouse.x - axes[i].P.x, hy = mouse.y - axes[i].P.y;
                if (hx * hx + hy * hy <= (ball + 2.0f) * (ball + 2.0f) && (hovered < 0 || axes[i].Depth > axes[hovered].Depth)) hovered = i;
            }

        if (over) dl->AddCircleFilled(c, radius + ball + 4.0f, IM_COL32(255, 255, 255, 22), 48);
        int order[6] = { 0, 1, 2, 3, 4, 5 };
        std::sort(order, order + 6, [&](int a, int b) { return axes[a].Depth < axes[b].Depth; });   // far first
        for (int k : order) {
            const Axis& a = axes[k];
            const bool positive = a.Label != nullptr;
            if (positive) dl->AddLine(c, a.P, a.Col, 2.0f);
            if (positive) {
                dl->AddCircleFilled(a.P, ball, a.Col, 24);
                const ImVec2 ts = ImGui::CalcTextSize(a.Label);
                dl->AddText(ImVec2(a.P.x - ts.x * 0.5f, a.P.y - ts.y * 0.5f), IM_COL32(20, 20, 24, 255), a.Label);
            }
            else {
                dl->AddCircleFilled(a.P, ball * 0.8f, (a.Col & 0x00FFFFFF) | (90u << 24), 24);
                dl->AddCircle(a.P, ball * 0.8f, a.Col, 24, 1.5f);
            }
            if (k == hovered) dl->AddCircle(a.P, positive ? ball + 1.5f : ball * 0.8f + 1.5f, IM_COL32(255, 255, 255, 230), 24, 2.0f);
        }

        if (hovered >= 0) {
            static const char* names[6] = { "+X (right)", "+Y (top)", "+Z (front)", "-X (left)", "-Y (bottom)", "-Z (back)" };
            ImGui::SetTooltip("View from %s", names[hovered]);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                // Keep the pivot and the distance; look along -axis (from that side)
                Engine::Camera& cam = *m_Camera;
                const glm::vec3 pivot = cam.Position + cam.GetFront() * cam.FocusDistance;
                const glm::vec3 front = -axes[hovered].Dir;
                float yaw = cam.GetYaw(), pitch = 0.0f;
                if (front.y > 0.5f) { yaw = -90.0f; pitch = 89.0f; }           // from below (pitch is clamped to 89)
                else if (front.y < -0.5f) { yaw = -90.0f; pitch = -89.0f; }    // from above: +X right, -Z up
                else yaw = glm::degrees(std::atan2(front.z, front.x));
                cam.SetOrientation(yaw, pitch);
                cam.Position = pivot - cam.GetFront() * cam.FocusDistance;
                cam.SetOrientation(yaw, pitch);                                 // again, to rebuild the view at the new position
                m_Renderer->ResetTemporalHistory();                             // a camera cut
            }
        }
        return over;
    }

    // The window being drawn is its dock node's selected tab (or not docked)
    static bool InFront() {
        ImGuiWindow* w = ImGui::GetCurrentWindow();
        return !w->DockNode || !w->DockNode->TabBar || w->DockNode->TabBar->SelectedTabId == w->TabId;
    }
    // Bring a docked window's tab to the front (focusing a hidden tab doesn't select it) and give it the focus
    static void FrontTab(const char* name) {
        if (ImGuiWindow* w = ImGui::FindWindowByName(name); w && w->DockNode && w->DockNode->TabBar)
            w->DockNode->TabBar->NextSelectedTabId = w->TabId;
        ImGui::SetNextWindowFocus();
    }

    // The Game view: the scene through its primary camera as the game draws it (m_GameRenderer), the scripts' UI,
    // subtitles, toasts and the loading screen over it; while playing it has the game's mouse and, focused, its keyboard.
    // Aspect: free (the panel's) or fixed with bars. Drawn only while it shows (OnUpdate renders it first).
    void DrawGamePanel() {
        if (!m_GameView) { m_GameVisible = m_GameHovered = m_GameFocused = false; return; }
        if (!m_GameViewHook.empty() && ++m_GameViewHookFrames >= 3) {      // MDB_GAME_VIEW (a few frames in: the windows exist)
            ImGuiWindow* sv = ImGui::FindWindowByName("###Viewport");
            if (m_GameViewHook == "split" && sv && sv->DockNode) {
                ImGuiID left = sv->DockNode->ID, right = 0;
                ImGui::DockBuilderSplitNode(left, ImGuiDir_Right, 0.5f, &right, &left);
                ImGui::DockBuilderDockWindow("Game", right);
                ImGui::DockBuilderFinish(left);
            }
            else if (m_GameViewHook == "float" || m_GameViewHook == "float-max" || m_GameViewHook == "float-restore") {
                if (m_GameViewHook != "float") m_GameMaximizeAt = 20;   // (maximized once its OS window exists)
                if (m_GameViewHook == "float-restore") m_GameRestoreAt = 80;   // (and back)
                const ImGuiViewport* mv = ImGui::GetMainViewport();
                ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
                ImGui::SetNextWindowPos(ImVec2(mv->Pos.x + mv->Size.x + 16.0f, mv->Pos.y + 40.0f), ImGuiCond_Always);
                ImGui::SetNextWindowSize(ImVec2(800.0f, 500.0f), ImGuiCond_Always);
            }
            m_GameViewHook.clear();
        }
        if (m_FocusGameTab > 0) { FrontTab("Game"); m_FocusGameTab--; }   // (asked again until it shows: a window docked this frame ignores it)
        if (ImGuiWindow* vp = ImGui::FindWindowByName("###Viewport"); vp && vp->DockId)
            ImGui::SetNextWindowDockID(vp->DockId, ImGuiCond_FirstUseEver);   // the first time: a tab beside the Scene view
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        const bool shown = ImGui::Begin("Game", &m_GameView, ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoScrollbar);
        if (m_GameMaximizeAt > 0 && --m_GameMaximizeAt == 0 && ImGui::GetWindowViewport() != ImGui::GetMainViewport())
            Engine::ImGuiLayer::ToggleMaximized(ImGui::GetWindowViewport()->ID);   // MDB_GAME_VIEW=float-max|float-restore
        if (m_GameRestoreAt > 0 && --m_GameRestoreAt == 0 && ImGui::GetWindowViewport() != ImGui::GetMainViewport())
            Engine::ImGuiLayer::ToggleMaximized(ImGui::GetWindowViewport()->ID);
        ImGui::PopStyleVar();
        m_GameVisible = shown && m_GameView;
        if (shown && InFront()) m_FocusGameTab = 0;
        if (!shown) { m_GameHovered = m_GameFocused = false; ImGui::End(); return; }

        static const char* kAspects[] = { "Free", "16:9", "16:10", "4:3", "21:9", "9:16 (portrait)" };
        static const float kRatios[] = { 0.0f, 16.0f / 9.0f, 16.0f / 10.0f, 4.0f / 3.0f, 21.0f / 9.0f, 9.0f / 16.0f };
        if (ImGui::BeginMenuBar()) {
            ImGui::Dummy(ImVec2(2.0f, 0.0f));
            if (ImGui::BeginMenu(kAspects[m_GameAspect])) {
                for (int i = 0; i < 6; i++) if (ImGui::MenuItem(kAspects[i], nullptr, m_GameAspect == i)) m_GameAspect = i;
                ImGui::EndMenu();
            }
            ImGui::SetItemTooltip("The picture's shape: the panel's own, or a fixed one with bars round it");
            if (ImGui::BeginMenu("Render Scale")) {
                ImGui::SetNextItemWidth(160);
                ImGui::SliderFloat("Scale", &m_GameRenderScale, 0.5f, 1.0f, "%.2f");
                ImGui::Checkbox("Dynamic resolution", &m_GameDynamicRes);
                if (m_GameDynamicRes) { ImGui::SetNextItemWidth(160); ImGui::SliderInt("Target FPS", &m_GameTargetFps, 30, 240); }
                ImGui::TextDisabled("Last frame: %.2f (%u x %u), GPU %.2f ms", m_GameRenderer->CurrentRenderScale(),
                    m_GameRenderer->GetRenderWidth(), m_GameRenderer->GetRenderHeight(), m_GameRenderer->GpuFrameMs());
                ImGui::EndMenu();
            }
            ImGui::MenuItem("Stats", nullptr, &m_ShowGameStats);
            if (ImGui::BeginMenu("Options")) {
                ImGui::MenuItem("Show on Play", nullptr, &m_FocusGameOnPlay);
                ImGui::SetItemTooltip("Play brings this view to the front and gives it the keyboard; Stop brings the Scene view back");
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }

        // The picture's place: the whole panel, or the largest rectangle of the chosen shape in it
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const ImVec2 area = ImGui::GetCursorScreenPos();
        ImVec2 size = ImVec2(std::max(avail.x, 1.0f), std::max(avail.y, 1.0f));
        if (const float r = kRatios[m_GameAspect]; r > 0.0f) {
            if (size.x / size.y > r) size.x = std::floor(size.y * r);
            else size.y = std::floor(size.x / r);
        }
        const ImVec2 origin(std::floor(area.x + (avail.x - size.x) * 0.5f), std::floor(area.y + (avail.y - size.y) * 0.5f));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(area, ImVec2(area.x + avail.x, area.y + avail.y), IM_COL32(0, 0, 0, 255));
        m_GameSize = size;
        m_GameOrigin = origin;
        ImGui::SetCursorScreenPos(origin);
        if (m_GameRendered) ImGui::Image((ImTextureID)(intptr_t)m_GameRenderer->GetOutput(), size, ImVec2(0, 1), ImVec2(1, 0));
        else {                                 // Edit mode: nothing runs here until Play
            ImGui::InvisibleButton("##nopicture", size);
            const char* msg = "The game runs here: press Play (Ctrl+P)";
            const ImVec2 ts = ImGui::CalcTextSize(msg);
            dl->AddText(ImVec2(origin.x + (size.x - ts.x) * 0.5f, origin.y + (size.y - ts.y) * 0.5f), IM_COL32(255, 255, 255, 110), msg);
        }
        if (m_GameRendered && !m_GameHasCamera)   // (no camera in the scene: the editor camera's view)
            dl->AddText(ImVec2(origin.x + 8.0f, origin.y + size.y - 22.0f), IM_COL32(255, 255, 255, 120),
                "No game camera: the editor camera's view (Create > Camera, Primary)");
        m_GameHovered = ImGui::IsItemHovered() && m_PlayState != PlayState::Edit;
        m_GameFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (m_PlayState != PlayState::Edit) {
            const ImU32 col = m_PlayState == PlayState::Play ? IM_COL32(255, 140, 0, 255) : IM_COL32(255, 215, 0, 255);
            dl->AddRect(ImVec2(origin.x + 1.5f, origin.y + 1.5f), ImVec2(origin.x + size.x - 1.5f, origin.y + size.y - 1.5f), col, 0.0f, 0, 3.0f);
            // kept while paused: the scripts did not run again
            DrawScriptUI(dl, m_GameFonts, m_Session->Scripts().UIItems(), origin, size, &m_UITextures);
            Engine::DrawSubtitles(dl, m_GameFonts, m_Session->Scripts().SubtitleLines(), m_Session->Scripts().Accessibility(), origin, size);
            Engine::DrawAchievementToasts(dl, m_GameFonts, Engine::Online::Toasts(), origin, size, &m_UITextures);
            if (m_LoadAlpha > 0.0f)
                DrawLoadingScreen(dl, m_GameFonts, m_Session->GetLoadingScreen(), m_LoadAlpha, m_LoadProgress, origin, size, &m_UITextures);
        }
        {
            float x, y, h;                    // the IME's candidates by a script text field's caret (window pixels of the OS window it is in)
            const ImVec2 base = ImGui::GetWindowViewport()->Pos;
            if (m_PlayState == PlayState::Play && m_GameFocused && m_Session->Scripts().ImeCaret(x, y, h))
                Engine::Input::SetImeCaret(true, origin.x - base.x + x * size.x, origin.y - base.y + y * size.y, h * size.y);
            else Engine::Input::SetImeCaret(false);
        }
        if (m_ShowGameStats && m_GameRendered) DrawStatsOverlay(origin, size);
        ImGui::End();
    }

    // The Scene view: the editor camera, shading modes, overlays, gizmos, picking. The window keeps its old id
    // ("###Viewport"), so layouts saved before the Game view keep its place.
    void DrawViewportPanel() {
        if (m_FocusSceneTab > 0) { FrontTab("###Viewport"); m_FocusSceneTab--; }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        const bool shown = ImGui::Begin("Scene###Viewport", nullptr, ImGuiWindowFlags_MenuBar);
        ImGui::PopStyleVar();
        m_SceneVisible = shown;
        if (shown && InFront()) m_FocusSceneTab = 0;
        if (!shown) {                                   // a tab behind another, or collapsed: nothing to draw or click
            m_ViewportHovered = m_ViewportFocused = false;
            if (m_NavMode != NavMode::None && !ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseDown(ImGuiMouseButton_Middle) &&
                !ImGui::IsMouseDown(ImGuiMouseButton_Right)) m_NavMode = NavMode::None;
            ImGui::End();
            return;
        }

        // The viewport's own menu: what is drawn over the scene, debug views, the camera
        if (ImGui::BeginMenuBar()) {
            ImGui::Dummy(ImVec2(2.0f, 0.0f));
            if (ImGui::BeginMenu("View")) {
                ImGui::MenuItem("Grid", nullptr, &m_ShowGrid);
                ImGui::SetItemTooltip("The ground grid on y = 0: 1 m lines, 10 m and 100 m lines further out,\nthe X axis in red and the Z axis in blue (editor only, never rendered)");
                ImGui::MenuItem("Camera Effects", nullptr, &m_EditCameraFx);
                ImGui::SetItemTooltip("Depth of field and motion blur (Scene Settings > Camera Effects) in the Scene view too.\nThe Game view always has them.");
                ImGui::MenuItem("Axis Gizmo", nullptr, &m_ShowAxisGizmo);
                ImGui::SetItemTooltip("The world axes in the lower left corner; click one to look along it");
                ImGui::MenuItem("Stats", nullptr, &m_ShowStatsOverlay);
                ImGui::MenuItem("Colliders", nullptr, &m_ShowColliders);
                ImGui::MenuItem("Camera Frustums", nullptr, &m_ShowFrustums);
                ImGui::MenuItem("Light Gizmos", nullptr, &m_ShowLightGizmos);
                ImGui::MenuItem("Grass Blockers", nullptr, &m_ShowGrassBlockers);
                ImGui::SetItemTooltip("Arrows for suns and lightbulbs for point lights (editor only, never rendered)");
                ImGui::MenuItem("Navigation Grid", nullptr, &m_ShowNavGrid);
                ImGui::MenuItem("Navigation Mesh", nullptr, &m_ShowNavMesh);
                ImGui::MenuItem("Fog of War", nullptr, &m_Renderer->ShowFog);   // off: see through the fog while play-testing
                ImGui::MenuItem("Selection Outline", nullptr, &m_ShowOutline);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Shading")) {
                static const char* kNames[] = { "Wireframe", "Solid", "Textured", "Rendered" };
                static const char* kKeys[] = { "1", "2", "3", "4" };
                for (int i = 0; i < 4; i++)
                    if (ImGui::MenuItem(kNames[i], kKeys[i], m_ViewMode == (ViewMode)i)) m_ViewMode = (ViewMode)i;
                ImGui::Separator();
                ImGui::MenuItem("X-Ray Wireframe", nullptr, &m_WireXRay);
                ImGui::TextDisabled("The Game view always shows Rendered");
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Debug")) {
                ImGui::MenuItem("Ambient Occlusion Only", nullptr, &m_Renderer->Post.AODebug);
                ImGui::MenuItem("Shadow Cascades", nullptr, &m_Renderer->Shadows().CascadeDebug);
                ImGui::MenuItem("LOD Levels", nullptr, &m_Scene.TintLodLevels);
                ImGui::SetItemTooltip("Tint Mesh Renderers by their level of detail: green = the main geometry,\n"
                    "then yellow, orange, red, purple for levels 1, 2, 3, 4+");
                ImGui::MenuItem("Light Clusters", nullptr, &m_Scene.ClusterDebug);
                ImGui::SetItemTooltip("Tint the picture by how many point lights each pixel weighs:\n"
                    "blue 1, green 2, yellow 4, orange 8, red 16 or more");
                ImGui::MenuItem("GPU Light Binning", nullptr, &m_Scene.GpuLightBinning);
                ImGui::SetItemTooltip("Sort point lights into clusters with a compute shader (off: on the CPU, to compare)");
                ImGui::MenuItem("Occlusion Culling", nullptr, &m_Scene.OcclusionCulling, Engine::OcclusionCulling::Supported());
                ImGui::MenuItem("Shadow Caster Culling", nullptr, &m_Scene.ShadowCasterCulling, Engine::OcclusionCulling::Supported());
                ImGui::SetItemTooltip("Leave out of the opaque passes what the depth shows is hidden (GPU, two-phase Hi-Z;\n"
                    "rests where little is hidden). Needs the depth pre-pass and the Rendered view.");
                ImGui::MenuItem("Shadow Atlas", nullptr, &m_ShowShadowAtlas);
                ImGui::SetItemTooltip("Show the shadow atlas in a corner: every shadowed light's squares (dark = near the light),\n"
                    "outlined and named (orange: point lights and wide spots, one square per cube face; blue: spots)");
                ImGui::MenuItem("Motion Vectors", nullptr, &m_Renderer->ShowMotionVectors);
                ImGui::SetItemTooltip("How far each pixel moved since the last frame (red = sideways, green = up/down;\n"
                    "black = still). Needs TAA on and the Rendered view.");
                if (ImGui::BeginMenu("Color Vision")) {
                    const char* names[] = { "Normal", "Protanopia (no red cones)", "Deuteranopia (no green cones)", "Tritanopia (no blue cones)" };
                    for (int i = 0; i < 4; i++) if (ImGui::MenuItem(names[i], nullptr, m_SimulateColorVision == i)) m_SimulateColorVision = i;
                    ImGui::EndMenu();
                }
                ImGui::SetItemTooltip("See the view as a colour-blind player would (Machado 2009): check that what matters\n"
                    "doesn't rely on red against green alone. Not saved.");
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Camera")) {
                if (ImGui::MenuItem("Frame Selected", "F")) FrameSelected();
                ImGui::SetNextItemWidth(160.0f);
                ImGui::SliderFloat("Orbit speed", &m_Camera->OrbitSensitivity, 0.05f, 1.0f);
                ImGui::MenuItem("Cull Like the Game Camera", nullptr, &m_EditorGameCulling);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hide small objects and shorten grass as the primary camera does\n(its Hide small objects and Grass distance), so the Viewport shows what the game draws");
                ImGui::TextDisabled("Alt + left / middle / right drag: orbit / pan / zoom");
                ImGui::EndMenu();
            }
            // The shading modes as a row of toggles on the right of the bar
            {
                static const char* kShort[] = { "Wire", "Solid", "Textured", "Rendered" };
                static const char* kTips[] = { "Wireframe (1; press again for X-ray)", "Solid: colours, no textures (2)",
                                               "Textured: colours and textures, simple light (3)", "Rendered: full lighting (4)" };
                const ImGuiStyle& st = ImGui::GetStyle();
                float w = 0.0f;
                for (const char* n : kShort) w += ImGui::CalcTextSize(n).x + st.FramePadding.x * 2.0f + st.ItemSpacing.x;
                const float x = ImGui::GetWindowContentRegionMax().x - w;
                if (x > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(x);
                for (int i = 0; i < 4; i++) {
                    const bool on = m_ViewMode == (ViewMode)i;
                    if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
                    else ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                    if (ImGui::SmallButton(kShort[i])) {
                        if (i == 0 && on) m_WireXRay = !m_WireXRay;
                        m_ViewMode = (ViewMode)i;
                    }
                    ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", kTips[i]);
                }
            }
            ImGui::EndMenuBar();
        }
        if (!m_Stages.empty()) DrawPrefabStageBar();   // prefab mode: where we are, Save, Back

        ImVec2 avail = ImGui::GetContentRegionAvail();
        m_ViewportSize = avail;

        ImGui::Image((ImTextureID)(intptr_t)m_Renderer->GetOutput(),
            avail, ImVec2(0, 1), ImVec2(1, 0));

        const bool imageHovered = ImGui::IsItemHovered();
        m_ViewportHovered = imageHovered;
        m_ViewportFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        m_ViewportOrigin = ImGui::GetItemRectMin();
        const ImVec2 origin = ImGui::GetItemRectMin();
        const ImVec2 size = ImGui::GetItemRectSize();
        AcceptViewportDrop(origin, size);              // assets dragged from the Assets panel
        if (m_PlayState != PlayState::Edit) {
            const ImU32 col = m_PlayState == PlayState::Play ? IM_COL32(255, 140, 0, 255) : IM_COL32(255, 215, 0, 255);
            ImGui::GetWindowDrawList()->AddRect(ImVec2(origin.x + 1.5f, origin.y + 1.5f),
                ImVec2(origin.x + size.x - 1.5f, origin.y + size.y - 1.5f),
                col, 0.0f, 0, 3.0f);
        }

        // ---- Maya-style navigation: Alt + LMB tumble / MMB track / RMB dolly, wheel dollies
        ImGuiIO& io = ImGui::GetIO();
        const bool alt = io.KeyAlt;

        if (m_NavMode == NavMode::None) {
            if (alt && imageHovered && !m_MouseLook) {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))   m_NavMode = NavMode::Orbit;
                else if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) m_NavMode = NavMode::Pan;
                else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))  m_NavMode = NavMode::Dolly;
            }
        }
        else {
            // Once started, the drag continues until the button is released (Alt can be let go)
            int button = m_NavMode == NavMode::Orbit ? ImGuiMouseButton_Left
                : m_NavMode == NavMode::Pan ? ImGuiMouseButton_Middle
                : ImGuiMouseButton_Right;
            if (ImGui::IsMouseDown(button)) {
                m_NavDx += io.MouseDelta.x;
                m_NavDy += io.MouseDelta.y;
            }
            else {
                m_NavMode = NavMode::None;
            }
        }
        if (imageHovered && !m_MouseLook) m_NavWheel += io.MouseWheel;

        const bool navigating = alt || m_NavMode != NavMode::None;

        if (m_ShowColliders) DrawColliders(origin, size);
        DrawJoints(origin, size);
        DrawRagdolls(origin, size);
        if (m_ShowFrustums) DrawCameraFrustums(origin, size);
        if (m_ShowLightGizmos) { DrawReflectionProbes(origin, size); DrawLightVolumes(origin, size); DrawSunGizmos(origin, size); DrawPointLightGizmos(origin, size); }
        if (m_ShowGrassBlockers) DrawGrassBlockers(origin, size);
        DrawLevelStreams(origin, size);
        DrawReverbZones(origin, size);
        DrawPerception(origin, size);
        DrawWaters(origin, size);
        DrawSplines(origin, size);
        DrawNavLinks(origin, size);
        DrawDecalBoxes(origin, size);
        if (m_ShowNavGrid && m_PlayState != PlayState::Edit) DrawNavGrid(origin, size);
        if (m_ShowNavMesh && m_PlayState != PlayState::Edit) DrawNavMesh(origin, size);
        if (m_ShowStatsOverlay) DrawStatsOverlay(origin, size);
        if (m_ShowShadowAtlas) DrawShadowAtlas(origin, size);

        // ---- Terrain brushes (a terrain selected and a tool chosen in the Inspector): they own the left button
        bool terrainTool = false;
        if (m_PlayState == PlayState::Edit && !m_MouseLook && m_Selected != entt::null &&
            m_Scene.Registry().valid(m_Selected) && m_Scene.Registry().all_of<Engine::TerrainComponent>(m_Selected))
            terrainTool = m_TerrainEditor.Viewport(m_Scene, m_Selected, ViewCamera(), origin, size, imageHovered, navigating, io.DeltaTime);

        // ---- Drag handles on a selected light's range and cone (before the gizmo, which they win over)
        const bool lightHandle = m_ShowLightGizmos && !terrainTool && !m_MouseLook &&
            LightHandles(origin, size, imageHovered && !navigating && !ImGuizmo::IsUsing());
        const bool splineHandle = !terrainTool && !m_MouseLook && !lightHandle &&
            SplineHandles(origin, size, imageHovered && !navigating && !ImGuizmo::IsUsing());

        // ---- Gizmo for the selected entity (not while looking through the game camera)
        bool gizmoBusy = false;
        m_GizmoBusy = false;
        if (!m_SelectTool && !terrainTool && m_Selected != entt::null && m_Scene.Registry().valid(m_Selected) && !m_MouseLook) {
            Engine::Entity e(m_Selected, &m_Scene);
            auto& t = e.Get<Engine::TransformComponent>();

            ImGuizmo::SetOrthographic(false);
            ImGuizmo::SetDrawlist();
            ImGuizmo::SetRect(origin.x, origin.y, size.x, size.y);

            glm::mat4 view = ViewCamera().GetView();
            glm::mat4 proj = ViewCamera().GetProjection();
            glm::mat4 model = m_Scene.GetWorldMatrix(m_Selected);   // the gizmo works in world space

            float snap = m_GizmoOp == ImGuizmo::ROTATE ? 15.0f : (m_GizmoOp == ImGuizmo::SCALE ? 0.1f : 0.5f);
            float snapValues[3] = { snap, snap, snap };

            ImGuizmo::Enable(!navigating && !lightHandle && !splineHandle);
            ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(proj), m_GizmoOp,
                m_GizmoLocal ? ImGuizmo::LOCAL : ImGuizmo::WORLD,
                glm::value_ptr(model), nullptr, m_Snap ? snapValues : nullptr);

            if (ImGuizmo::IsUsing()) {
                // The gizmo sits on the active entity; every selected entity gets the same change, so a group
                // moves together, and rotates and scales about the active one's pivot
                const glm::mat4 before = m_Scene.GetWorldMatrix(m_Selected);
                const glm::mat4 delta = model * glm::inverse(before);
                for (entt::entity r : SelectionRoots())
                    m_Scene.SetWorldMatrix(r, r == m_Selected ? model : delta * m_Scene.GetWorldMatrix(r));   // back to local transforms
            }
            gizmoBusy = ImGuizmo::IsOver() || ImGuizmo::IsUsing();
            m_GizmoBusy = ImGuizmo::IsUsing();
        }

        // ---- The axis gizmo in the lower left corner (clicking an axis looks along it)
        if (lightHandle || splineHandle) gizmoBusy = true;
        const bool overAxisGizmo = m_ShowAxisGizmo && DrawAxisGizmo(origin, size, imageHovered && !navigating && !gizmoBusy && !m_MouseLook);

        // ---- Click to select, drag on the scene for a selection box (not while using the gizmo)
        // Plain: select only that. Ctrl or Shift: add or remove it (a box adds everything inside it).
        auto& fb = m_Renderer->GetFramebuffer();
        if (imageHovered && !gizmoBusy && !terrainTool && !navigating && !overAxisGizmo && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !m_MouseLook) {
            m_BoxSelecting = true;
            m_BoxStart = ImGui::GetMousePos();
        }
        if (m_BoxSelecting) {
            const ImVec2 mouse = ImGui::GetMousePos();
            const bool dragged = std::abs(mouse.x - m_BoxStart.x) > 4.0f || std::abs(mouse.y - m_BoxStart.y) > 4.0f;
            const ImVec2 a(std::clamp(std::min(m_BoxStart.x, mouse.x), origin.x, origin.x + size.x), std::clamp(std::min(m_BoxStart.y, mouse.y), origin.y, origin.y + size.y));
            const ImVec2 b(std::clamp(std::max(m_BoxStart.x, mouse.x), origin.x, origin.x + size.x), std::clamp(std::max(m_BoxStart.y, mouse.y), origin.y, origin.y + size.y));
            if (dragged && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(a, b, IM_COL32(255, 140, 25, 30));
                dl->AddRect(a, b, IM_COL32(255, 140, 25, 200));
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || m_GizmoBusy) {
                m_BoxSelecting = false;
                const bool add = io.KeyCtrl || io.KeyShift;
                const int fbH = (int)fb.GetHeight();
                if (!m_GizmoBusy && dragged) {
                    // every entity with a visible pixel inside the box (entity-ID buffer, origin bottom-left)
                    const int x0 = (int)(a.x - origin.x), x1 = (int)(b.x - origin.x);
                    const int y0 = fbH - (int)(b.y - origin.y), y1 = fbH - (int)(a.y - origin.y);
                    if (!add) ClearSelection();
                    for (int id : fb.ReadEntityIDs(x0, y0, x1 - x0, y1 - y0))
                        AddToSelection(static_cast<entt::entity>(id));
                    // lights and grass blockers aren't rendered: their gizmo's centre counts
                    auto inBox = [&](const glm::vec3& w) {
                        ImVec2 p;
                        return ProjectToViewport(w, origin, size, p) && p.x >= a.x && p.x <= b.x && p.y >= a.y && p.y <= b.y;
                    };
                    if (m_ShowLightGizmos) {
                        for (const SunGizmo& g : GatherSunGizmos()) if (inBox(g.Pos)) AddToSelection(g.E);
                        for (auto [le, light] : m_Scene.Registry().view<Engine::PointLightComponent>().each())
                            if (inBox(glm::vec3(m_Scene.GetWorldMatrix(le)[3]))) AddToSelection(le);
                        for (auto [pe, pp] : m_Scene.Registry().view<Engine::ReflectionProbeComponent>().each())
                            if (inBox(glm::vec3(m_Scene.GetWorldMatrix(pe)[3]))) AddToSelection(pe);
                        for (auto [ve, vv] : m_Scene.Registry().view<Engine::LightProbeVolumeComponent>().each())
                            if (inBox(glm::vec3(m_Scene.GetWorldMatrix(ve)[3]))) AddToSelection(ve);
                    }
                    if (m_ShowGrassBlockers)
                        for (auto [ge, gb] : m_Scene.Registry().view<Engine::GrassBlockerComponent>().each())
                            if (inBox(glm::vec3(m_Scene.GetWorldMatrix(ge)[3]))) AddToSelection(ge);
                }
                else if (!m_GizmoBusy) {
                    const int px = (int)(m_BoxStart.x - origin.x);
                    const int py = fbH - 1 - (int)(m_BoxStart.y - origin.y);
                    const int id = fb.ReadEntityID(px, py);
                    entt::entity picked = id < 0 ? entt::null : static_cast<entt::entity>(id);
                    // a light's gizmo (drawn over the scene) wins over what is rendered behind it
                    {
                        if (const entt::entity g = LightGizmoAt(m_BoxStart, origin, size); g != entt::null) picked = g;   // each kind checks its own View toggle
                    }
                    if (add) ToggleSelected(picked);       // a click on nothing keeps the selection
                    else SelectOnly(picked);
                }
            }
        }
        ImGui::End();
    }
    bool m_BoxSelecting = false;     // the left button went down on the scene: a click or a selection box
    ImVec2 m_BoxStart{ 0.0f, 0.0f };

    // The standard layout (Unity / Godot style): Hierarchy left, Viewport centre, Console below it,
    // Inspector and Scene Settings as tabs on the right. Built when there is no editor.ini yet, or on
    // Window > Reset Layout.
    void BuildDefaultLayoutOnce(ImGuiID dockspace) {
        if (m_LayoutChecked && !m_ResetLayout) return;
        const bool force = m_ResetLayout;
        m_LayoutChecked = true;
        m_ResetLayout = false;
        if (!force && std::filesystem::exists("editor.ini")) {
            // A layout saved before the Game view: the Scene view (once "Viewport", now "Scene###Viewport") takes the old
            // Viewport's place, and the Game view a tab beside it
            if (!ImGui::FindWindowSettingsByID(ImHashStr("###Viewport")))
                if (ImGuiWindowSettings* old = ImGui::FindWindowSettingsByID(ImHashStr("Viewport")); old && old->DockId && ImGui::DockBuilderGetNode(old->DockId))
                    ImGui::DockBuilderDockWindow("Scene###Viewport", old->DockId);
            // A layout saved before the Game view: it goes where the Scene view is (a tab beside it)
            if (!ImGui::FindWindowSettingsByID(ImHashStr("Game")))
                if (ImGuiWindowSettings* sv = ImGui::FindWindowSettingsByID(ImHashStr("###Viewport")); sv && sv->DockId)
                    if (ImGui::DockBuilderGetNode(sv->DockId)) ImGui::DockBuilderDockWindow("Game", sv->DockId);
            return;
        }
        m_ShowHierarchy = m_ShowInspector = m_ShowSceneSettings = m_ShowConsole = m_ShowAssets = m_ShowUI = true;

        ImGui::DockBuilderRemoveNode(dockspace);
        ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(dockspace, ImGui::GetMainViewport()->WorkSize);

        ImGuiID center = dockspace;
        ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.24f, nullptr, &center);
        ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.20f, nullptr, &center);
        ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.24f, nullptr, &center);

        ImGui::DockBuilderDockWindow("Hierarchy", left);
        ImGui::DockBuilderDockWindow("Scene Settings", right);
        ImGui::DockBuilderDockWindow("Inspector", right);
        ImGui::DockBuilderDockWindow("Console", bottom);
        ImGui::DockBuilderDockWindow("Assets", bottom);
        ImGui::DockBuilderDockWindow("Scene###Viewport", center);
        ImGui::DockBuilderDockWindow("Game", center);   // a tab beside the Scene view (Play brings it to the front)
        ImGui::DockBuilderDockWindow("###DialogueEditor", center);   // a tab beside the Viewport: it wants room
        ImGui::DockBuilderDockWindow("###AnimGraphEditor", center);
        ImGui::DockBuilderFinish(dockspace);
        m_FocusInspector = true;           // the Inspector tab in front of Scene Settings
        m_FocusSceneTab = 30;            // the Scene view in front of the Game view
    }

    // ------------------------------------------------------------ editing several objects in the Inspector
    // The Inspector draws the active entity. With more than one selected, its values before and after drawing are compared
    // (as JSON: name, transform, components) and what changed is copied to every other selected entity: only the fields
    // that changed (a vector's single changed number: moving one in Y moves all in Y, each keeping its X and Z), a component
    // added is added where it is missing, one removed is removed. Others without the component are left alone.
    nlohmann::json InspectorValues(Engine::Entity e) {
        nlohmann::json j = Engine::ComponentsToJson(e, m_Resources->Registry());
        j["$name"] = e.Get<Engine::TagComponent>().Tag;
        j["$transform"] = Engine::TransformToJson(e.Get<Engine::TransformComponent>());
        return j;
    }
    // What changed from a to b: { "$set": v } / { "$idx": { "i": v } } (a number in an array of numbers) /
    // { "$sub": { key: delta, ... } } with { "$add": v } / { "$remove": true } for keys; null if nothing
    static nlohmann::json JsonDelta(const nlohmann::json& a, const nlohmann::json& b) {
        using json = nlohmann::json;
        if (a == b) return nullptr;
        if (a.is_object() && b.is_object()) {
            json sub = json::object();
            for (auto it = b.begin(); it != b.end(); ++it) {
                if (!a.contains(it.key())) sub[it.key()] = json{ { "$add", it.value() } };
                else if (json d = JsonDelta(a[it.key()], it.value()); !d.is_null()) sub[it.key()] = std::move(d);
            }
            for (auto it = a.begin(); it != a.end(); ++it)
                if (!b.contains(it.key())) sub[it.key()] = json{ { "$remove", true } };
            return json{ { "$sub", std::move(sub) } };
        }
        if (a.is_array() && b.is_array() && a.size() == b.size() &&
            std::all_of(a.begin(), a.end(), [](const json& v) { return v.is_number(); }) &&
            std::all_of(b.begin(), b.end(), [](const json& v) { return v.is_number(); })) {
            json idx = json::object();
            for (size_t i = 0; i < a.size(); i++) if (a[i] != b[i]) idx[std::to_string(i)] = b[i];
            return json{ { "$idx", std::move(idx) } };
        }
        return json{ { "$set", b } };
    }
    static void ApplyJsonDelta(nlohmann::json& target, const nlohmann::json& d) {
        if (auto s = d.find("$set"); s != d.end()) { target = *s; return; }
        if (auto ix = d.find("$idx"); ix != d.end()) {
            if (!target.is_array()) return;
            for (auto it = ix->begin(); it != ix->end(); ++it) {
                const size_t i = (size_t)std::stoul(it.key());
                if (i < target.size()) target[i] = it.value();
            }
            return;
        }
        if (auto sub = d.find("$sub"); sub != d.end() && target.is_object()) {
            for (auto it = sub->begin(); it != sub->end(); ++it) {
                const auto& kd = it.value();
                if (auto add = kd.find("$add"); add != kd.end()) { if (!target.contains(it.key())) target[it.key()] = *add; }
                else if (kd.contains("$remove")) target.erase(it.key());
                else if (target.contains(it.key())) ApplyJsonDelta(target[it.key()], kd);
            }
        }
    }
    // Copy the change `delta` (from the active entity) to `other`; returns true if it changed anything
    bool ApplyInspectorDelta(Engine::Entity other, const nlohmann::json& delta) {
        using namespace Engine;
        const nlohmann::json was = InspectorValues(other);
        nlohmann::json now = was;
        ApplyJsonDelta(now, delta);
        if (now == was) return false;
        const auto reg = m_Resources->Registry();
        if (now.value("$name", std::string()) != was.value("$name", std::string())) other.Get<TagComponent>().Tag = now["$name"];
        if (now["$transform"] != was["$transform"]) TransformFromJson(now["$transform"], other.Get<TransformComponent>());
        nlohmann::json comps = now;
        comps.erase("$name");
        comps.erase("$transform");
        bool removed = false;
        for (auto it = was.begin(); it != was.end(); ++it)
            if (it.key()[0] != '$' && !comps.contains(it.key())) removed = true;
        if (removed) {
            // A component went: there is no removal by name, so the entity's components are made again from the rest.
            // Not on a terrain (its unsaved sculpting would be read back from the file).
            if (other.Has<TerrainComponent>() && comps.contains("terrain")) {
                LOG_WARN("{}: not removed there (a terrain keeps its components while several are edited)", other.Get<TagComponent>().Tag);
                return false;
            }
            ClearComponents(other);
            ComponentsFromJson(comps, other, reg);
            return true;
        }
        for (auto it = comps.begin(); it != comps.end(); ++it) {
            auto w = was.find(it.key());
            if (w != was.end() && *w == it.value()) continue;
            if (it.key() == "terrain" && other.Has<TerrainComponent>()) continue;   // its data stays its own
            ComponentsFromJson(nlohmann::json{ { it.key(), it.value() } }, other, reg);   // that component, made again
        }
        return true;
    }
    // Fields whose values differ between the selected entities ("transform.position", "pointLight.intensity"), and
    // components only some of them have; worked out every 15 frames for the first 64 selected
    std::vector<std::string> m_MixedFields, m_PartlyShared;
    int m_MixedAge = 0;
    void UpdateMixedFields() {
        using namespace Engine;
        if (m_MixedAge-- > 0) return;
        m_MixedAge = 15;
        m_MixedFields.clear();
        m_PartlyShared.clear();
        std::vector<nlohmann::json> vals;
        for (entt::entity h : m_Selection) {
            if (!m_Scene.Registry().valid(h)) continue;
            vals.push_back(InspectorValues(Entity(h, &m_Scene)));
            if (vals.size() >= 64) break;
        }
        if (vals.size() < 2) return;
        std::set<std::string> keys;
        for (const auto& v : vals) for (auto it = v.begin(); it != v.end(); ++it) keys.insert(it.key());
        for (const std::string& k : keys) {
            size_t have = 0;
            for (const auto& v : vals) have += v.contains(k);
            if (k == "$name") { bool same = true; for (const auto& v : vals) same = same && v[k] == vals[0][k]; if (!same) m_MixedFields.push_back("name"); continue; }
            if (have < vals.size()) { m_PartlyShared.push_back(k); continue; }
            const nlohmann::json& first = vals[0][k];
            if (!first.is_object()) { for (const auto& v : vals) if (v[k] != first) { m_MixedFields.push_back(k); break; } continue; }
            std::set<std::string> fields;
            for (const auto& v : vals) for (auto it = v[k].begin(); it != v[k].end(); ++it) fields.insert(it.key());
            for (const std::string& f : fields)
                for (const auto& v : vals)
                    if (!v[k].contains(f) || !first.contains(f) || v[k][f] != first[f]) {
                        m_MixedFields.push_back((k == "$transform" ? std::string("transform") : k) + "." + f);
                        break;
                    }
        }
    }

    // The Inspector's model preview in its own window (its "Pop out" button): any size; closing the window docks it back
    void DrawPreviewWindow() {
        ImGui::SetNextWindowSize(ImVec2(720, 760), ImGuiCond_FirstUseEver);
        bool open = true;
        if (ImGui::Begin("Model Preview", &open)) m_Preview.Draw(ImGui::GetContentRegionAvail().y);
        ImGui::End();
        if (!open) m_Preview.PoppedOut = false;
    }

    void DrawInspectorPanel() {
        using namespace Engine;
        ImGui::SetNextWindowPos(ImVec2(940, 10), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(330, 520), ImGuiCond_FirstUseEver);
        if (m_FocusInspector) { ImGui::SetNextWindowFocus(); m_FocusInspector = false; }
        ImGui::Begin("Inspector", &m_ShowInspector);

        // A model file selected in Assets gets a preview at the bottom; the entity's fields scroll above it
        if (const std::string& sel = m_Assets.Selected(); sel != m_PreviewSource) {
            m_PreviewSource = sel;
            m_Preview.SetAsset(AssetBrowser::KindOf(sel) == AssetBrowser::Kind::Model || AssetBrowser::KindOf(sel) == AssetBrowser::Kind::Material ? sel : "");
        }
        float previewH = 0.0f;
        if (m_Preview.Active() && !m_Preview.PoppedOut) {
            const float availH = ImGui::GetContentRegionAvail().y;
            previewH = std::min(m_Preview.PreferredHeight(ImGui::GetContentRegionAvail().x), availH * 0.7f);
        }
        ImGui::BeginChild("##inspector_body", ImVec2(0.0f, previewH > 0.0f ? -previewH : 0.0f));
        auto endInspector = [&] {
            ImGui::EndChild();
            if (previewH > 0.0f) m_Preview.Draw(previewH);
            ImGui::End();
        };

        if (m_Selected == entt::null || !m_Scene.Registry().valid(m_Selected)) {
            m_Selected = entt::null;
            ImGui::TextDisabled("Nothing selected");
            endInspector();
            return;
        }

        Entity e(m_Selected, &m_Scene);
        bool deleteRequested = false;

        // Several selected: the fields show the active one (last picked); a change is copied to the others
        nlohmann::json multiBefore;
        if (m_Selection.size() > 1) {
            multiBefore = InspectorValues(e);
            UpdateMixedFields();
            ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.3f, 1.0f), "Editing %zu objects", m_Selection.size());
            ImGui::SameLine();
            ImGui::TextDisabled("(values shown: %s)", e.Get<TagComponent>().Tag.c_str());
            ImGui::SetItemTooltip("A field you change here changes on every selected object that has it\n"
                                  "(only that field: moving them in Y keeps each one's X and Z).\n"
                                  "Components added or removed here are added to / removed from all of them.\n"
                                  "Ctrl+click an object to deselect it.");
            auto list = [](const std::vector<std::string>& v) {
                std::string s;
                for (size_t i = 0; i < v.size() && i < 8; i++) s += (i ? ", " : "") + v[i];
                if (v.size() > 8) s += ", ...";
                return s;
            };
            if (!m_MixedFields.empty()) ImGui::TextDisabled("Different values: %s", list(m_MixedFields).c_str());
            if (!m_PartlyShared.empty()) ImGui::TextDisabled("Not on all of them: %s", list(m_PartlyShared).c_str());
        }

        // Name
        {
            auto& tag = e.Get<TagComponent>();
            char buf[128];
            std::snprintf(buf, sizeof(buf), "%s", tag.Tag.c_str());
            if (ImGui::InputText("Name", buf, sizeof(buf))) tag.Tag = buf;
        }
        DrawPrefabSection(e);

        // Transform
        if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
            const entt::entity parent = m_Scene.GetParent(e.GetHandle());
            if (parent != entt::null) {
                ImGui::TextDisabled("Relative to %s", m_Scene.Registry().get<TagComponent>(parent).Tag.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("Unparent")) m_Scene.SetParent(e.GetHandle(), entt::null, true);
            }
            auto& t = e.Get<TransformComponent>();
            ImGui::DragFloat3("Position", &t.Position.x, 0.05f);

            glm::vec3 deg = glm::degrees(t.Rotation);
            if (ImGui::DragFloat3("Rotation", &deg.x, 0.5f)) t.Rotation = glm::radians(deg);

            ImGui::DragFloat3("Scale", &t.Scale.x, 0.02f, 0.01f, 100.0f);
            if (e.Has<SpinComponent>())  ImGui::TextDisabled("Rotation is driven by Spin");
            if (e.Has<OrbitComponent>()) ImGui::TextDisabled("Position is driven by Orbit");
        }

        if (e.Has<MeshRendererComponent>() &&
            ImGui::CollapsingHeader("Mesh Renderer", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& mr = e.Get<MeshRendererComponent>();
            // Geometry: a built-in shape or any model file under Assets/Models (listed when opened)
            {
                const auto registry = m_Resources->Registry();
                std::string current = registry.GeometryName(mr.Geometry);
                if (current.rfind("model:", 0) == 0) current = current.substr(6);
                if (ImGui::BeginCombo("Geometry", current.empty() ? "(custom)" : current.c_str())) {
                    for (const char* builtin : { "cube", "sphere", "plane", "grid", "capsule", "cylinder", "cone" })
                        if (ImGui::Selectable(builtin, current == builtin)) {
                            DropFileLods(mr);                      // the old model's own levels don't fit a shape
                            mr.Geometry = registry.FindGeometry(builtin);
                            mr.LocalOffset = glm::mat4(1.0f);
                            mr.UseModelMaterials = false;
                        }
                    ImGui::Separator();
                    // Every model file under Assets/Models, subfolders too (2 m across, standing on the origin; kit
                    // pieces as they are; a file's own levels of detail are filled in)
                    for (const auto& file : ListModelFiles())
                        if (ImGui::Selectable(file.c_str(), current == file)) AssignModel(mr, file);
                    ImGui::EndCombo();
                }
                if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Model }); !drop.empty()) AssignModel(mr, drop);   // dragged from Assets
            }
            DrawMaterialSlots(e, mr);
            ImGui::SeparatorText("Rendering");
            ImGui::Checkbox("Cast shadows", &mr.CastShadows);
            ImGui::Checkbox("Static", &mr.Static);
            ImGui::SetItemTooltip("Never moves or changes during Play: merged with other static\n"
                "parts of the same material when Play starts (fewer draws)");
            ImGui::SameLine();
            ImGui::Checkbox("Double-sided", &mr.DoubleSided);
            if (mr.Static) {
                ImGui::SliderFloat("Lightmap scale", &mr.LightmapScale, 0.0f, 4.0f, mr.LightmapScale <= 0.0f ? "no lightmap" : "x %.2f");
                mr.LightmapScale = std::max(mr.LightmapScale, 0.0f);
                ImGui::SetItemTooltip("Lightmap detail on this object (Scene Settings > Baked Lighting); 0 = none");
                if (m_Scene.LightmapFor(e.GetHandle(), mr).Geometry) { ImGui::SameLine(); ImGui::TextDisabled("baked"); }
            }
            ImGui::SetItemTooltip("Draw the back faces too, lit from their own side, so a single plane\n"
                "(a leaf, a sign, cloth) is visible from behind. Back faces cost extra only on this object.");
            if (mr.Static) {
                // Grass fields with "Avoid static objects" leave out this object's footprint
                ImGui::Checkbox("Blocks grass", &mr.BlocksGrass);
                ImGui::SetItemTooltip("Grass (Avoid static objects) leaves out this object's footprint: the outline of\n"
                    "its vertices near the ground. Off: grass grows right through or under it.");
                if (mr.BlocksGrass) {
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
                    ImGui::DragFloat("##grassmargin", &mr.GrassMargin, 0.01f, -2.0f, 10.0f, "margin %.2f m");
                    ImGui::SetItemTooltip("Grow the grass-free footprint by this much (negative: shrink it, so grass\n"
                        "reaches in under the edges)");
                }
            }
            if (!mr.DoubleSided && mr.UseModelMaterials && mr.Geometry) {
                uint32_t doubleSided = 0;
                for (uint32_t i = 0; i < mr.Geometry->SubmeshCount(); i++)
                    if (const auto* m = mr.Geometry->GetSubmeshMaterial(i); m && m->DoubleSided) doubleSided++;
                if (doubleSided) ImGui::TextDisabled("%u model material(s) are double-sided (from the file)", doubleSided);
            }
            ImGui::DragFloat("Wind", &mr.Wind, 0.01f, 0.0f, 5.0f);
            ImGui::SetItemTooltip("Sway in the scene's wind (Scene Settings > Wind): 0 = still, 1 = a tree.\n"
                "The top of the mesh moves most, its base stays put.");
            DrawLodSettings(mr);
            DrawBlendShapes(e, mr);
            {
                // Transparency
                static const char* modes[] = { "Opaque", "Cutout (alpha test)", "Blend (see-through)" };
                int mode = (int)mr.Alpha;
                if (ImGui::Combo("Alpha", &mode, modes, IM_ARRAYSIZE(modes))) mr.Alpha = (AlphaMode)mode;
                if (ImGui::SliderFloat("Opacity", &mr.Opacity, 0.0f, 1.0f) && mr.Opacity < 1.0f && mr.Alpha == AlphaMode::Opaque)
                    mr.Alpha = AlphaMode::Blend;                  // dragging opacity down means see-through
                if (mr.Alpha == AlphaMode::Cutout) ImGui::SliderFloat("Alpha cutoff", &mr.AlphaCutoff, 0.0f, 1.0f);
                if (mr.Alpha == AlphaMode::Opaque && mr.Opacity < 1.0f)
                    ImGui::TextDisabled("Opacity is used by Cutout and Blend only");
            }
        }

        if (e.Has<PointLightComponent>() &&
            ImGui::CollapsingHeader(e.Get<PointLightComponent>().IsSpot() ? "Spot Light###PointLight" : "Point Light###PointLight", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& l = e.Get<PointLightComponent>();
            ImGui::Checkbox("Casts shadows", &l.CastShadows);
            ImGui::ColorEdit3("Light color", &l.Color.x);
            ImGui::SliderFloat("Intensity", &l.Intensity, 0.0f, 5.0f);
            // Range: where the light fades to nothing. 0 = automatic (from the brightness); smaller is cheaper
            char rangeFmt[48];
            if (l.Range <= 0.0f) std::snprintf(rangeFmt, sizeof rangeFmt, "auto (%.0f m)", Engine::AutoPointLightRange(l.Color * l.Intensity));
            else std::snprintf(rangeFmt, sizeof rangeFmt, "%%.1f m");
            ImGui::DragFloat("Range", &l.Range, 0.1f, 0.0f, 200.0f, rangeFmt, ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Where the light fades to nothing (0 = automatic, from its brightness).\n"
                                  "Many lights: give them small ranges, so each pixel weighs only a few.");
            ImGui::DragFloat("Size", &l.Radius, 0.005f, 0.0f, 5.0f, l.Radius > 0.0f ? "%.2f m" : "0 (a point)", ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The light's radius: a glowing ball instead of a point. Highlights get wider, and shadows\n"
                                  "soften the further they fall from what casts them (sharp at contact).");
            ImGui::Checkbox("Contact shadows", &l.ContactShadows);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("A short ray through the screen's depth towards the light darkens what shadow maps miss:\n"
                                  "small things and the gap under an object. Only for lights that cast shadows.\n"
                                  "Length: Scene Settings > Shadows > Contact shadows.");
            ImGui::Checkbox("Baked shadows", &l.BakedShadows);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("A lightmap bake keeps this light's shadows on lightmapped surfaces (a shadowmask channel):\n"
                                  "they show where it has no shadow maps (Cast shadows off, or past the shadow atlas's lights).\n"
                                  "Up to three such lights may overlap; the bake warns about the rest.");
            // Area lights: a tube along local X, or a rect (local X by Y) shining along -Z
            {
                static const char* shapes[] = { "Sphere (point)", "Tube", "Rectangle" };
                int shape = (int)l.Shape;
                if (ImGui::Combo("Shape", &shape, shapes, 3)) l.Shape = (Engine::LightShape)shape;
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Sphere: a point, or a ball of the Size above. Tube: a glowing bar along local X (Size = its\n"
                                      "thickness). Rectangle: a panel, local X by Y, shining one way along local -Z (a window, a\n"
                                      "screen, a ceiling panel). Highlights take the shape; shadows soften with its size.");
                if (l.Shape == Engine::LightShape::Tube)
                    ImGui::DragFloat("Length", &l.Size.x, 0.01f, 0.0f, 100.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
                else if (l.Shape == Engine::LightShape::Rect) {
                    ImGui::DragFloat("Width", &l.Size.x, 0.01f, 0.0f, 100.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
                    ImGui::DragFloat("Height", &l.Size.y, 0.01f, 0.0f, 100.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
                }
            }
            // Spot: a cone along local -Z (aim it with Rotate, like the sun); not for shaped lights
            bool spot = l.IsSpot();
            if (l.Shape == Engine::LightShape::Sphere) {
                if (ImGui::Checkbox("Spot light", &spot)) l.SpotAngle = spot ? 45.0f : 0.0f;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("A cone instead of every way: it shines along local -Z (aim it with Rotate, E).");
            }
            if (spot) {
                ImGui::SliderFloat("Cone angle", &l.SpotAngle, 1.0f, 179.0f, "%.0f deg", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("The cone's full angle, edge to edge");
                ImGui::SliderFloat("Soft edge", &l.SpotBlend, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much of the cone fades out towards its edge (0 = a hard edge, 1 = from the middle)");
            }
            // Cookie: an image the light shines through (spots: along the cone; points: a panorama round the light)
            const auto registry = m_Resources->Registry();
            auto shortName = [&](const std::shared_ptr<Engine::Texture2D>& t) {
                std::string n = t ? registry.TextureName(t) : "(none)";
                return n.rfind("texture:", 0) == 0 ? n.substr(8) : n;
            };
            const std::filesystem::path assets = std::filesystem::u8path(Projects::Current().AssetDir());
            std::string current = shortName(l.Cookie);
            if (ImGui::BeginCombo("Cookie", current.c_str())) {
                if (ImGui::Selectable("(none)", !l.Cookie)) l.Cookie = nullptr;
                std::error_code ec;
                for (const auto& file : std::filesystem::recursive_directory_iterator(assets / "Textures", ec)) {
                    const std::string rel = "Textures/" + std::filesystem::relative(file.path(), assets / "Textures", ec).generic_string();
                    if (AssetBrowser::KindOf(rel) != AssetBrowser::Kind::Texture) continue;
                    if (ImGui::Selectable(rel.c_str(), current == rel))
                        if (auto t = m_Resources->LoadTexture(rel)) l.Cookie = t;
                }
                ImGui::EndCombo();
            }
            if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Texture }); !drop.empty())
                if (auto t = m_Resources->LoadTexture(drop)) l.Cookie = t;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(spot
                ? "An image the light shines through (a window frame, leaves, stained glass):\n"
                  "projected along the cone, its top along the entity's local +Y. Drop a texture here."
                : "An image the light shines through (a pierced lantern, a cage): a 2:1 panorama\n"
                  "wrapped round the light, its middle along local -Z, its top along local +Y. Drop a texture here.");
            if (l.Cookie) {
                int grid[2] = { l.CookieColumns, l.CookieRows };
                if (ImGui::DragInt2("Flipbook frames", grid, 0.05f, 1, 64, "%d", ImGuiSliderFlags_AlwaysClamp)) {
                    l.CookieColumns = grid[0];
                    l.CookieRows = grid[1];
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("An animated cookie: the image is a grid of frames, columns x rows\n(left to right, top row first). 1 x 1 = a still image.");
                if (l.CookieColumns * l.CookieRows > 1) {
                    ImGui::DragFloat("Frames a second", &l.CookieFps, 0.1f, 0.0f, 240.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 holds the frame below");
                    ImGui::SliderInt(l.CookieFps > 0.0f ? "First frame" : "Frame", &l.CookieFrame, 0, l.CookieColumns * l.CookieRows - 1);
                }
            }
            // Profile: an IES file (how bright the light is in each direction)
            current = shortName(l.Profile);
            if (ImGui::BeginCombo("Light profile", current.c_str())) {
                if (ImGui::Selectable("(none)", !l.Profile)) l.Profile = nullptr;
                std::error_code ec;
                int listed = 0;
                for (const auto& file : std::filesystem::recursive_directory_iterator(assets, ec)) {
                    std::string ext = file.path().extension().string();
                    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
                    if (ext != ".ies") continue;
                    const std::string rel = std::filesystem::relative(file.path(), assets, ec).generic_string();
                    if (ImGui::Selectable(rel.c_str(), current == rel))
                        if (auto t = m_Resources->LoadTexture(rel)) l.Profile = t;
                    if (++listed >= 500) break;
                }
                if (listed == 0) ImGui::TextDisabled("No .ies files under Assets");
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("An IES light profile (.ies, as lamp makers publish them): the light's brightness in\n"
                "each direction. 0 degrees is along local -Z: aim a ceiling light down (Rotate X -90).");
        }

        if (e.Has<DirectionalLightComponent>() &&
            ImGui::CollapsingHeader("Directional Light", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& d = e.Get<DirectionalLightComponent>();
            ImGui::ColorEdit3("Sun color", &d.Color.x);
            ImGui::SliderFloat("Sun intensity", &d.Intensity, 0.0f, 3.0f);
            ImGui::Checkbox("Casts shadows", &d.CastShadows);
            ImGui::TextDisabled("Aim with Rotate (E). Light travels along local -Z.");
        }

        if (e.Has<SpinComponent>() &&
            ImGui::CollapsingHeader("Spin", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::DragFloat3("Speed (rad/s)", &e.Get<SpinComponent>().Speed.x, 0.02f);
            if (ImGui::Button("Remove Spin")) e.Remove<SpinComponent>();
        }

        if (e.Has<OrbitComponent>() &&
            ImGui::CollapsingHeader("Orbit", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& o = e.Get<OrbitComponent>();
            ImGui::DragFloat3("Center", &o.Center.x, 0.05f);
            ImGui::SliderFloat("Radius", &o.Radius, 0.0f, 10.0f);
            ImGui::SliderFloat("Height", &o.Height, -5.0f, 10.0f);
            ImGui::SliderFloat("Orbit speed", &o.Speed, -5.0f, 5.0f);
            if (ImGui::Button("Remove Orbit")) e.Remove<OrbitComponent>();
        }

        if (e.Has<RigidBodyComponent>() && ImGui::CollapsingHeader("Rigid Body", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& rb = e.Get<RigidBodyComponent>();
            int type = (int)rb.Type;
            if (ImGui::Combo("Type", &type, "Static\0Dynamic\0Kinematic\0")) rb.Type = (BodyType)type;
            ShapeFields(e, rb.Shape, rb.Size, rb.Center, true, rb.Type == BodyType::Dynamic && !rb.IsTrigger);

            if (rb.Type == BodyType::Dynamic) ImGui::DragFloat("Mass", &rb.Mass, 0.05f, 0.01f, 1000.0f);
            ImGui::SliderFloat("Friction", &rb.Friction, 0.0f, 1.0f);
            ImGui::SliderFloat("Bounciness", &rb.Restitution, 0.0f, 1.0f);
            ImGui::Checkbox("Trigger", &rb.IsTrigger);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Reports overlaps to scripts (on_trigger_enter / exit) instead of colliding.\n"
                    "Triggers follow their transform like kinematic bodies and detect dynamic bodies and characters.");
            if (rb.IsTrigger) {
                ImGui::Indent();
                ImGui::Checkbox("Detect kinematic", &rb.DetectKinematic);
                ImGui::SetItemTooltip("Also reports kinematic bodies: moving platforms, doors, scripted movers.\nApplies on the next Play.");
                ImGui::SameLine();
                ImGui::Checkbox("Detect static", &rb.DetectStatic);
                ImGui::SetItemTooltip("Also reports static bodies (level geometry): a trigger moved into a wall.\n"
                    "Off by default: a trigger touching the floor would report the floor. Applies on the next Play.");
                ImGui::Unindent();
            }
            if (rb.Type == BodyType::Dynamic) {
                ImGui::SameLine();
                ImGui::Checkbox("Lock rotation", &rb.LockRotation);
                ImGui::SetItemTooltip("Physics only moves it, never turns it: for characters (a pushed box\n"
                    "would tip over). Scripts can still turn it. Applies on the next Play.");
            }
            if (rb.Type != BodyType::Static && !rb.IsTrigger) {
                if (rb.Type == BodyType::Kinematic) ImGui::SameLine();
                ImGui::Checkbox("Nav obstacle", &rb.NavObstacle);
                ImGui::SetItemTooltip("The navigation grid treats it as part of the level (like a static body) and is\n"
                    "baked again round it when it moves: doors, crates pushed about. Applies on the next Play.");
            }
            if (rb.Type == BodyType::Dynamic && !rb.IsTrigger) {
                ImGui::DragFloat("Buoyancy", &rb.Buoyancy, 0.01f, 0.0f, 10.0f);
                ImGui::SetItemTooltip("In Water: 1 = neither floats nor sinks, more floats higher (1.5: about a third\n"
                    "above the surface), less sinks (a stone: 0.4). Times the water's Density.");
                if (m_PlayState != PlayState::Edit) {
                    WaterState s;
                    if (m_Session->Physics().GetWaterState(e.GetHandle(), s)) { ImGui::SameLine(); ImGui::TextDisabled("%.0f%% under water", s.Submerged * 100.0f); }
                }
            }

            if (ImGui::Button("Remove##rb")) e.Remove<RigidBodyComponent>();
            if (rb.Type != BodyType::Static && (e.Has<SpinComponent>() || e.Has<OrbitComponent>()) && rb.Type == BodyType::Dynamic)
                ImGui::TextDisabled("Physics overrides Spin/Orbit on dynamic bodies");
            if (m_PlayState != PlayState::Edit) ImGui::TextDisabled("Changes apply on the next Play");
            if (e.Has<CharacterControllerComponent>()) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Ignored: the Character Controller is this entity's body");
        }

        if (e.Has<CharacterControllerComponent>() && ImGui::CollapsingHeader("Character Controller", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& c = e.Get<CharacterControllerComponent>();
            ImGui::PushID("character");
            ImGui::DragFloat("Radius", &c.Radius, 0.01f, 0.05f, 5.0f, "%.2f m");
            ImGui::DragFloat("Height", &c.Height, 0.01f, 0.1f, 10.0f, "%.2f m");
            ImGui::SetItemTooltip("Total, caps included");
            ImGui::DragFloat3("Center", &c.Center.x, 0.01f);
            ImGui::SetItemTooltip("The capsule's centre from the entity's origin. (0, height / 2, 0) puts the origin at the feet.");
            ImGui::SameLine();
            if (ImGui::SmallButton("Feet")) c.Center = glm::vec3(0.0f, 0.5f * c.Height, 0.0f);
            ImGui::SetItemTooltip("Put the origin at the bottom of the capsule");
            ImGui::SliderFloat("Max slope", &c.MaxSlope, 0.0f, 89.0f, "%.0f deg");
            ImGui::SetItemTooltip("Steeper ground is a wall: it slides down it");
            ImGui::DragFloat("Step height", &c.StepHeight, 0.01f, 0.0f, 2.0f, "%.2f m");
            ImGui::SetItemTooltip("Walks up steps (and kerbs, stairs) this tall");
            ImGui::DragFloat("Stick down", &c.StickDown, 0.01f, 0.0f, 2.0f, "%.2f m");
            ImGui::SetItemTooltip("Stays on the ground walking down slopes and steps up to this deep (0 = never)");
            ImGui::DragFloat("Mass", &c.Mass, 0.5f, 0.1f, 1000.0f, "%.1f kg");
            ImGui::SetItemTooltip("How hard it presses on what it stands on. When characters push each other they share the speed by mass:\n"
                "70 kg walking into 70 kg moves both at half its speed; 700 kg into 70 kg barely slows down.");
            ImGui::DragFloat("Push strength", &c.PushStrength, 5.0f, 0.0f, 100000.0f, "%.0f N");
            ImGui::SetItemTooltip("The most force it pushes dynamic bodies with (0 = it can't push)");
            ImGui::Checkbox("Pushable", &c.Pushable);
            ImGui::SetItemTooltip("Other characters walking into it push it out of the way.\nOff: it never gives way (a guard, a statue that walks), like a wall to them.");
            ImGui::Checkbox("Avoid others", &c.Avoid);
            ImGui::SetItemTooltip("Steers its move round other characters instead of walking into them (for NPCs).\n"
                "Characters that don't avoid (the player) and ones standing still are left to it to go round.\n"
                "Walls and other static geometry are kept out of its way while it steers.");
            if (c.Avoid) {
                ImGui::SliderFloat("Avoid priority", &c.AvoidPriority, 0.0f, 1.0f, "%.2f");
                ImGui::SetItemTooltip("Two avoiding characters share the steering by this: 1 = the others make way for it, 0 = it makes way");
                ImGui::DragFloat("Look ahead", &c.AvoidHorizon, 0.05f, 0.1f, 10.0f, "%.2f s");
                ImGui::SetItemTooltip("How many seconds ahead it looks for characters it would walk into.\nLonger turns away earlier and wider; shorter only at the last moment.");
                ImGui::DragFloat("Make way", &c.AvoidYield, 0.05f, 0.0f, 10.0f, "%.2f m/s");
                ImGui::SetItemTooltip("Standing still, it steps aside this fast for a character that is about to walk into it\n"
                    "(one that can't or doesn't go round: a narrow way, the player). 0 = it holds its ground.");
            }
            ImGui::DragFloat("Gravity scale", &c.GravityScale, 0.01f, -10.0f, 10.0f);
            ImGui::Checkbox("Swims", &c.Swim);
            ImGui::SetItemTooltip("In water deeper than Swim depth it swims: no gravity, it floats with its feet that deep,\n"
                "drifts with the water and moves slower (a move's y dives and rises). Off: it wades and sinks.");
            if (c.Swim) {
                ImGui::DragFloat("Swim depth", &c.SwimDepth, 0.01f, 0.05f, 10.0f, "%.2f m");
                ImGui::SetItemTooltip("Metres of water over its feet at which it starts to swim; it floats with its feet this deep");
                ImGui::SliderFloat("Swim speed", &c.SwimSpeed, 0.0f, 2.0f, "x %.2f");
            }
            if (m_PlayState != PlayState::Edit && m_Session) {
                const CharacterState s = m_Session->Physics().GetCharacterState(e.GetHandle());
                ImGui::TextDisabled("%s, %.2f m/s", s.Swimming ? "swimming" : s.Grounded ? "grounded" : s.OnSteepGround ? "on steep ground" : "in the air",
                    glm::length(glm::vec2(s.Velocity.x, s.Velocity.z)));
                if (s.Water != entt::null) { ImGui::SameLine(); ImGui::TextDisabled("(%.2f m of water)", s.WaterDepth); }
            }
            if (ImGui::Button("Remove##character")) e.Remove<CharacterControllerComponent>();
            ImGui::PopID();
        }

        if (e.Has<ParticleEmitterComponent>() && ImGui::CollapsingHeader("Particle Emitter", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& pe = e.Get<ParticleEmitterComponent>();
            ImGui::PushID("particles");
            // Presets and live controls
            if (ImGui::BeginCombo("Preset", "Apply a preset...")) {
                for (const auto& name : ParticlePresetNames())
                    if (ImGui::Selectable(name.c_str())) ApplyParticlePreset(pe, name);
                ImGui::EndCombo();
            }
            if (ImGui::Button("Burst")) pe.PendingBurst += pe.Burst > 0 ? pe.Burst : 20;
            ImGui::SetItemTooltip("Emit a burst now (the Burst count, or 20)");
            ImGui::SameLine();
            if (ImGui::Button("Clear")) { pe.Particles.clear(); pe.GpuReset = true; pe.GpuSpawn = 0; }
            ImGui::SameLine();
            if (ImGui::Button("Restart")) { pe.Particles.clear(); pe.Started = false; pe.SpawnCarry = 0.0f; pe.GpuReset = true; pe.GpuSpawn = 0; }
            ImGui::SameLine();
            ImGui::TextDisabled("%zu / %d alive", pe.Particles.size() + (pe.Gpu ? (size_t)pe.GpuAlive : 0), pe.MaxParticles);
            if (ImGui::Checkbox("Simulate on the GPU", &pe.Gpu)) pe.GpuReset = true;
            ImGui::SetItemTooltip("Compute shaders: hundreds of thousands of particles (not sorted: best additive).\nThe web build simulates them on the CPU.");

            ImGui::SeparatorText("Emission");
            ImGui::Checkbox("Emitting", &pe.Emitting);
            ImGui::SameLine();
            ImGui::Checkbox("World space", &pe.WorldSpace);
            ImGui::SetItemTooltip("On: particles stay where they were emitted. Off: they move with the entity.");
            ImGui::DragFloat("Rate", &pe.Rate, 0.5f, 0.0f, 2000.0f, "%.1f / s");
            ImGui::DragInt("Burst at start", &pe.Burst, 1.0f, 0, 5000);
            ImGui::DragInt("Max particles", &pe.MaxParticles, pe.Gpu ? 100.0f : 5.0f, 1, pe.Gpu ? 1048576 : 20000);
            static const char* shapes[] = { "Point", "Sphere", "Box" };
            int shape = (int)pe.Shape;
            if (ImGui::Combo("Shape", &shape, shapes, IM_ARRAYSIZE(shapes))) pe.Shape = (EmitShape)shape;
            if (pe.Shape == EmitShape::Sphere) ImGui::DragFloat("Radius", &pe.ShapeSize.x, 0.01f, 0.0f, 100.0f);
            else if (pe.Shape == EmitShape::Box) ImGui::DragFloat3("Box size", &pe.ShapeSize.x, 0.01f, 0.0f, 100.0f);

            ImGui::SeparatorText("Motion");
            ImGui::DragFloat2("Lifetime", &pe.Lifetime.x, 0.02f, 0.01f, 60.0f, "%.2f s");
            ImGui::DragFloat2("Speed", &pe.Speed.x, 0.05f, 0.0f, 100.0f, "%.2f m/s");
            ImGui::DragFloat3("Direction", &pe.Direction.x, 0.02f, -1.0f, 1.0f);
            ImGui::SliderFloat("Spread", &pe.Spread, 0.0f, 180.0f, "%.0f deg");
            ImGui::DragFloat("Gravity", &pe.GravityScale, 0.01f, -5.0f, 5.0f);
            ImGui::SetItemTooltip("1 = falls like a dropped object, negative = rises");
            ImGui::DragFloat("Drag", &pe.Drag, 0.01f, 0.0f, 20.0f);
            ImGui::DragFloat2("Spin", &pe.SpinSpeed.x, 1.0f, -1000.0f, 1000.0f, "%.0f deg/s");
            ImGui::DragFloat("Turbulence", &pe.Turbulence, 0.05f, -50.0f, 50.0f, "%.2f m/s2");
            ImGui::SetItemTooltip("A swirling push (curl noise, drifting over time): snow, dust motes, magic");
            if (pe.Turbulence != 0.0f) ImGui::DragFloat("Swirl size", &pe.TurbulenceScale, 0.05f, 0.01f, 100.0f, "%.2f m");
            if (pe.Gpu) {
                ImGui::Checkbox("Collide with the scene", &pe.Collide);
                ImGui::SetItemTooltip("Bounce off what the camera sees (the depth buffer): rain on the ground, sparks off walls.\nParticles out of view or behind something pass through.");
                if (pe.Collide) ImGui::SliderFloat("Bounce", &pe.Bounce, 0.0f, 1.0f);
            }

            ImGui::SeparatorText("Look");
            ImGui::DragFloat2("Size", &pe.Size.x, 0.005f, 0.0f, 50.0f, "%.3f m");
            ImGui::DragFloat("End size", &pe.EndSize, 0.01f, 0.0f, 20.0f, "x %.2f");
            ImGui::DragFloat("Stretch", &pe.Stretch, 0.001f, 0.0f, 1.0f, "%.3f s");
            ImGui::SetItemTooltip("Stretch along their motion by speed x this (sparks, rain streaks). 0 = round, turned by Spin.");
            ImGui::ColorEdit4("Start color", &pe.StartColor.x);
            ImGui::ColorEdit4("End color", &pe.EndColor.x);
            ImGui::SliderFloat("Lit by the scene", &pe.Lit, 0.0f, 1.0f);
            ImGui::SetItemTooltip("1: the colours are what light falling on it shows (sky, sun and its shadows, lamps): smoke, dust, snow.\n0: they glow at Emission (fire, sparks). In between mixes the two.");
            if (pe.Lit > 0.0f) {
                ImGui::Checkbox("Lit per pixel", &pe.PerPixel);
                ImGui::SetItemTooltip("Each pixel takes the light where it is, on a ball-shaped normal: the side towards a lamp\nor the sun is brighter, so puffs look round. Off: one colour per particle (cheaper). Desktop only.");
            }
            ImGui::Checkbox("Cast shadows", &pe.CastShadows);
            ImGui::SetItemTooltip("Shadows in the sun's cascades: smoke darkens the ground under it. As dense as the\nparticles are opaque; drawn one frame late. Not for trails.");
            if (pe.CastShadows) ImGui::SliderFloat("Shadow density", &pe.ShadowDensity, 0.0f, 4.0f);
            ImGui::DragFloat("Emission", &pe.Emission, 0.05f, 0.0f, 50.0f);
            ImGui::SetItemTooltip("Brightness: above 1 glows with bloom");
            ImGui::Checkbox("Additive", &pe.Additive);
            ImGui::SetItemTooltip("Adds light (fire, sparks, magic). Off: covers what is behind (smoke, dust).");
            if (pe.Gpu && !pe.Additive) {
                ImGui::Checkbox("Sort back to front", &pe.GpuSort);
                ImGui::SetItemTooltip("Draw far particles first, so near ones cover them (sorted on the GPU each frame).\nOff saves the sort where the order hardly shows (thin, soft mist).");
            }
            if (ImGui::DragInt2("Sheet", &pe.Sheet.x, 0.05f, 1, 16)) pe.Sheet = glm::clamp(pe.Sheet, glm::ivec2(1), glm::ivec2(16));
            ImGui::SetItemTooltip("The texture as a sprite sheet: columns x rows of frames (left to right, top row first).\nEach particle starts on a random frame.");
            if (ImGui::DragFloat2("Sheet fps", &pe.SheetFps.x, 0.1f, 0.0f, 60.0f, "%.1f")) pe.SheetFps = glm::max(pe.SheetFps, glm::vec2(0.0f));
            ImGui::SetItemTooltip("Frames a second each particle plays on through the sheet, random between the two\n(flickering flames, each at its own pace). 0 = keeps its frame.");
            ImGui::DragFloat("Fade in", &pe.FadeIn, 0.01f, 0.0f, 30.0f, "%.2f s");
            ImGui::SetItemTooltip("Seconds a new particle takes to fade in from nothing, so slow mist and motes don't pop\ninto view. 0 = appears at once (sparks, fire).");
            ImGui::DragFloat("Softness", &pe.Softness, 0.01f, 0.0f, 10.0f, "%.2f m");
            ImGui::SetItemTooltip("Soft particles: fade out over this distance as they near a surface, so big smoke and mist\ndon't cut a hard line through walls and floors. 0 = hard edges.");
            {
                const auto registry = m_Resources->Registry();
                std::string current = pe.Texture ? registry.TextureName(pe.Texture) : "(soft dot)";
                if (current.rfind("texture:", 0) == 0) current = current.substr(8);
                if (ImGui::BeginCombo("Texture##particles", current.c_str())) {
                    if (ImGui::Selectable("(soft dot)", !pe.Texture)) pe.Texture = nullptr;
                    std::error_code ec;
                    for (const auto& file : std::filesystem::directory_iterator(std::filesystem::u8path(Projects::Current().AssetDir()) / "Textures", ec)) {
                        const std::string rel = "Textures/" + file.path().filename().string();
                        if (AssetBrowser::KindOf(rel) != AssetBrowser::Kind::Texture) continue;
                        if (ImGui::Selectable(rel.c_str(), current == rel))
                            if (auto t = m_Resources->LoadTexture(rel)) pe.Texture = t;
                    }
                    ImGui::EndCombo();
                }
                if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Texture }); !drop.empty()) {
                    if (auto t = m_Resources->LoadTexture(drop)) pe.Texture = t;
                }
            }
            ImGui::Checkbox("Destroy when done", &pe.DestroyWhenDone);
            ImGui::SetItemTooltip("Remove the entity once it stops emitting and its particles are gone (one-shot effects)");
            if (ImGui::Button("Remove##particles")) e.Remove<ParticleEmitterComponent>();
            ImGui::PopID();
        }

        if (e.Has<TrailComponent>() && ImGui::CollapsingHeader("Trail", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& t = e.Get<TrailComponent>();
            ImGui::PushID("trail");
            ImGui::Checkbox("Emitting", &t.Emitting);
            ImGui::SameLine();
            ImGui::TextDisabled("%zu points", t.Points.size());
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear")) t.Points.clear();
            ImGui::DragFloat("Time", &t.Time, 0.01f, 0.01f, 30.0f, "%.2f s");
            ImGui::SetItemTooltip("How long a point of the trail lasts");
            ImGui::DragFloat("Width", &t.Width, 0.005f, 0.0f, 50.0f, "%.3f m");
            ImGui::DragFloat("End width", &t.EndWidth, 0.005f, 0.0f, 50.0f, "%.3f m");
            ImGui::ColorEdit4("Start color", &t.StartColor.x);
            ImGui::ColorEdit4("End color", &t.EndColor.x);
            ImGui::DragFloat("Emission", &t.Emission, 0.05f, 0.0f, 50.0f);
            ImGui::DragFloat("Point spacing", &t.MinDistance, 0.005f, 0.001f, 10.0f, "%.3f m");
            ImGui::Checkbox("Additive", &t.Additive);
            int align = (int)t.Align;
            if (ImGui::Combo("Faces", &align, "The camera\0Along the entity's X axis\0")) t.Align = (TrailAlign)align;
            ImGui::SetItemTooltip("Along X: a flat ribbon spanned by the entity's own X axis (a blade's edge)");
            {
                const auto registry = m_Resources->Registry();
                std::string current = t.Texture ? registry.TextureName(t.Texture) : "(plain)";
                if (current.rfind("texture:", 0) == 0) current = current.substr(8);
                if (ImGui::BeginCombo("Texture##trail", current.c_str())) {
                    if (ImGui::Selectable("(plain)", !t.Texture)) t.Texture = nullptr;
                    std::error_code ec;
                    for (const auto& file : std::filesystem::directory_iterator(std::filesystem::u8path(Projects::Current().AssetDir()) / "Textures", ec)) {
                        const std::string rel = "Textures/" + file.path().filename().string();
                        if (AssetBrowser::KindOf(rel) != AssetBrowser::Kind::Texture) continue;
                        if (ImGui::Selectable(rel.c_str(), current == rel))
                            if (auto tex = m_Resources->LoadTexture(rel)) t.Texture = tex;
                    }
                    ImGui::EndCombo();
                }
                if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Texture }); !drop.empty())
                    if (auto tex = m_Resources->LoadTexture(drop)) t.Texture = tex;
            }
            if (ImGui::Button("Remove##trail")) e.Remove<TrailComponent>();
            ImGui::PopID();
        }

        if (e.Has<NpcComponent>() && ImGui::CollapsingHeader("NPC", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& n = e.Get<NpcComponent>();
            auto db = m_Resources->LoadDatabase();
            const NpcDef* def = db->Npc(n.Id);
            ImGui::PushID("npc");
            const std::string preview = def ? def->Name + "  (" + n.Id + ")" : n.Id + " (not in the database)";
            if (ImGui::BeginCombo("NPC", preview.c_str())) {
                for (const auto& d : db->Npcs)
                    if (ImGui::Selectable((d.Name + "  (" + d.Id + ")").c_str(), d.Id == n.Id)) { n = NpcComponent{ d.Id }; def = db->Npc(d.Id); }
                ImGui::EndCombo();
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(DatabaseEditor::NpcPayload))
                    n = NpcComponent{ std::string((const char*)p->Data, p->DataSize) };
                ImGui::EndDragDropTarget();
            }
            if (ImGui::Button("Edit in Database")) { m_Database.SelectNpc(n.Id); m_ShowDatabase = true; ImGui::SetWindowFocus("###DatabaseEditor"); }
            ImGui::SameLine();
            if (def && ImGui::Button("Apply looks")) Characters::ApplyLook(m_Scene, e.GetHandle(), *def, m_Resources->Registry());
            ImGui::SetItemTooltip("Its model, height, animation graph, script and body from the database again");
            if (!n.Ready) ImGui::TextDisabled("Comes to life when the game runs: stats and inventory from the database");
            else {
                // while playing: its live state (the stats' bases can be changed)
                ImGui::TextColored(n.Dead ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.5f, 0.9f, 0.5f, 1.0f), n.Dead ? "Dead" : "Alive");
                for (auto& [id, base] : n.Stats) {
                    const float v = Characters::Value(n, *db, id);
                    const StatDef* s = db->Stat(id);
                    char label[96];
                    std::snprintf(label, sizeof(label), "%s##st", s ? s->Name.c_str() : id.c_str());
                    float b = base;
                    if (ImGui::DragFloat(label, &b, 0.1f, 0.0f, 0.0f, v != base ? "%.1f (base)" : "%.1f")) Characters::SetBase(n, *db, id, b);
                    if (v != base) { ImGui::SameLine(); ImGui::TextDisabled("= %.1f", v); }
                }
                ImGui::TextDisabled("Inventory");
                for (const auto& it : n.Inventory) {
                    const ItemDef* d = db->Item(it.Item);
                    ImGui::BulletText("%s x%d%s%s", d ? d->Name.c_str() : it.Item.c_str(), it.Count, it.Equipped ? "  (equipped)" : "",
                                      it.Drop ? "" : "  (kept)");
                }
                if (n.Inventory.empty()) ImGui::BulletText("(nothing)");
                for (const auto& fx : n.Effects)
                    ImGui::BulletText("%s %+g%s from %s%s", fx.Stat.c_str(), fx.Amount, fx.OverTime ? "/s" : "", fx.Source.c_str(),
                                      fx.Remaining >= 0.0f ? (", " + std::to_string((int)std::ceil(fx.Remaining)) + " s left").c_str() : "");
            }
            if (ImGui::Button("Remove##npc")) e.Remove<NpcComponent>();
            ImGui::PopID();
        }

        if (e.Has<PickupComponent>() && ImGui::CollapsingHeader("Item Pickup", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& p = e.Get<PickupComponent>();
            auto db = m_Resources->LoadDatabase();
            const ItemDef* def = db->Item(p.Item);
            ImGui::PushID("pickup");
            const std::string preview = def ? def->Name + "  (" + p.Item + ")" : p.Item + " (not in the database)";
            if (ImGui::BeginCombo("Item", preview.c_str())) {
                for (const auto& d : db->Items)
                    if (ImGui::Selectable((d.Name + "  (" + d.Id + ")").c_str(), d.Id == p.Item)) p.Item = d.Id;
                ImGui::EndCombo();
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(DatabaseEditor::ItemPayload))
                    p.Item.assign((const char*)pl->Data, pl->DataSize);
                ImGui::EndDragDropTarget();
            }
            if (ImGui::DragInt("Count", &p.Count, 0.2f, 1, 100000)) p.Count = std::max(1, p.Count);
            ImGui::TextDisabled("Scripts pick it up: e.pickup, scene.pickups(pos, radius)");
            if (ImGui::Button("Remove##pickup")) e.Remove<PickupComponent>();
            ImGui::PopID();
        }

        if (e.Has<JointComponent>() && ImGui::CollapsingHeader("Joint", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& jc = e.Get<JointComponent>();
            ImGui::PushID("joint");
            int type = (int)jc.Type;
            if (ImGui::Combo("Type", &type, "Fixed\0Point (ball)\0Hinge\0Slider\0Distance (rope)\0Six-axis\0")) jc.Type = (JointType)type;
            // The other body: any entity with a Rigid Body (or the world)
            std::string current = "World";
            if (jc.ConnectedID) {
                const entt::entity o = m_Scene.FindByID(jc.ConnectedID);
                current = o == entt::null ? "(missing)" : m_Scene.Registry().get<TagComponent>(o).Tag;
            }
            if (ImGui::BeginCombo("Connected to", current.c_str())) {
                if (ImGui::Selectable("World", jc.ConnectedID == 0)) jc.ConnectedID = 0;
                for (auto [oe, rb, id, tag] : m_Scene.Registry().view<RigidBodyComponent, IDComponent, TagComponent>().each()) {
                    if (oe == e.GetHandle()) continue;
                    ImGui::PushID((int)entt::to_integral(oe));
                    if (ImGui::Selectable(tag.Tag.c_str(), jc.ConnectedID == id.ID)) jc.ConnectedID = id.ID;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("The body it is joined to (one with a Rigid Body), or the world: a fixed point in space");
            ImGui::DragFloat3("Anchor", &jc.Anchor.x, 0.01f, 0.0f, 0.0f, "%.2f");
            ImGui::SetItemTooltip("The joint's point, in this entity's local space (its scale applies)");
            if (jc.Type == JointType::Hinge || jc.Type == JointType::Slider || jc.Type == JointType::SixAxis) {
                ImGui::DragFloat3("Axis", &jc.Axis.x, 0.01f, -1.0f, 1.0f, "%.2f");
                ImGui::SetItemTooltip(jc.Type == JointType::Hinge ? "What it turns about, in local space"
                    : jc.Type == JointType::Slider ? "What it slides along, in local space" : "The joint frame's X axis, in local space (twist is about it)");
            }
            if (jc.Type == JointType::SixAxis) {
                static const char* kAxisLabels[6] = { "Move X", "Move Y", "Move Z", "Turn X (twist)", "Turn Y", "Turn Z" };
                if (ImGui::BeginTable("##six", 3, ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("Axis", ImGuiTableColumnFlags_WidthFixed, 110.0f);
                    ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthFixed, 90.0f);
                    ImGui::TableSetupColumn("Range");
                    for (int i = 0; i < 6; i++) {
                        ImGui::PushID(i);
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(kAxisLabels[i]);
                        ImGui::TableNextColumn();
                        ImGui::SetNextItemWidth(-1);
                        int mode = (int)jc.SixMode[i];
                        if (ImGui::Combo("##mode", &mode, "Locked\0Limited\0Free\0")) jc.SixMode[i] = (JointAxisMode)mode;
                        ImGui::TableNextColumn();
                        if (jc.SixMode[i] == JointAxisMode::Limited) {
                            float r[2] = { jc.SixMin[i], jc.SixMax[i] };
                            ImGui::SetNextItemWidth(-1);
                            if (ImGui::DragFloat2("##range", r, i < 3 ? 0.01f : 0.5f, i < 3 ? 0.0f : -180.0f, i < 3 ? 0.0f : 180.0f,
                                                  i < 3 ? "%.2f m" : "%.1f deg")) { jc.SixMin[i] = r[0]; jc.SixMax[i] = r[1]; }
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                ImGui::DragFloat("Friction", &jc.Friction, 0.5f, 0.0f, 1e6f, "%.1f");
                ImGui::SetItemTooltip("Resists every free or limited axis (N for moves, N*m for turns)");
                ImGui::DragFloat("Spring", &jc.Spring, 0.05f, 0.0f, 60.0f, jc.Spring > 0.0f ? "%.2f Hz" : "stiff");
                ImGui::SetItemTooltip("Softens the limits of the moving axes (Limited -0.01..0.01 = a spring back to the start)");
                if (jc.Spring > 0.0f) ImGui::DragFloat("Damping", &jc.Damping, 0.01f, 0.0f, 2.0f, "%.2f");
            }
            if (jc.Type == JointType::Distance) {
                ImGui::DragFloat3("Other end", &jc.ConnectedAnchor.x, 0.01f, 0.0f, 0.0f, "%.2f");
                ImGui::SetItemTooltip("The rope's other end: in the connected entity's local space, or a world point when connected to the world");
            }
            if (jc.Type != JointType::Fixed && jc.Type != JointType::Point && jc.Type != JointType::SixAxis) {
                ImGui::Checkbox("Limits", &jc.Limits);
                if (jc.Limits) {
                    const char* unit = jc.Type == JointType::Hinge ? "%.1f deg" : "%.2f m";
                    float range[2] = { jc.LimitMin, jc.LimitMax };
                    if (ImGui::DragFloat2(jc.Type == JointType::Distance ? "Length min / max" : "Min / max", range, 0.1f, 0.0f, 0.0f, unit)) {
                        jc.LimitMin = range[0];
                        jc.LimitMax = range[1];
                    }
                    if (jc.Type == JointType::Hinge) ImGui::SetItemTooltip("Degrees from where it starts: min -180..0, max 0..180");
                }
                else if (jc.Type == JointType::Distance) ImGui::TextDisabled("Without limits it keeps the length it starts with (a rod)");
            }
            if (jc.Type == JointType::Hinge || jc.Type == JointType::Slider) {
                const bool hinge = jc.Type == JointType::Hinge;
                int motor = (int)jc.Motor;
                if (ImGui::Combo("Motor", &motor, "Off\0Velocity\0Position\0")) jc.Motor = (JointMotor)motor;
                if (jc.Motor != JointMotor::Off) {
                    ImGui::DragFloat("Target", &jc.MotorTarget, 0.1f, 0.0f, 0.0f,
                        jc.Motor == JointMotor::Velocity ? (hinge ? "%.1f deg/s" : "%.2f m/s") : (hinge ? "%.1f deg" : "%.2f m"));
                    ImGui::DragFloat("Max force", &jc.MotorForce, 1.0f, 0.0f, 1e7f, hinge ? "%.0f N*m" : "%.0f N");
                }
                ImGui::DragFloat("Friction", &jc.Friction, 0.5f, 0.0f, 1e6f, hinge ? "%.1f N*m" : "%.1f N");
            }
            if (jc.Type == JointType::Distance) {
                ImGui::DragFloat("Spring", &jc.Spring, 0.05f, 0.0f, 60.0f, jc.Spring > 0.0f ? "%.2f Hz" : "stiff");
                if (jc.Spring > 0.0f) ImGui::DragFloat("Damping", &jc.Damping, 0.01f, 0.0f, 2.0f, "%.2f");
            }
            ImGui::DragFloat("Break force", &jc.BreakForce, 5.0f, 0.0f, 1e8f, jc.BreakForce > 0.0f ? "%.0f N" : "never");
            ImGui::SetItemTooltip("Pulled harder than this, it breaks for good (scripts get on_joint_break)");
            ImGui::Checkbox("Collide with connected", &jc.CollideConnected);
            ImGui::SetItemTooltip("Off: the two bodies pass through each other (a door overlapping its frame)");
            if (jc.Broken) {
                ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "Broken");
                ImGui::SameLine();
                if (ImGui::SmallButton("Mend")) jc.Broken = false;
            }
            if (m_PlayState != PlayState::Edit) {
                const JointState s = m_Session->Physics().GetJointState(e.GetHandle());
                if (s.Active) {
                    if (jc.Type == JointType::Hinge) ImGui::TextDisabled("Angle %.1f deg, force %.0f N", s.Angle, s.Force);
                    else if (jc.Type == JointType::Slider) ImGui::TextDisabled("Position %.2f m, force %.0f N", s.Position, s.Force);
                    else if (jc.Type == JointType::SixAxis)
                        ImGui::TextDisabled("Moved %.2f %.2f %.2f m, turned %.0f %.0f %.0f deg", s.Offset.x, s.Offset.y, s.Offset.z, s.Turn.x, s.Turn.y, s.Turn.z);
                    else ImGui::TextDisabled("Length %.2f m, force %.0f N", s.Length, s.Force);
                }
                else if (!jc.Broken) ImGui::TextDisabled("Not active (see the Console)");
            }
            else ImGui::TextDisabled("Built when Play starts, at the poses then");
            if (ImGui::Button("Remove##joint")) e.Remove<JointComponent>();
            ImGui::PopID();
        }
        if (e.Has<VehicleComponent>() && ImGui::CollapsingHeader("Vehicle", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& vc = e.Get<VehicleComponent>();
            ImGui::PushID("vehicle");
            if (!e.Has<RigidBodyComponent>() || e.Get<RigidBodyComponent>().Type != BodyType::Dynamic)
                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Needs a dynamic Rigid Body on this entity (the chassis)");
            ImGui::TextDisabled("Faces +Z, +Y up");
            ImGui::DragFloat("Engine torque", &vc.EngineTorque, 5.0f, 0.0f, 1e6f, "%.0f N*m");
            ImGui::DragFloat("Max rpm", &vc.MaxRpm, 50.0f, 1100.0f, 30000.0f, "%.0f");
            ImGui::DragFloat("Max steer", &vc.MaxSteer, 0.5f, 0.0f, 89.0f, "%.1f deg");
            ImGui::DragFloat("Brake torque", &vc.BrakeTorque, 10.0f, 0.0f, 1e6f, "%.0f N*m");
            ImGui::DragFloat("Handbrake torque", &vc.HandbrakeTorque, 10.0f, 0.0f, 1e6f, "%.0f N*m");
            ImGui::DragFloat("Grip", &vc.Grip, 0.01f, 0.0f, 10.0f, "%.2f");
            ImGui::SetItemTooltip("Tyre friction multiplier (1 = road tyres)");
            ImGui::DragFloat("Anti-roll", &vc.AntiRoll, 10.0f, 0.0f, 1e6f, vc.AntiRoll > 0.0f ? "%.0f N/m" : "none");
            ImGui::DragFloat("Max tilt", &vc.MaxTilt, 0.5f, 1.0f, 180.0f, "%.0f deg");
            ImGui::SetItemTooltip("The car is kept within this pitch / roll (180 = free to roll over)");
            if (ImGui::TreeNodeEx("Sounds##veh", ImGuiTreeNodeFlags_SpanAvailWidth)) {
                auto soundField = [](const char* label, std::string& path) {
                    char buf[256];
                    std::snprintf(buf, sizeof(buf), "%s", path.c_str());
                    if (ImGui::InputText(label, buf, sizeof(buf))) path = buf;
                    if (std::string dropped = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Sound }); !dropped.empty()) path = dropped;
                };
                soundField("Engine sound", vc.EngineSound);
                ImGui::SetItemTooltip("A loop; its pitch follows the rpm and it gets louder with the throttle");
                ImGui::DragFloat("Engine volume", &vc.EngineVolume, 0.01f, 0.0f, 10.0f, "%.2f");
                ImGui::DragFloat("Pitch at idle", &vc.IdlePitch, 0.01f, 0.05f, 8.0f, "%.2f");
                ImGui::DragFloat("Pitch at max rpm", &vc.MaxPitch, 0.01f, 0.05f, 8.0f, "%.2f");
                soundField("Tyre sound", vc.SkidSound);
                ImGui::SetItemTooltip("A loop faded in when the tyres slide or spin");
                ImGui::DragFloat("Tyre volume", &vc.SkidVolume, 0.01f, 0.0f, 10.0f, "%.2f");
                float pitch = 0, vol = 0, skid = 0;
                if (m_PlayState != PlayState::Edit && m_Session->Audio().VehicleSound(e.GetHandle(), pitch, vol, skid))
                    ImGui::TextDisabled("Now: pitch %.2f, engine %.2f, tyres %.2f", pitch, vol, skid);
                ImGui::TreePop();
            }
            int remove = -1;
            for (int i = 0; i < (int)vc.Wheels.size(); i++) {
                VehicleWheel& w = vc.Wheels[i];
                ImGui::PushID(i);
                const bool open = ImGui::TreeNodeEx("##wheel", ImGuiTreeNodeFlags_SpanAvailWidth, "Wheel %d%s%s%s", i + 1,
                                                    w.Steer ? "  steer" : "", w.Drive ? "  drive" : "", w.Handbrake ? "  handbrake" : "");
                if (open) {
                    ImGui::DragFloat3("Position", &w.Position.x, 0.01f, 0.0f, 0.0f, "%.2f");
                    ImGui::SetItemTooltip("Where the suspension hangs from, in metres from the origin (+X = left, +Z = front)");
                    ImGui::DragFloat("Radius", &w.Radius, 0.005f, 0.02f, 5.0f, "%.2f m");
                    ImGui::DragFloat("Width", &w.Width, 0.005f, 0.01f, 3.0f, "%.2f m");
                    float susp[2] = { w.SuspensionMin, w.SuspensionMax };
                    if (ImGui::DragFloat2("Suspension", susp, 0.005f, 0.0f, 3.0f, "%.2f m")) { w.SuspensionMin = susp[0]; w.SuspensionMax = std::max(susp[1], susp[0]); }
                    ImGui::DragFloat("Spring", &w.SuspensionFrequency, 0.05f, 0.1f, 20.0f, "%.2f Hz");
                    ImGui::DragFloat("Damping", &w.SuspensionDamping, 0.01f, 0.0f, 2.0f, "%.2f");
                    ImGui::Checkbox("Steer", &w.Steer); ImGui::SameLine();
                    ImGui::Checkbox("Drive", &w.Drive); ImGui::SameLine();
                    ImGui::Checkbox("Handbrake", &w.Handbrake);
                    std::string vis = "None";
                    if (w.Visual) {
                        const entt::entity o = m_Scene.FindByID(w.Visual);
                        vis = o == entt::null ? "(missing)" : m_Scene.Registry().get<TagComponent>(o).Tag;
                    }
                    if (ImGui::BeginCombo("Visual", vis.c_str())) {
                        if (ImGui::Selectable("None", w.Visual == 0)) w.Visual = 0;
                        for (entt::entity c : m_Scene.GetChildren(e.GetHandle())) {
                            const auto* id = m_Scene.Registry().try_get<IDComponent>(c);
                            if (!id) continue;
                            ImGui::PushID((int)entt::to_integral(c));
                            if (ImGui::Selectable(m_Scene.Registry().get<TagComponent>(c).Tag.c_str(), w.Visual == id->ID)) w.Visual = id->ID;
                            ImGui::PopID();
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::SetItemTooltip("A child placed where the wheel is every frame (turning and spinning)");
                    if (ImGui::SmallButton("Remove wheel")) remove = i;
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (remove >= 0) vc.Wheels.erase(vc.Wheels.begin() + remove);
            if (ImGui::Button("+ Wheel")) {
                VehicleWheel w;
                if (!vc.Wheels.empty()) { w = vc.Wheels.back(); w.Visual = 0; w.Position.x = -w.Position.x; }
                vc.Wheels.push_back(w);
            }
            ImGui::SameLine();
            if (ImGui::Button("Four wheels")) {
                // Fitted to the chassis box: wheels at its corners, hanging below it
                glm::vec3 half(0.9f, 0.4f, 2.0f);
                if (e.Has<RigidBodyComponent>()) half = glm::max(e.Get<RigidBodyComponent>().Size * 0.5f, glm::vec3(0.2f));
                vc.Wheels.clear();
                for (int k = 0; k < 4; k++) {
                    VehicleWheel w;
                    const bool front = k < 2, left = (k % 2) == 0;
                    w.Position = glm::vec3(left ? half.x - w.Width * 0.5f : -(half.x - w.Width * 0.5f), -half.y * 0.5f, front ? half.z * 0.7f : -half.z * 0.7f);
                    w.Steer = front;
                    w.Drive = !front;
                    w.Handbrake = !front;
                    vc.Wheels.push_back(w);
                }
            }
            ImGui::SetItemTooltip("Replace the wheels with four at the corners of the body's box: front steer, rear drive and handbrake");
            if (m_PlayState != PlayState::Edit) {
                const VehicleState s = m_Session->Physics().GetVehicleState(e.GetHandle());
                if (s.Active) {
                    int ground = 0;
                    for (bool c : s.Contact) ground += c ? 1 : 0;
                    ImGui::TextDisabled("%.1f km/h, gear %d, %.0f rpm, %d of %d wheels down", s.Speed * 3.6f, s.Gear, s.Rpm, ground, (int)s.Contact.size());
                }
                else ImGui::TextDisabled("Not active (see the Console)");
            }
            if (ImGui::Button("Remove##vehicle")) e.Remove<VehicleComponent>();
            ImGui::PopID();
        }

        if (e.Has<RagdollComponent>() && ImGui::CollapsingHeader("Ragdoll", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& rc = e.Get<RagdollComponent>();
            ImGui::PushID("ragdoll");
            const auto* mr = e.Has<MeshRendererComponent>() ? &e.Get<MeshRendererComponent>() : nullptr;
            const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
            if (!model || !model->IsSkinned())
                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Needs a skinned model (a mesh with bones)");
            else if (!e.Has<AnimatorComponent>()) {
                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Needs an Animator");
                ImGui::SameLine();
                if (ImGui::SmallButton("Add")) e.Add<AnimatorComponent>();
            }
            ImGui::Checkbox("Active", &rc.Active);
            ImGui::SetItemTooltip(m_PlayState == PlayState::Edit ? "Limp from the start of Play"
                                                                 : "On: the bodies take over from the animation; off: fades back to it");
            ImGui::SameLine();
            ImGui::Checkbox("Hitboxes", &rc.Hitboxes);
            ImGui::SetItemTooltip("While not active, the parts follow the animation as bodies that raycasts and overlaps hit (hit.bone), touching nothing");
            ImGui::DragFloat("Mass", &rc.Mass, 0.5f, 0.1f, 1e5f, "%.1f kg");
            ImGui::DragFloat("Friction", &rc.Friction, 0.01f, 0.0f, 2.0f, "%.2f");
            ImGui::DragFloat("Joint friction", &rc.JointFriction, 0.1f, 0.0f, 1e4f, "%.1f N*m");
            ImGui::SetItemTooltip("Resists the joints turning: 0 is limp, more is stiffer");
            ImGui::DragFloat("Blend out", &rc.BlendOut, 0.01f, 0.0f, 5.0f, "%.2f s");
            ImGui::SetItemTooltip("When it stops: seconds to fade from where the bodies lay back to the animation");
            ImGui::SeparatorText("Powered");
            ImGui::SliderFloat("Motor", &rc.Motor, 0.0f, 1.0f, rc.Motor > 0.0f ? "%.2f" : "off (limp)");
            ImGui::SetItemTooltip("Joint motors turn each part towards the animated pose relative to its parent (muscle tone).\n"
                                  "1 holds a limb out against gravity with room to spare; less sags");
            if (rc.Motor > 0.0f) {
                ImGui::DragFloat("Motor speed", &rc.MotorFrequency, 0.1f, 0.5f, 30.0f, "%.1f Hz");
                ImGui::SetItemTooltip("How fast the motors reach the pose");
            }
            ImGui::SliderFloat("Hold", &rc.Hold, 0.0f, 1.0f, rc.Hold > 0.0f ? "%.2f" : "off (falls)");
            ImGui::SetItemTooltip("Springs pull every part towards where the animation has it in the world: blows knock it\n"
                                  "about and it recovers. While above 0 the entity keeps its own body or character and its\n"
                                  "place, and the parts never touch them. 0: it falls, and the entity follows its hip");
            if (rc.Motor > 0.0f) {
                ImGui::SliderFloat("Balance", &rc.Balance, 0.0f, 1.0f, rc.Balance > 0.0f ? "%.2f" : "off");
                ImGui::SetItemTooltip("With Hold at 0: stands on its own feet. The parts above the feet keep the animated posture\n"
                                      "and height and its weight is steered back over its feet; pushed further than the limit, it falls");
                if (rc.Balance > 0.0f) {
                    ImGui::DragFloat("Balance limit", &rc.BalanceLimit, 0.01f, 0.01f, 2.0f, "%.2f m");
                    ImGui::Checkbox("Steps to keep it", &rc.Stepping);
                    ImGui::SetItemTooltip("Pushed off its feet, it steps under itself instead of only swaying: the foot on that side\n"
                                          "is lifted and set down where the feet hold the body again (the legs follow by IK). It\n"
                                          "falls only past the limit plus a step's length. Once steady, moved feet step back.");
                    if (rc.Stepping) {
                        ImGui::DragFloat("Step when off by", &rc.StepTrigger, 0.005f, 0.005f, 1.0f, "%.3f m");
                        ImGui::DragFloat("Step length", &rc.StepLength, 0.01f, 0.01f, 3.0f, "%.2f m");
                        ImGui::DragFloat("Step time", &rc.StepTime, 0.01f, 0.05f, 2.0f, "%.2f s");
                        ImGui::DragFloat("Step height", &rc.StepHeight, 0.005f, 0.0f, 1.0f, "%.3f m");
                    }
                }
            }
            if (!rc.Goals.empty()) {
                ImGui::TextDisabled("Reaching (IK):");
                for (const auto& g : rc.Goals)
                    ImGui::TextDisabled("  %s%s, weight %.2f", g.Bone.c_str(), g.Target ? " to an entity" : "", g.Weight);
            }
            ImGui::DragFloat("Buoyancy##ragdoll", &rc.Buoyancy, 0.01f, 0.0f, 10.0f, "%.2f");
            ImGui::SetItemTooltip("In water: x the water's Density, how its parts float (1 = about level with the surface, 0 = sinks)");
            if (model && model->IsSkinned()) {
                if (ImGui::Button("Fit to skeleton")) FitRagdoll(*model, mr->LocalOffset, rc);
                ImGui::SetItemTooltip("Replace the parts by ones fitted to the bones and the mesh around them (and set the mass)");
            }
            if (ImGui::TreeNode("parts", "Parts (%d)", (int)rc.Parts.size())) {
                const std::vector<std::string> bones = model ? model->NodeNames() : std::vector<std::string>{};
                int removeAt = -1;
                for (int i = 0; i < (int)rc.Parts.size(); i++) {
                    auto& p = rc.Parts[i];
                    ImGui::PushID(i);
                    const bool known = !model || model->FindNode(p.Bone) >= 0;
                    const bool open = ImGui::TreeNodeEx("part", ImGuiTreeNodeFlags_SpanAvailWidth, "%s%s%s", p.Bone.c_str(),
                        i == 0 ? "  (root)" : "", known ? "" : "  (missing bone)");
                    ImGui::SameLine(ImGui::GetContentRegionMax().x - 20.0f);
                    if (ImGui::SmallButton("x")) removeAt = i;
                    if (open) {
                        if (ImGui::BeginCombo("Bone", p.Bone.c_str())) {
                            for (const auto& b : bones) if (ImGui::Selectable(b.c_str(), b == p.Bone)) p.Bone = b;
                            ImGui::EndCombo();
                        }
                        int shape = (int)p.Shape;
                        if (ImGui::Combo("Shape", &shape, "Capsule\0Box\0Sphere\0")) p.Shape = (RagdollShape)shape;
                        ImGui::DragFloat("Radius", &p.Radius, 0.002f, 0.005f, 10.0f, "%.3f m");
                        ImGui::DragFloat("Length", &p.Length, 0.005f, 0.0f, 10.0f, p.Length > 0.0f ? "%.3f m" : "to the next part");
                        ImGui::DragFloat("Mass share", &p.Mass, 0.005f, 0.0f, 100.0f, "%.3f");
                        if (i > 0) {
                            ImGui::DragFloat("Swing", &p.SwingLimit, 0.5f, 0.0f, 175.0f, "%.0f deg");
                            ImGui::SetItemTooltip("How far it may lean from its parent part (from how they sit at rest)");
                            float tw[2] = { p.TwistMin, p.TwistMax };
                            if (ImGui::DragFloat2("Twist", tw, 0.5f, -175.0f, 175.0f, "%.0f deg")) {
                                p.TwistMin = std::min(tw[0], 0.0f);
                                p.TwistMax = std::max(tw[1], 0.0f);
                            }
                        }
                        ImGui::DragFloat("Strength", &p.Strength, 0.01f, 0.0f, 4.0f, "x %.2f");
                        ImGui::SetItemTooltip("Multiplies Motor and Hold for this part (0: this limb goes limp)");
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                if (removeAt >= 0) rc.Parts.erase(rc.Parts.begin() + removeAt);
                if (!bones.empty() && ImGui::BeginCombo("##addpart", "Add a part...")) {
                    for (const auto& b : bones) {
                        bool used = false;
                        for (const auto& p : rc.Parts) used = used || p.Bone == b;
                        if (!used && ImGui::Selectable(b.c_str())) {
                            RagdollPart p;
                            p.Bone = b;
                            rc.Parts.push_back(p);
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::TreePop();
            }
            if (m_PlayState != PlayState::Edit) {
                auto& physics = m_Session->Physics();
                if (physics.RagdollSimulated(e.GetHandle())) {
                    ImGui::TextDisabled("%s, moving %.2f m/s, %.2f m off the pose", physics.RagdollHeld(e.GetHandle()) ? "Held" : "Simulated",
                        glm::length(physics.GetRagdollVelocity(e.GetHandle())), physics.GetRagdollPoseError(e.GetHandle(), true));
                    PhysicsWorld::RagdollSteps steps;
                    if (rc.Stepping && physics.GetRagdollSteps(e.GetHandle(), steps))
                        ImGui::TextDisabled("%d step(s)%s%s", steps.Steps, steps.Foot.empty() ? "" : (", stepping with " + steps.Foot).c_str(),
                            steps.Planted ? ", feet held where they were set down" : "");
                }
                else if (rc.Weight > 0.0f) ImGui::TextDisabled("Fading back to the animation (%.0f%%)", rc.Weight * 100.0f);
                else if (rc.Active) ImGui::TextDisabled("Not simulated (see the Console)");
                else ImGui::TextDisabled(rc.Hitboxes ? "Animated, with hitboxes" : "Animated");
            }
            if (ImGui::Button("Remove##ragdoll")) e.Remove<RagdollComponent>();
            ImGui::PopID();
        }

        if (e.Has<BehaviorTreeComponent>() && ImGui::CollapsingHeader("Behavior Tree", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& bc = e.Get<BehaviorTreeComponent>();
            ImGui::PushID("behaviortree");
            if (ImGui::BeginCombo("Tree", bc.Path.empty() ? "(none)" : bc.Path.c_str())) {
                if (ImGui::Selectable("(none)", bc.Path.empty())) bc.Path.clear();
                std::error_code ec;
                const std::string root = Projects::Current().AssetDir();
                for (const auto& f : std::filesystem::recursive_directory_iterator(std::filesystem::u8path(root + "BehaviorTrees"), ec))
                    if (f.path().extension() == ".json") {
                        const std::string rel = std::filesystem::relative(f.path(), std::filesystem::u8path(root), ec).generic_string();
                        if (ImGui::Selectable(rel.c_str(), rel == bc.Path)) bc.Path = rel;
                    }
                ImGui::EndCombo();
            }
            if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::BehaviorTree }); !drop.empty()) bc.Path = drop;
            ImGui::Checkbox("Enabled", &bc.Enabled);
            ImGui::SetItemTooltip("Ticked every frame during Play, after the scripts' on_update. Lua: e.behavior");
            if (!bc.Path.empty()) { ImGui::SameLine(); if (ImGui::Button("Edit tree")) { m_BehaviorTree.Open(bc.Path); m_ShowBehaviorTree = true; } }
            if (m_PlayState != PlayState::Edit) {
                Engine::ScriptEngine::BehaviorLive live;
                if (m_Session->Scripts().BehaviorState(e.GetHandle(), live)) {
                    std::string open;
                    for (size_t i = 0; i < live.States.size(); i++)
                        if (live.States[i].Open) {
                            const auto& n = live.Tree->Nodes[i];
                            if (BehaviorTree::MaxChildren(n.Kind) == 0) open += (open.empty() ? "" : ", ") + (n.Name.empty() ? std::string(BehaviorTree::KindLabel(n.Kind)) : n.Name);
                        }
                    ImGui::TextDisabled("Running: %s (tick %u)", open.empty() ? "-" : open.c_str(), live.Ticks);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Remove##bt")) e.Remove<BehaviorTreeComponent>();
            ImGui::PopID();
        }

        if (e.Has<LevelStreamComponent>() && ImGui::CollapsingHeader("Level Stream", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& ls = e.Get<LevelStreamComponent>();
            ImGui::PushID("levelstream");
            if (ImGui::BeginCombo("Scene", ls.Scene.empty() ? "(none)" : ls.Scene.c_str())) {
                if (ImGui::Selectable("(none)", ls.Scene.empty())) ls.Scene.clear();
                std::error_code ec;
                const std::string root = Projects::Current().AssetDir();
                for (const auto& f : std::filesystem::recursive_directory_iterator(std::filesystem::u8path(root + "Scenes"), ec))
                    if (f.path().extension() == ".json") {
                        const std::string rel = std::filesystem::relative(f.path(), std::filesystem::u8path(root), ec).generic_string();
                        if (rel == "Scenes/" + m_SceneFile) continue;      // not itself
                        if (ImGui::Selectable(rel.c_str(), rel == ls.Scene)) ls.Scene = rel;
                    }
                ImGui::EndCombo();
            }
            if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Scene }); !drop.empty()) ls.Scene = drop;
            ImGui::SetItemTooltip("Brought in under this entity during Play (its roots become this entity's children)");
            ImGui::DragFloat3("Box", &ls.Size.x, 0.25f, 0.0f, 10000.0f, "%.1f m");
            ImGui::DragFloat("Load within", &ls.LoadDistance, 0.5f, 0.0f, 100000.0f, "%.1f m");
            ImGui::SetItemTooltip("Loads when the viewer (the primary camera, or stream.set_viewer) is this close to the box");
            ImGui::DragFloat("Unload past", &ls.UnloadDistance, 0.5f, 0.0f, 100000.0f, "%.1f m");
            ImGui::SetItemTooltip("Unloads (kept in memory as it was left) past this distance; at least Load within");
            ImGui::Checkbox("Automatic", &ls.Auto);
            ImGui::SetItemTooltip("Off: only scripts load and unload it (stream.load / stream.unload)");
            if (m_PlayState != PlayState::Edit) {
                const uint64_t id = m_Scene.GetID(e.GetHandle());
                auto& streams = m_Session->Streams();
                const StreamState st = streams.State(id);
                const float d = streams.Distance(id);
                ImGui::TextDisabled("%s, %d entities, viewer %.1f m away", st == StreamState::Loaded ? "In" : st == StreamState::Loading ? "Loading" : "Out",
                    streams.EntityCount(id), d);
                if (st == StreamState::Unloaded) { if (ImGui::Button("Load now")) streams.Load(id, true); }
                else if (ImGui::Button("Unload")) streams.Unload(id);
                ImGui::SameLine();
            }
            if (ImGui::Button("Remove##ls")) e.Remove<LevelStreamComponent>();
            ImGui::PopID();
        }

        if (e.Has<ClothComponent>() && ImGui::CollapsingHeader(e.Get<ClothComponent>().Shape == ClothShape::Ball ? "Soft Ball" : "Cloth", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& c = e.Get<ClothComponent>();
            ImGui::PushID("cloth");
            int shape = (int)c.Shape;
            if (ImGui::Combo("Shape", &shape, "Cloth\0Ball\0")) c.Shape = (ClothShape)shape;
            if (c.Shape == ClothShape::Cloth) {
                if (ImGui::DragFloat2("Size", &c.Size.x, 0.02f, 0.01f, 100.0f, "%.2f m")) c.Size = glm::max(c.Size, glm::vec2(0.01f));
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Width x height: it hangs from the entity down its -Y, facing +Z");
                int pin = (int)c.Pin;
                if (ImGui::Combo("Pinned", &pin, "Nothing\0Top edge\0Top corners\0All corners\0Left edge\0")) c.Pin = (ClothPin)pin;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Vertices held by the entity: moving it carries them (a jump over a metre takes the whole cloth)");
            }
            else if (ImGui::DragFloat("Diameter", &c.Size.x, 0.01f, 0.02f, 100.0f, "%.2f m")) c.Size.x = std::max(c.Size.x, 0.02f);
            int seg = (int)c.Segments;
            if (ImGui::SliderInt("Segments", &seg, 2, 64)) c.Segments = (uint32_t)seg;
            ImGui::DragFloat("Mass", &c.Mass, 0.01f, 0.001f, 1000.0f, "%.3f kg");
            ImGui::SliderFloat("Stiffness", &c.Stiffness, 0.0f, 1.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("How little its edges stretch (a ball: lower = softer, inflated by its pressure)");
            ImGui::SliderFloat("Bend", &c.Bend, 0.0f, 1.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much it resists folding (0 = none: silk; higher: canvas, leather)");
            if (c.Shape == ClothShape::Ball) ImGui::DragFloat("Pressure", &c.Pressure, 0.01f, 0.0f, 100.0f, "%.2f");
            ImGui::DragFloat("Damping", &c.Damping, 0.01f, 0.0f, 50.0f, "%.2f");
            ImGui::DragFloat("Friction", &c.Friction, 0.01f, 0.0f, 10.0f, "%.2f");
            ImGui::DragFloat("Thickness", &c.Thickness, 0.001f, 0.0f, 0.5f, "%.3f m");
            ImGui::DragFloat("Wind", &c.Wind, 0.01f, -10.0f, 10.0f, "%.2f");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much the scene wind (Scene Settings > Wind) pushes it");
            ImGui::DragFloat("Gravity scale", &c.GravityScale, 0.01f, -10.0f, 10.0f, "%.2f");
            ImGui::DragFloat("Buoyancy##cloth", &c.Buoyancy, 0.01f, 0.0f, 10.0f, "%.2f");
            ImGui::SetItemTooltip("In water: how its vertices under the surface are lifted (above 1 it floats, 0 = it sinks)");
            bool tears = c.Tear > 0.0f;
            if (ImGui::Checkbox("Tears", &tears)) c.Tear = tears ? 1.6f : 0.0f;
            ImGui::SetItemTooltip("An edge stretched too far rips: its triangles are torn out (a torn ball goes flat)");
            if (tears) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(120.0f);
                ImGui::DragFloat("##tear", &c.Tear, 0.01f, 1.01f, 10.0f, "at %.2f x its length");
                ImGui::SetItemTooltip("How far an edge stretches before it tears: 1.6 = 60%% longer than at rest");
                c.Tear = std::max(c.Tear, 1.01f);
            }
            ClothState s;
            if (m_PlayState != PlayState::Edit && m_Session->Physics().GetClothState(e.GetHandle(), s)) {
                ImGui::TextDisabled("Simulated: %u vertices (%u pinned), moving %.2f m/s", s.Vertices, s.Pinned, glm::length(s.Velocity));
                if (s.Torn) ImGui::TextDisabled("Torn: %u of %u triangles", s.Torn, s.Torn + s.Triangles);
            }
            else ImGui::TextDisabled("Simulated during Play (the Mesh Renderer draws it)");
            if (!e.Has<MeshRendererComponent>() && ImGui::Button("Add a Mesh Renderer##cloth")) e.Add<MeshRendererComponent>().DoubleSided = c.Shape == ClothShape::Cloth;
            if (ImGui::Button("Remove##cloth")) e.Remove<ClothComponent>();
            ImGui::PopID();
        }

        if (e.Has<NetworkComponent>() && ImGui::CollapsingHeader("Network", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& n = e.Get<NetworkComponent>();
            ImGui::PushID("network");
            ImGui::Checkbox("Send the transform", &n.Sync);
            ImGui::SetItemTooltip("In a networked game the owner sends where it is; the others show it there (Window > Network)");
            ImGui::DragFloat("Delay", &n.Delay, 0.005f, 0.0f, 2.0f, "%.3f s");
            ImGui::SetItemTooltip("How far behind the owner the others show it: smooth between updates (0.1 s = two updates at 20 a second)");
            bool predict = n.Predict > 0.0f;
            if (ImGui::Checkbox("Predict", &predict)) n.Predict = predict ? 0.25f : 0.0f;
            ImGui::SetItemTooltip("Show it where it is now (carried on from its last two updates) instead of Delay behind: for fast things players aim at");
            if (predict) {
                ImGui::DragFloat("Guess ahead at most", &n.Predict, 0.005f, 0.01f, 1.0f, "%.3f s");
                ImGui::SetItemTooltip("How long it may be carried on with no news before it waits");
                ImGui::DragFloat("Ease corrections", &n.Smooth, 0.005f, 0.0f, 2.0f, "%.3f s");
                ImGui::SetItemTooltip("A wrong guess is put right over about this long (0 = at once; over 4 m always at once)");
            }
            ImGui::Checkbox("The host moves it", &n.HostMoves);
            ImGui::SetItemTooltip("Host authority with prediction: the owner sends its inputs (on_net_input), the host moves it\n"
                                  "(on_net_simulate); the owner moves it at once by the same code and replays what the host\n"
                                  "hasn't answered yet when the host's word comes. Corrections ease over 'Ease corrections'.");
            if (n.HostMoves && !predict) {
                ImGui::DragFloat("Ease corrections##host", &n.Smooth, 0.005f, 0.0f, 2.0f, "%.3f s");
                ImGui::SetItemTooltip("A difference from the host's answer is put right over about this long (0 = at once)");
            }
            if (m_PlayState != PlayState::Edit && m_Session && m_Session->Network() && m_Session->Network()->Online()) {
                const uint32_t me = m_Session->Network()->Id();
                ImGui::TextDisabled("Owner: %u%s%s", n.Owner, n.Owner == me ? " (this peer)" : "", n.Prefab.empty() ? "" : ", spawned");
            }
            if (n.HostMoves && m_PlayState != PlayState::Edit && m_Session) {
                const nlohmann::json p = m_Session->NetPrediction(e.GetHandle());
                if (p.is_object())
                    ImGui::TextDisabled("Inputs %u, waiting %d, corrections %u, last %.3f m",
                        p.value("seq", 0u), p.value("pending", 0), p.value("corrections", 0u), p.value("last_error", 0.0f));
            }
            else ImGui::TextDisabled("Owned by the host (net.spawn and net.set_owner change that)");
            if (ImGui::Button("Remove##net")) e.Remove<NetworkComponent>();
            ImGui::PopID();
        }

        if (e.Has<MapMarkerComponent>() && ImGui::CollapsingHeader("Map Marker", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& m = e.Get<MapMarkerComponent>();
            ImGui::PushID("mapmarker");
            ImGui::Checkbox("Visible", &m.Visible);
            static const char* icons[] = { "dot", "ring", "diamond", "square", "triangle", "star", "exclaim", "question" };
            if (ImGui::BeginCombo("Icon", m.Icon.c_str())) {
                for (const char* i : icons) if (ImGui::Selectable(i, m.Icon == i)) m.Icon = i;
                ImGui::EndCombo();
            }
            if (ImGui::BeginDragDropTarget()) {                 // or an image from Assets
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MDB_ASSET")) m.Icon = std::string((const char*)p->Data, p->DataSize - 1);
                ImGui::EndDragDropTarget();
            }
            ImGui::SetItemTooltip("A shape, or drop an image from Assets");
            ImGui::ColorEdit3("Color", &m.Color.x);
            char label[128];
            std::snprintf(label, sizeof label, "%s", m.Label.c_str());
            if (ImGui::InputText("Label", label, sizeof label)) m.Label = label;
            ImGui::SetItemTooltip("Shown under the icon on screen ({@key} for a translated text)");
            ImGui::DragFloat("Size", &m.Size, 0.02f, 0.05f, 20.0f, "x %.2f");
            ImGui::Checkbox("On the map", &m.Map);
            ImGui::SameLine();
            ImGui::Checkbox("On screen", &m.World);
            if (m.World) {
                ImGui::DragFloat("Height", &m.Height, 0.05f, -100.0f, 100.0f, "%.2f m");
                ImGui::SetItemTooltip("How far above the entity the on-screen icon floats");
                ImGui::DragFloat("Range", &m.Range, 0.5f, 0.0f, 100000.0f, m.Range > 0.0f ? "%.0f m" : "always");
                ImGui::SetItemTooltip("Shown on screen only within this distance of the camera (0 = always)");
                ImGui::Checkbox("Keep at the screen edge", &m.Edge);
                ImGui::SetItemTooltip("Off screen, the icon waits at the edge pointing the way");
            }
            if (ImGui::Button("Remove##mm")) e.Remove<MapMarkerComponent>();
            ImGui::PopID();
        }

        if (e.Has<NavLinkComponent>() && ImGui::CollapsingHeader("Nav Link", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& n = e.Get<NavLinkComponent>();
            ImGui::PushID("navlink");
            ImGui::Checkbox(n.Door ? "Open" : "Enabled", &n.Enabled);
            ImGui::SameLine();
            ImGui::Checkbox("Door", &n.Door);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("A closed door stays in paths: walkers (behaviour tree move_to) wait at it until it opens");
            if (n.Door) {
                ImGui::Checkbox("Opens by itself", &n.AutoOpen);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("A walker arriving asks it to open; it closes again once nobody uses it.\nScripts animate it from the nav_link_opened / nav_link_closed events.");
                if (n.AutoOpen) {
                    if (ImGui::DragFloat("Opening takes", &n.OpenDelay, 0.05f, 0.0f, 60.0f, "%.2f s")) n.OpenDelay = std::max(n.OpenDelay, 0.0f);
                    if (ImGui::DragFloat("Stays open", &n.HoldOpen, 0.05f, 0.0f, 600.0f, "%.2f s")) n.HoldOpen = std::max(n.HoldOpen, 0.0f);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("After the last walker crossed or stopped waiting");
                }
            }
            ImGui::DragFloat3("End", &n.End.x, 0.05f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Where it lands, in this entity's space (it starts at the entity)");
            ImGui::Checkbox("Both ways", &n.Bidirectional);
            if (ImGui::DragFloat("Cost", &n.Cost, 0.1f, 0.0f, 1000.0f, n.Cost > 0.0f ? "%.1f steps" : "auto (its length)")) n.Cost = std::max(n.Cost, 0.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("How dear crossing it is for path finding, in steps (a cell = 1); 0 = its length in cells");
            char kind[64];
            std::snprintf(kind, sizeof kind, "%s", n.Kind.c_str());
            if (ImGui::InputText("Kind", kind, sizeof kind)) n.Kind = kind;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Paths name it (nav.find_path links: jump, ladder, drop, teleport...), so scripts know what to play");
            if (m_PlayState != PlayState::Edit) {
                const NavGrid& nav = m_Session->Navigation();
                bool found = false;
                for (const NavGrid::Link& l : nav.Links())
                    if (l.Def.Entity == (uint32_t)entt::to_integral(e.GetHandle())) {
                        found = true;
                        if (l.CellA >= 0 && l.CellB >= 0) ImGui::TextDisabled("Connects cells %d and %d (cost %.1f)", l.CellA, l.CellB, l.Cost);
                        else ImGui::TextColored(ImVec4(1, 0.4f, 0.3f, 1), "An end is off the nav grid");
                    }
                if (!found) ImGui::TextDisabled(nav.IsBaked() ? "Not in the grid yet (disabled?)" : "The nav grid isn't baked");
            }
            if (ImGui::Button("Remove##nl")) e.Remove<NavLinkComponent>();
            ImGui::PopID();
        }
        if (e.Has<WaterComponent>() && ImGui::CollapsingHeader("Water", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& w = e.Get<WaterComponent>();
            ImGui::PushID("water");
            if (ImGui::DragFloat2("Size", &w.Size.x, 0.05f, 0.01f, 10000.0f, "%.2f m")) w.Size = glm::max(w.Size, glm::vec2(0.01f));
            ImGui::SetItemTooltip("Width (X) by length (Z) of the surface, before the entity's scale (12 x 12 = the \"grid\" mesh)");
            ImGui::DragFloat("Depth", &w.Depth, 0.05f, 0.01f, 10000.0f, "%.2f m");
            ImGui::DragFloat("Density", &w.Density, 0.01f, 0.0f, 10.0f);
            ImGui::SetItemTooltip("x each body's Buoyancy: more makes everything float higher");
            ImGui::DragFloat("Drag", &w.Drag, 0.01f, 0.0f, 20.0f);
            ImGui::DragFloat("Turn drag", &w.AngularDrag, 0.005f, 0.0f, 5.0f);
            ImGui::DragFloat3("Current", &w.Current.x, 0.02f, -50.0f, 50.0f, "%.2f m/s");
            ImGui::SeparatorText("Waves");
            ImGui::Checkbox("From the material", &w.FollowMaterial);
            ImGui::SetItemTooltip("Take Direction / Wavelength / Wave height / Speed from the water material's params\n"
                "(where it sets them), so floating things ride the waves drawn");
            ImGui::DragFloat2("Direction", &w.WaveDirection.x, 0.01f, -1.0f, 1.0f);
            ImGui::DragFloat("Wavelength", &w.Wavelength, 0.05f, 0.01f, 1000.0f, "%.2f m");
            ImGui::DragFloat("Wave height", &w.WaveHeight, 0.005f, 0.0f, 10.0f, "%.3f m");
            ImGui::DragFloat("Wave speed", &w.WaveSpeed, 0.01f, -10.0f, 10.0f);
            ImGui::SeparatorText("Caustics");
            ImGui::SliderFloat("Strength##caustics", &w.Caustics, 0.0f, 2.0f);
            ImGui::SetItemTooltip("The moving net of sunlight on what lies under the water (0 = none)");
            ImGui::DragFloat("Pattern size", &w.CausticSize, 0.01f, 0.05f, 50.0f, "%.2f m");
            ImGui::DragFloat("Pattern speed", &w.CausticSpeed, 0.01f, -10.0f, 10.0f);
            ImGui::SeparatorText("Splashes");
            ImGui::Checkbox("Splashes", &w.Splashes);
            if (w.Splashes) {
                ImGui::DragFloat("Faster than", &w.SplashSpeed, 0.05f, 0.0f, 100.0f, "%.1f m/s");
                char buf[256];
                std::snprintf(buf, sizeof(buf), "%s", w.SplashSound.c_str());
                if (ImGui::InputText("Sound", buf, sizeof(buf))) w.SplashSound = buf;
                if (std::string dropped = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Sound }); !dropped.empty()) w.SplashSound = dropped;
            }
            if (m_PlayState != PlayState::Edit) {
                int floating = 0;
                for (auto [b, rb] : m_Scene.Registry().view<RigidBodyComponent>().each()) {
                    WaterState s;
                    if (m_Session->Physics().GetWaterState(b, s) && s.Water == e.GetHandle()) floating++;
                }
                ImGui::TextDisabled("Bodies in it now: %d", floating);
            }
            if (ImGui::Button("Remove##water")) e.Remove<WaterComponent>();
            ImGui::PopID();
        }
        if (e.Has<SplineComponent>() && ImGui::CollapsingHeader("Spline", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& s = e.Get<SplineComponent>();
            ImGui::PushID("spline");
            const glm::mat4 M = m_Scene.GetWorldMatrix(e.GetHandle());
            ImGui::Checkbox("Closed", &s.Closed);
            ImGui::SetItemTooltip("Join the last point back to the first (3 points or more)");
            ImGui::SameLine();
            ImGui::TextDisabled("%.1f m, %d points", SplineWorldCurve(m_Scene, e.GetHandle()).Length, (int)s.Points.size());
            const bool adding = m_SplineAdd && m_SplineAddFor == e.GetHandle();
            if (adding) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.45f, 0.1f, 1.0f));
            if (ImGui::Button(adding ? "Adding points (click the scene)" : "Add points in the Viewport")) { m_SplineAdd = !adding; m_SplineAddFor = e.GetHandle(); }
            if (adding) ImGui::PopStyleColor();
            ImGui::SetItemTooltip("While on, a click on the scene adds a point there (between the points it falls between,\n"
                "else at the nearer end). Drag points in the Viewport (Shift: up / down); right-click one to delete it.");
            ImGui::SameLine();
            if (ImGui::Button("Drop onto the ground")) {
                const glm::mat4 inv = glm::inverse(M);
                for (glm::vec3& p : s.Points) {
                    glm::vec3 w = glm::vec3(M * glm::vec4(p, 1.0f));
                    float y;
                    if (TerrainSurfaceAt(m_Scene, w.x, w.z, y)) { w.y = y; p = glm::vec3(inv * glm::vec4(w, 1.0f)); }
                }
            }
            ImGui::SetItemTooltip("Put every point on the terrain under it");
            int removeAt = -1;
            if (ImGui::BeginTable("points", 2, ImGuiTableFlags_SizingStretchProp)) {
                for (int i = 0; i < (int)s.Points.size(); i++) {
                    ImGui::PushID(i);
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(-1.0f);
                    char label[16];
                    std::snprintf(label, sizeof(label), "##p%d", i);
                    ImGui::DragFloat3(label, &s.Points[i].x, 0.05f, 0.0f, 0.0f, "%.2f");
                    ImGui::SetItemTooltip("Point %d (the entity's space)", i + 1);
                    ImGui::TableNextColumn();
                    ImGui::BeginDisabled(s.Points.size() <= 2);
                    if (ImGui::SmallButton("x")) removeAt = i;
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (removeAt >= 0) s.Points.erase(s.Points.begin() + removeAt);
            if (ImGui::Button("+ Point")) {
                // on along the last direction
                const size_t n = s.Points.size();
                const glm::vec3 d = n >= 2 ? s.Points[n - 1] - s.Points[n - 2] : glm::vec3(0.0f, 0.0f, 5.0f);
                s.Points.push_back((n ? s.Points.back() : glm::vec3(0.0f)) + (glm::length(d) > 1e-3f ? glm::normalize(d) * 5.0f : glm::vec3(0.0f, 0.0f, 5.0f)));
            }
            ImGui::SameLine();
            if (ImGui::Button("Remove##spline")) e.Remove<SplineComponent>();
            ImGui::PopID();
        }
        if (e.Has<RoadComponent>() && ImGui::CollapsingHeader(e.Get<RoadComponent>().Kind == RoadKind::River ? "River" : "Road", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& r = e.Get<RoadComponent>();
            ImGui::PushID("road");
            int kind = (int)r.Kind;
            if (ImGui::Combo("Kind", &kind, "Road\0River\0")) r.Kind = (RoadKind)kind;
            const bool river = r.Kind == RoadKind::River;
            ImGui::DragFloat("Width", &r.Width, 0.05f, 0.01f, 1000.0f, "%.2f m");
            if (!river) {
                ImGui::Checkbox("Follow the ground", &r.Conform);
                ImGui::SetItemTooltip("Lie on the terrain across and along (else at the spline's own height)");
                ImGui::DragFloat("Lift", &r.Lift, 0.005f, -10.0f, 10.0f, "%.3f m");
                ImGui::SetItemTooltip("Height over the ground / the spline (keeps it from flickering into the terrain)");
            }
            else {
                ImGui::DragFloat("Depth", &r.Depth, 0.05f, 0.01f, 100.0f, "%.2f m");
                ImGui::DragFloat("Flow", &r.Flow, 0.02f, -50.0f, 50.0f, "%.2f m/s");
                ImGui::SetItemTooltip("How fast floating things drift along the spline (negative: against its direction)");
            }
            ImGui::DragFloat("Step", &r.Step, 0.05f, 0.25f, 10.0f, "%.2f m");
            ImGui::SetItemTooltip("Metres between cross-sections along the spline");
            ImGui::DragFloat("Texture length", &r.UVLength, 0.05f, 0.01f, 1000.0f, "%.2f m");
            ImGui::SetItemTooltip("Metres along per texture repeat");
            ImGui::DragFloat("Blend", &r.Falloff, 0.05f, 0.0f, 100.0f, "%.2f m");
            ImGui::SetItemTooltip("Carving: how far beside it the ground blends back to what it was");
            if (ImGui::Button("Carve the terrain")) {
                const int n = CarveTerrain(m_Scene, e.GetHandle());
                LOG_INFO("{}: carved {} terrain samples", e.Get<TagComponent>().Tag, n);
                m_MaybeChanged = true;
            }
            ImGui::SetItemTooltip(river ? "Dig its channel into the terrain: Depth deep, banks a little over the water"
                                        : "Shape the terrain under it to the spline's height (one undo step)");
            ImGui::SameLine();
            ImGui::TextDisabled("%u triangles", r.Triangles);
            if (river && !e.Has<WaterComponent>()) {
                if (ImGui::Button("Add Water (to float things)")) e.Add<WaterComponent>();
            }
            if (!e.Has<SplineComponent>()) ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Needs a Spline");
            if (ImGui::Button("Remove##road")) e.Remove<RoadComponent>();
            ImGui::PopID();
        }
        if (e.Has<PerceptionComponent>() && ImGui::CollapsingHeader("Perception", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& p = e.Get<PerceptionComponent>();
            ImGui::PushID("perception");
            ImGui::Checkbox("Enabled", &p.Enabled);
            ImGui::SetItemTooltip("Off: it perceives nothing (others can still perceive it)");
            char team[64];
            std::snprintf(team, sizeof(team), "%s", p.Team.c_str());
            if (ImGui::InputText("Team", team, sizeof(team))) p.Team = team;
            ImGui::SetItemTooltip("Perceivers notice those of other teams. Empty: nobody perceives it (it may still perceive)");
            ImGui::Checkbox("Sight", &p.Sight);
            if (p.Sight) {
                ImGui::DragFloat("Sight range", &p.SightRange, 0.1f, 0.0f, 500.0f, "%.1f m");
                ImGui::DragFloat("Sight angle", &p.SightAngle, 0.5f, 0.0f, 360.0f, "%.0f deg");
                ImGui::SetItemTooltip("The whole cone round its +Z (forward), on the level");
                ImGui::DragFloat("Near range", &p.NearRange, 0.05f, 0.0f, 50.0f, "%.2f m");
                ImGui::SetItemTooltip("Within this it notices all round (behind it too), twice as fast");
                ImGui::DragFloat("Eye height", &p.EyeHeight, 0.01f, -10.0f, 10.0f, "%.2f m");
                ImGui::DragFloat("Notice time", &p.Notice, 0.01f, 0.01f, 30.0f, "%.2f s");
                ImGui::SetItemTooltip("Seconds to notice a fully visible target up close (3x at the edge of its range;\nlonger when partly hidden)");
            }
            ImGui::Checkbox("Hearing", &p.Hearing);
            if (p.Hearing) {
                ImGui::DragFloat("Hearing scale", &p.HearingScale, 0.01f, 0.0f, 10.0f, "%.2f");
                ImGui::SetItemTooltip("x how far sounds carry (3D sound effects: half their reach; through walls half that)");
            }
            ImGui::DragFloat("Memory", &p.Memory, 0.05f, 0.0f, 600.0f, "%.1f s");
            ImGui::SetItemTooltip("How long a noticed target is remembered unseen and unheard (then perception_lost)");
            ImGui::DragFloat("Target height", &p.TargetHeight, 0.01f, 0.0f, 20.0f, "%.2f m");
            ImGui::SetItemTooltip("How tall it is to others' eyes: they look at a quarter, half and nine tenths of it");
            if (m_PlayState != PlayState::Edit) {
                for (const PerceivedTarget& k : p.Known) {
                    const entt::entity te = m_Scene.FindByID(k.Target);
                    const char* name = te != entt::null ? m_Scene.Registry().get<TagComponent>(te).Tag.c_str() : "?";
                    ImGui::Text("%s: %.0f%%%s%s", name, k.Awareness * 100.0f, k.Seen ? ", seen" : "", k.Noticed ? ", noticed" : "");
                }
                if (p.HeardTime >= 0.0f) ImGui::TextDisabled("Heard %u noises, the last %.1f s ago", p.Heard, p.Clock - p.HeardTime);
            }
            if (ImGui::Button("Remove##perception")) e.Remove<PerceptionComponent>();
            ImGui::PopID();
        }

        if (e.Has<MotionMatchingComponent>() && ImGui::CollapsingHeader("Motion Matching", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& m = e.Get<MotionMatchingComponent>();
            ImGui::PushID("motionmatching");
            ImGui::Checkbox("On", &m.Enabled);
            auto listField = [](const char* label, std::vector<std::string>& list, const char* tip) {
                std::string text;
                for (const auto& s : list) text += (text.empty() ? "" : ", ") + s;
                char buf[1024];
                std::snprintf(buf, sizeof(buf), "%s", text.c_str());
                if (ImGui::InputText(label, buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    list.clear();
                    std::string cur;
                    for (const char* p = buf;; p++) {
                        if (*p == ',' || *p == 0) {
                            while (!cur.empty() && cur.back() == ' ') cur.pop_back();
                            size_t a = cur.find_first_not_of(' ');
                            if (a != std::string::npos) list.push_back(cur.substr(a));
                            cur.clear();
                            if (*p == 0) break;
                        }
                        else cur += *p;
                    }
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
            };
            listField("Clips", m.Clips, "Clip names, separated by commas (Enter applies); empty = every clip of the model");
            listField("Bones", m.Bones, "Bones compared, separated by commas; empty = feet / paws / hands and hips, found by name");
            ImGui::Checkbox("Follow the character controller", &m.FollowCharacter);
            ImGui::Checkbox("Turn to face where it goes", &m.Turn);
            if (m.Turn) ImGui::DragFloat("Turn speed", &m.TurnSpeed, 5.0f, 0.0f, 2000.0f, "%.0f deg/s");
            ImGui::DragFloat("Search every", &m.SearchInterval, 0.01f, 0.0f, 2.0f, "%.2f s");
            ImGui::DragFloat("Blend time", &m.BlendTime, 0.01f, 0.0f, 2.0f, "%.2f s");
            ImGui::DragFloat("Response time", &m.ResponseTime, 0.01f, 0.01f, 5.0f, "%.2f s");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("How quickly the wanted path bends to a new velocity (half way in this time)");
            ImGui::DragFloat("Pose weight", &m.PoseWeight, 0.05f, 0.0f, 10.0f);
            ImGui::DragFloat("Velocity weight", &m.VelocityWeight, 0.05f, 0.0f, 10.0f);
            ImGui::DragFloat("Trajectory weight", &m.TrajectoryWeight, 0.05f, 0.0f, 10.0f);
            ImGui::DragFloat("Facing weight", &m.FacingWeight, 0.05f, 0.0f, 10.0f);
            if (!e.Has<AnimatorComponent>()) ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "Needs an Animator");
            else if (!e.Get<AnimatorComponent>().Graph.empty()) ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "Its Animator plays a graph: motion matching is off");
            if (m_PlayState != PlayState::Edit && e.Has<AnimatorComponent>()) {
                const auto& an = e.Get<AnimatorComponent>();
                ImGui::TextDisabled("Playing %s at %.2f s, cost %.2f", an.ActiveClip.c_str(), an.Time, m.Cost);
                ImGui::TextDisabled("%u searches, %u jumps, moving %.2f m/s", m.Searches, m.Jumps, glm::length(m.Measured));
            }
            if (ImGui::Button("Remove##motionmatching")) e.Remove<MotionMatchingComponent>();
            ImGui::PopID();
        }

        if (e.Has<FractureComponent>() && ImGui::CollapsingHeader("Fracture", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& f = e.Get<FractureComponent>();
            ImGui::PushID("fracture");
            ImGui::Checkbox("Breakable", &f.Enabled);
            ImGui::SliderInt("Pieces", &f.Pieces, 2, 64);
            int seed = (int)f.Seed;
            if (ImGui::InputInt("Seed", &seed)) f.Seed = (uint32_t)std::max(seed, 0);
            ImGui::DragFloat("Strength", &f.Strength, 0.5f, 0.0f, 100000.0f, "%.1f N*s");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Impacts at least this strong break it (speed x mass: a 1 kg ball at 10 m/s = 10). 0 = only scripts");
            ImGui::SliderFloat("Smaller near the hit", &f.Concentrate, 0.0f, 1.0f);
            ImGui::DragFloat("Spread", &f.Spread, 0.05f, 0.0f, 50.0f, "%.2f m/s");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("How fast the pieces are thrown out from the point hit");
            const auto* rb = e.GetScene()->Registry().try_get<RigidBodyComponent>(e.GetHandle());
            if (!rb || rb->Type != BodyType::Dynamic) ImGui::DragFloat("Density", &f.Density, 10.0f, 1.0f, 20000.0f, "%.0f kg/m3");
            else ImGui::TextDisabled("The pieces share the body's %.1f kg", rb->Mass);
            ImGui::DragFloat("Pieces last", &f.PieceLifetime, 0.1f, 0.0f, 600.0f, f.PieceLifetime > 0.0f ? "%.1f s" : "forever");
            if (f.PieceLifetime > 0.0f) ImGui::DragFloat("Fade out", &f.FadeTime, 0.05f, 0.0f, 10.0f, "%.2f s");
            ImGui::SliderInt("Levels", &f.Depth, 1, 3);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("2 or 3: the pieces break again when hit (half as many pieces each)");
            char buf[512];
            std::snprintf(buf, sizeof(buf), "%s", f.InnerMaterial.c_str());
            if (ImGui::InputText("Inside material", buf, sizeof(buf))) f.InnerMaterial = buf;
            if (std::string dropped = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Material }); !dropped.empty()) f.InnerMaterial = dropped;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("The cut faces' material file (drop one here); empty = the outside's");
            ImGui::DragFloat("Inside texture scale", &f.InnerScale, 0.01f, 0.01f, 100.0f, "%.2f / m");
            std::snprintf(buf, sizeof(buf), "%s", f.Sound.c_str());
            if (ImGui::InputText("Sound", buf, sizeof(buf))) f.Sound = buf;
            if (std::string dropped = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Sound }); !dropped.empty()) f.Sound = dropped;
            ImGui::Checkbox("Dust", &f.Dust);
            if (ImGui::Button("Check the pieces")) {
                const auto* mr = e.GetScene()->Registry().try_get<MeshRendererComponent>(e.GetHandle());
                m_FracturePreview = "No mesh to break";
                if (mr && mr->Geometry) {
                    FractureSource src;
                    if (mr->Geometry->GetPartVertices(-1, src.Vertices, src.Indices)) {
                        for (Vertex& v : src.Vertices) v.Position = glm::vec3(mr->LocalOffset * glm::vec4(v.Position, 1.0f));
                        src.PartOf.assign(src.Indices.size() / 3, 0);
                        FractureOptions o;
                        o.Pieces = f.Pieces; o.Seed = f.Seed;
                        const auto t0 = std::chrono::steady_clock::now();
                        const auto pieces = FractureGeometry(src, o);
                        const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
                        bool closed = true;
                        size_t tris = 0;
                        for (const auto& p : pieces) { closed = closed && p.Closed; tris += p.Vertices.size() / 3; }
                        char text[256];
                        std::snprintf(text, sizeof(text), "%zu pieces, %zu triangles, cut in %.1f ms%s", pieces.size(), tris, ms,
                            closed ? "" : " (open: the mesh has holes, cut faces are missing)");
                        m_FracturePreview = text;
                    }
                    else m_FracturePreview = "Its geometry can't be cut (skinned)";
                }
                m_FracturePreviewFor = e.GetHandle();
            }
            if (m_FracturePreviewFor == e.GetHandle() && !m_FracturePreview.empty()) ImGui::TextDisabled("%s", m_FracturePreview.c_str());
            if (m_PlayState != PlayState::Edit) {
                if (f.Broken) ImGui::TextDisabled("Broken");
                else if (ImGui::Button("Break now")) {
                    const glm::vec3 c = glm::vec3(m_Scene.GetWorldMatrix(e.GetHandle())[3]);
                    m_Session->Scripts().Shatter(m_Scene, e.GetHandle(), c, glm::vec3(0.0f));
                }
            }
            if (ImGui::Button("Remove##fracture")) e.Remove<FractureComponent>();
            ImGui::PopID();
        }

        if (e.Has<ReverbZoneComponent>() && ImGui::CollapsingHeader("Reverb Zone", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& z = e.Get<ReverbZoneComponent>();
            ImGui::PushID("reverbzone");
            if (ImGui::DragFloat3("Box", &z.Size.x, 0.05f, 0.01f, 10000.0f)) z.Size = glm::max(z.Size, glm::vec3(0.01f));
            ImGui::DragFloat("Blend distance", &z.BlendDistance, 0.05f, 0.0f, 100.0f, "%.2f m");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("How far outside the box the room sound fades out");
            ImGui::SliderFloat("Reverb", &z.Wet, 0.0f, 1.0f);
            ImGui::SliderFloat("Room size", &z.Room, 0.0f, 1.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("How long the reverb rings");
            ImGui::SliderFloat("Damping", &z.Damping, 0.0f, 1.0f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Higher = a darker, softer room (curtains, wood); lower = bright (stone, tiles)");
            ImGui::SliderFloat("Echo", &z.EchoWet, 0.0f, 1.0f);
            if (z.EchoWet > 0.0f) {
                ImGui::SliderFloat("Echo delay", &z.EchoDelay, 0.01f, 2.0f, "%.2f s");
                ImGui::SliderFloat("Echo decay", &z.EchoDecay, 0.0f, 0.95f);
            }
            if (m_PlayState != PlayState::Edit) {
                const AudioReverb& now = m_Session->Audio().CurrentReverb();
                float share = -1.0f;
                for (const AudioReverbSlot& s : m_Session->Audio().ReverbSlots())
                    if (s.Zone == e.GetHandle()) share = s.Weight;
                if (share > 0.001f) ImGui::TextDisabled("Heard now: %.0f%%%s", share * 100.0f, now.Zone == e.GetHandle() ? " (the main room)" : "");
                else ImGui::TextDisabled("Not heard now");
            }
            if (ImGui::Button("Remove##rz")) e.Remove<ReverbZoneComponent>();
            ImGui::PopID();
        }

        if (e.Has<LipSyncComponent>() && ImGui::CollapsingHeader("Lip Sync", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& l = e.Get<LipSyncComponent>();
            ImGui::PushID("lipsync");
            char src[128];
            snprintf(src, sizeof(src), "%s", l.Source.c_str());
            if (ImGui::InputTextWithHint("Voice from", "this entity's Audio Source", src, sizeof(src))) l.Source = src;
            ImGui::SetItemTooltip("The entity whose Audio Source the mouth follows while it plays (empty: this one).\n"
                "Scripts can also start a line: lip_sync:speak(sound) / play_cues(cues).");
            ImGui::SliderFloat("Strength", &l.Strength, 0.0f, 2.0f);
            ImGui::SliderFloat("Smoothing", &l.Smoothing, 0.0f, 0.3f, "%.2f s");
            ImGui::SetItemTooltip("How long the mouth takes to move to a new shape");
            ImGui::Checkbox("Analyse sounds without cues", &l.Auto);
            ImGui::SetItemTooltip("A sound's mouth shapes come from <sound>.lipsync.json beside it (Rhubarb Lip Sync's JSON).\n"
                "Without one, this works them out from the sound's loudness and brightness.");
            const Engine::Model* model = e.Has<MeshRendererComponent>() ?
                dynamic_cast<const Engine::Model*>(e.Get<MeshRendererComponent>().Geometry.get()) : nullptr;
            if (!model || model->MorphCount() == 0)
                ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Needs a model with blend shapes (Mesh Renderer)");
            else if (ImGui::TreeNode("Visemes")) {
                static const char* what[] = { "closed (M B P)", "slightly open (K S T)", "open (EH AE)", "wide open (AA)",
                                              "rounded (AO ER)", "puckered (UW W)", "teeth on lip (F V)", "tongue up (L)", "rest" };
                const auto& names = model->MorphNames();
                for (int k = 0; Engine::LipSync::kVisemes[k]; k++) {
                    const char v = Engine::LipSync::kVisemes[k];
                    auto own = std::find_if(l.Visemes.begin(), l.Visemes.end(), [&](const LipSyncViseme& x) { return x.Viseme == v; });
                    // the weights this viseme gives each target now (its own, else the defaults found on the model)
                    std::vector<float> w(names.size(), 0.0f);
                    const auto& shapes = own != l.Visemes.end() ? own->Shapes : Engine::LipSync::DefaultShapes(v);
                    for (const auto& [alts, weight] : shapes) {
                        size_t at = 0;
                        while (true) {
                            const size_t bar = alts.find('|', at);
                            const int i = model->FindMorph(alts.substr(at, bar == std::string::npos ? std::string::npos : bar - at));
                            if (i >= 0) { w[i] += weight; break; }
                            if (bar == std::string::npos) break;
                            at = bar + 1;
                        }
                    }
                    ImGui::PushID(k);
                    const bool open = ImGui::TreeNode("##v", "%c  %s%s%s", v, what[k], own != l.Visemes.end() ? "  (set here)" : "",
                        m_PlayState != PlayState::Edit && l.Viseme == v ? "  <" : "");
                    if (open) {
                        bool changed = false;
                        for (size_t i = 0; i < names.size(); i++)
                            changed |= ImGui::SliderFloat(names[i].c_str(), &w[i], 0.0f, 1.0f, "%.2f");
                        if (changed) {
                            LipSyncViseme nv;
                            nv.Viseme = v;
                            for (size_t i = 0; i < names.size(); i++) if (w[i] != 0.0f) nv.Shapes.emplace_back(names[i], w[i]);
                            if (own != l.Visemes.end()) *own = nv;
                            else l.Visemes.push_back(nv);
                        }
                        else if (own != l.Visemes.end() && ImGui::SmallButton("Use the defaults")) l.Visemes.erase(own);
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                ImGui::TreePop();
            }
            if (m_PlayState != PlayState::Edit) ImGui::TextDisabled("Viseme now: %c%s", l.Viseme, l.Own ? " (a line from a script)" : "");
            if (ImGui::Button("Remove##ls")) e.Remove<LipSyncComponent>();
            ImGui::PopID();
        }

        if (e.Has<DecalComponent>() && ImGui::CollapsingHeader("Decal", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& d = e.Get<DecalComponent>();
            ImGui::PushID("decal");
            ImGui::Checkbox("Visible", &d.Visible);
            if (ImGui::DragFloat3("Box", &d.Size.x, 0.02f, 0.001f, 1000.0f)) d.Size = glm::max(d.Size, glm::vec3(0.001f));
            ImGui::SetItemTooltip("Width, height (how far it reaches up and down: Y is the way it projects) and depth, in the entity's space");
            int shape = (int)d.Shape;
            if (ImGui::Combo("Shape", &shape, "Circle\0Square\0Texture\0")) d.Shape = (Decal::Shape)shape;
            if (d.Shape == Decal::Shape::Texture) {
                const auto registry = m_Resources->Registry();
                std::string current = d.Texture ? registry.TextureName(d.Texture) : "(none)";
                if (current.rfind("texture:", 0) == 0) current = current.substr(8);
                if (ImGui::BeginCombo("Texture##decal", current.c_str())) {
                    if (ImGui::Selectable("(none)", !d.Texture)) d.Texture = nullptr;
                    std::error_code ec;
                    for (const auto& file : std::filesystem::directory_iterator(std::filesystem::u8path(Projects::Current().AssetDir()) / "Textures", ec)) {
                        const std::string rel = "Textures/" + file.path().filename().string();
                        if (AssetBrowser::KindOf(rel) != AssetBrowser::Kind::Texture) continue;
                        if (ImGui::Selectable(rel.c_str(), current == rel))
                            if (auto t = m_Resources->LoadTexture(rel)) d.Texture = t;
                    }
                    ImGui::EndCombo();
                }
                if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Texture }); !drop.empty())
                    if (auto t = m_Resources->LoadTexture(drop)) d.Texture = t;
                ImGui::SetItemTooltip("Its alpha is the shape, its colour is tinted by Color");
            }
            ImGui::ColorEdit3("Color##decal", &d.Color.x);
            ImGui::SliderFloat("Alpha##decal", &d.Alpha, 0.0f, 1.0f);
            if (d.Shape != Decal::Shape::Texture) {
                ImGui::SliderFloat("Outline", &d.Thickness, 0.0f, 1.0f);
                ImGui::SetItemTooltip("0 = filled; more = a ring / frame this wide (a share of the half size)");
                if (d.Thickness > 0.0f) ImGui::SliderFloat("Inside", &d.Fill, 0.0f, 1.0f);
                ImGui::SliderFloat("Softness##decal", &d.Softness, 0.0f, 1.0f);
            }
            ImGui::DragFloat("Emission##decal", &d.Emission, 0.01f, 0.0f, 50.0f);
            ImGui::SetItemTooltip("Brightness: more than 1 glows (bloom)");
            {   // relief: a normal map (linear) bends the shading of the surface under it
                const auto registry = m_Resources->Registry();
                std::string current = d.NormalMap ? registry.TextureName(d.NormalMap) : "(none)";
                if (current.rfind("normal:", 0) == 0) current = current.substr(7);
                if (ImGui::BeginCombo("Normal map##decal", current.c_str())) {
                    if (ImGui::Selectable("(none)", !d.NormalMap)) d.NormalMap = nullptr;
                    std::error_code ec;
                    for (const auto& file : std::filesystem::recursive_directory_iterator(std::filesystem::u8path(Projects::Current().AssetDir()) / "Textures", ec)) {
                        const std::string name = file.path().filename().string();
                        if (name.find("normal") == std::string::npos && name.find("_n.") == std::string::npos) continue;
                        const std::string rel = "Textures/" + std::filesystem::relative(file.path(), std::filesystem::u8path(Projects::Current().AssetDir()) / "Textures", ec).generic_string();
                        if (AssetBrowser::KindOf(rel) != AssetBrowser::Kind::Texture) continue;
                        if (ImGui::Selectable(rel.c_str(), current == rel))
                            if (auto t = m_Resources->LoadDataTexture(rel)) d.NormalMap = t;
                    }
                    ImGui::EndCombo();
                }
                if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Texture }); !drop.empty())
                    if (auto t = m_Resources->LoadDataTexture(drop)) d.NormalMap = t;
                ImGui::SetItemTooltip("A tangent-space normal map (files named *normal*; or drop any image): the surface under the decal\n"
                                      "is shaded as if bent by it, lit by the sun and the sky. With Alpha 0 the decal is only that relief.");
                if (d.NormalMap) ImGui::SliderFloat("Relief##decal", &d.NormalStrength, 0.0f, 4.0f);
            }
            ImGui::Checkbox("On glass##decal", &d.OnGlass);
            ImGui::SetItemTooltip("Also project onto see-through surfaces (glass, water) in the box. Costs a depth pass of the see-through\n"
                                  "parts in frames that show such a decal.");
            if (ImGui::Button("Remove##decal")) e.Remove<DecalComponent>();
            ImGui::PopID();
        }

        if (e.Has<ReflectionProbeComponent>() && ImGui::CollapsingHeader("Reflection Probe", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& p = e.Get<ReflectionProbeComponent>();
            ImGui::PushID("reflectionprobe");
            if (ImGui::DragFloat3("Box size", &p.Size.x, 0.05f, 0.05f, 2000.0f, "%.2f m")) p.Size = glm::max(p.Size, glm::vec3(0.05f));
            ImGui::SetItemTooltip("The area it lights, centred on the entity (its rotation and scale apply). Fit it to the room's walls");
            ImGui::DragFloat("Blend distance", &p.BlendDistance, 0.01f, 0.0f, 100.0f, "%.2f m");
            ImGui::SetItemTooltip("It fades out over this distance outside the box (not onto surfaces facing away from it).\nWhere boxes overlap, the smaller one wins");
            ImGui::Checkbox("Box projection", &p.BoxProjection);
            ImGui::SetItemTooltip("Reflections act as if the surroundings were on the box's walls (rooms, corridors).\nOff: as if far away (open spaces)");
            ImGui::DragFloat("Intensity", &p.Intensity, 0.01f, 0.0f, 10.0f, "%.2f");
            ImGui::Checkbox("Diffuse light", &p.Diffuse);
            ImGui::SetItemTooltip("It also replaces the sky's ambient light inside the box (a closed room gets darker).\nOff: reflections only");
            ImGui::Checkbox("Realtime", &p.Realtime);
            ImGui::SetItemTooltip("Captured again and again while the game runs, a few faces a frame: shows moving things,\nchanging lights and the time of day, and follows the entity. Costs about a sixth of a bake each frame");
            if (p.Realtime) {
                ImGui::SliderInt("Faces a frame", &p.FacesPerFrame, 1, 6);
                ImGui::SetItemTooltip("Cube faces drawn each frame: 6 = a whole capture every frame (slow), 1 = one every 7 frames");
                ImGui::DragFloat("Interval", &p.Interval, 0.01f, 0.0f, 60.0f, "%.2f s");
                ImGui::SetItemTooltip("Seconds between captures (0 = back to back)");
                ImGui::TextDisabled("Captures: %u", p.Updates);
            }
            if (ImGui::Button("Bake")) p.BakeRequest++;
            ImGui::SetItemTooltip("Capture the scene again from here (it is baked by itself when it moves or the sky changes)");
            ImGui::SameLine();
            if (ImGui::Button("Bake all")) for (auto [pe, pp] : m_Scene.Registry().view<ReflectionProbeComponent>().each()) pp.BakeRequest++;
            ImGui::SameLine();
            if (ImGui::Button("Remove##probe")) e.Remove<ReflectionProbeComponent>();
            ImGui::TextDisabled("Captured from the entity's position (Rendered view)");
            ImGui::PopID();
        }

        if (e.Has<LightProbeVolumeComponent>() && ImGui::CollapsingHeader("Light Probe Volume", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& v = e.Get<LightProbeVolumeComponent>();
            ImGui::PushID("lightvolume");
            if (ImGui::DragFloat3("Box size", &v.Size.x, 0.05f, 0.1f, 2000.0f, "%.2f m")) v.Size = glm::max(v.Size, glm::vec3(0.1f));
            ImGui::SetItemTooltip("The area it lights, centred on the entity (its rotation and scale apply)");
            if (ImGui::DragFloat("Spacing", &v.Spacing, 0.02f, 0.1f, 50.0f, "%.2f m")) v.Spacing = std::max(v.Spacing, 0.1f);
            ImGui::SetItemTooltip("Metres between the points that hold the light. Smaller: finer light, a longer bake");
            ImGui::DragFloat("Blend distance", &v.BlendDistance, 0.01f, 0.0f, 100.0f, "%.2f m");
            ImGui::DragFloat("Intensity", &v.Intensity, 0.01f, 0.0f, 10.0f, "%.2f");
            bool leaks = v.Validity > 0.0f;
            if (ImGui::Checkbox("Prevent leaks", &leaks)) v.Validity = leaks ? 0.25f : 0.0f;
            ImGui::SetItemTooltip("Points inside walls (their capture sees the backs of surfaces) take their neighbours' light and\n"
                                  "count for almost nothing, so light from the other side of a wall doesn't leak in");
            if (leaks) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.0f);
                ImGui::SliderFloat("##validity", &v.Validity, 0.02f, 0.9f, "back faces > %.2f");
                ImGui::SetItemTooltip("A point counts as inside geometry when more than this share of what it sees is back faces");
            }
            ImGui::Checkbox("Leave out moving objects", &v.IgnoreMoving);
            ImGui::SetItemTooltip("Bakes leave out what moves (bodies that aren't static, characters, animated models), which\n"
                                  "would otherwise stay baked into the light where they happened to be");
            uint32_t nx, ny, nz;
            glm::vec3 t, s; glm::quat r;
            Scene::Decompose(m_Scene.GetWorldMatrix(e.GetHandle()), t, r, s);
            LightProbeVolumes::GridFor(glm::abs(v.Size * s), v.Spacing, nx, ny, nz);
            ImGui::TextDisabled("%u x %u x %u = %u points", nx, ny, nz, nx * ny * nz);
            if (v.Baking) {
                ImGui::ProgressBar(v.Points ? (float)v.Done / (float)v.Points : 0.0f, ImVec2(-1, 0));
            } else if (v.Ready) {
                if (v.Validity > 0.0f) ImGui::TextDisabled("Baked: %u point(s) inside geometry", v.Invalid);
                else ImGui::TextDisabled("Baked");
            } else ImGui::TextDisabled("Not baked (Rendered view bakes it)");
            if (ImGui::Button("Bake")) v.BakeRequest++;
            ImGui::SetItemTooltip("Bake again (it bakes by itself when it moves, changes size, the sky changes, or the level\n"
                                  "changes while editing: static meshes, lights, terrain)");
            ImGui::SameLine();
            if (ImGui::Button("Remove##lightvolume")) e.Remove<LightProbeVolumeComponent>();
            ImGui::PopID();
        }

        if (e.Has<GrassBlockerComponent>() && ImGui::CollapsingHeader("Grass Blocker", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& b = e.Get<GrassBlockerComponent>();
            ImGui::PushID("grassblocker");
            int shape = (int)b.Shape;
            if (ImGui::Combo("Shape", &shape, "Box\0Circle\0Capsule\0")) b.Shape = (GrassBlockerShape)shape;
            switch (b.Shape) {
            case GrassBlockerShape::Box:
                ImGui::DragFloat2("Size", &b.Size.x, 0.05f, 0.05f, 1000.0f, "%.2f m");
                ImGui::SetItemTooltip("X by Z, in the entity's space (its rotation and scale apply)");
                break;
            case GrassBlockerShape::Circle:
                ImGui::DragFloat("Diameter", &b.Size.x, 0.05f, 0.05f, 1000.0f, "%.2f m");
                break;
            case GrassBlockerShape::Capsule:
                ImGui::DragFloat("Length", &b.Size.x, 0.05f, 0.05f, 1000.0f, "%.2f m");
                ImGui::SetItemTooltip("End to end, along the entity's X: rotate it to aim a path");
                ImGui::DragFloat("Width", &b.Size.y, 0.05f, 0.05f, 1000.0f, "%.2f m");
                break;
            }
            b.Size = glm::max(b.Size, glm::vec2(0.05f));
            ImGui::DragFloat("Soft edge", &b.Softness, 0.01f, 0.0f, 50.0f, "%.2f m");
            ImGui::SetItemTooltip("The grass thins out over this distance inside the edge, instead of stopping at a line");
            ImGui::TextDisabled("Keeps every grass field out of this area. Editor only: never rendered.");
            if (ImGui::Button("Remove##grassblocker")) e.Remove<GrassBlockerComponent>();
            ImGui::PopID();
        }

        if (e.Has<FoliageComponent>() && ImGui::CollapsingHeader("Foliage", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& f = e.Get<FoliageComponent>();
            ImGui::PushID("foliage");
            ImGui::TextDisabled("%.0f clumps", f.Size.x * f.Size.y * f.Density);
            ImGui::SameLine();
            if (ImGui::SmallButton("New seed")) f.Seed = f.Seed * 1664525u + 1013904223u;
            ImGui::SeparatorText("Area");
            ImGui::DragFloat2("Size", &f.Size.x, 0.1f, 0.1f, 1000.0f, "%.1f m");
            ImGui::SetItemTooltip("In the entity's X/Z, centred on it. The clumps stand on its height.");
            ImGui::DragFloat("Density", &f.Density, 0.1f, 0.05f, 60.0f, "%.1f / m2");
            int seed = (int)f.Seed;
            if (ImGui::DragInt("Seed", &seed, 1.0f, 0, INT_MAX)) f.Seed = (uint32_t)std::max(seed, 0);
            ImGui::Checkbox("Avoid static objects", &f.AvoidStatic);
            ImGui::SetItemTooltip("No grass under Static meshes standing on the ground: walls, floors, props.\nMoving them scatters it again.");
            ImGui::Checkbox("Follow terrain", &f.FollowTerrain);
            ImGui::SetItemTooltip("Over a terrain, the clumps stand on its surface instead of the entity's height");
            {
                const char* layers[] = { "Anywhere", "Terrain layer 1", "Terrain layer 2", "Terrain layer 3", "Terrain layer 4" };
                int layer = std::clamp(f.TerrainLayer + 1, 0, 4);
                if (ImGui::Combo("Grows on", &layer, layers, 5)) f.TerrainLayer = layer - 1;
                ImGui::SetItemTooltip("Only where that layer of a terrain is painted (painting it there grows grass)");
            }
            ImGui::DragFloat("Draw distance", &f.DrawDistance, 0.5f, 2.0f, 500.0f, "%.0f m");
            ImGui::SetItemTooltip("The grass thins out over the second half of this distance");
            ImGui::SeparatorText("Look");
            ImGui::DragFloat("Height", &f.Height, 0.01f, 0.02f, 5.0f, "%.2f m");
            ImGui::SliderFloat("Height variation", &f.HeightVariation, 0.0f, 0.95f);
            ImGui::DragFloat("Width", &f.Width, 0.01f, 0.1f, 5.0f, "x %.2f");
            ImGui::ColorEdit3("Root color", &f.BaseColor.x);
            ImGui::ColorEdit3("Tip color", &f.TipColor.x);
            ImGui::ColorEdit3("Dry color", &f.DryColor.x);
            ImGui::SliderFloat("Dry patches", &f.DryAmount, 0.0f, 1.0f);
            ImGui::SliderFloat("Flowers", &f.FlowerAmount, 0.0f, 1.0f);
            ImGui::SliderFloat("Roughness", &f.Roughness, 0.05f, 1.0f);
            ImGui::SliderFloat("Ground shade", &f.GroundShade, 0.0f, 1.0f);
            ImGui::SetItemTooltip("How much the grass darkens the ground under it: its sunlight, and half as much of the sky light\n"
                "(a steady stand-in for the shade the blades cast; 0 = none)");
            ImGui::SeparatorText("Wind and touch");
            ImGui::DragFloat("Wind strength", &f.WindStrength, 0.01f, 0.0f, 3.0f);
            ImGui::DragFloat("Wind speed", &f.WindSpeed, 0.01f, 0.0f, 5.0f);
            ImGui::SliderFloat("Wind direction", &f.WindDirection, 0.0f, 360.0f, "%.0f deg");
            ImGui::SetItemTooltip("Around Y: 0 blows towards +X, 90 towards +Z");
            ImGui::SliderFloat("Interaction", &f.Interaction, 0.0f, 2.0f);
            ImGui::SetItemTooltip("How far moving bodies (dynamic, kinematic) and foliage.push bend the grass");
            ImGui::DragFloat("Recovery", &f.Recovery, 0.01f, 0.05f, 20.0f, "%.2f s");
            ImGui::SetItemTooltip("Seconds for pressed grass to stand up again");
            if (ImGui::Button("Remove##foliage")) e.Remove<FoliageComponent>();
            ImGui::PopID();
        }

        if (e.Has<TerrainComponent>() && ImGui::CollapsingHeader("Terrain", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (m_PlayState != PlayState::Edit) ImGui::TextDisabled("Stop Play to edit the terrain");
            else m_TerrainEditor.DrawInspector(m_Scene, e.GetHandle(), *m_Resources, Projects::Current().AssetDir());
            if (ImGui::Button("Remove##terrain")) { m_TerrainEditor.SetTool(TerrainEditor::Tool::None); e.Remove<TerrainComponent>(); }
        }

        if (e.Has<AnimatorComponent>() && ImGui::CollapsingHeader("Animator", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& an = e.Get<AnimatorComponent>();
            const auto* mr = e.Has<MeshRendererComponent>() ? &e.Get<MeshRendererComponent>() : nullptr;
            const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
            if (!model || !model->IsSkinned()) {
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "Needs a Mesh Renderer with an animated model");
            }
            else {
                // Animation graph: state machines instead of a single clip (AnimGraph Editor)
                auto setGraph = [&](const std::string& path) {
                    an.Graph = path;
                    an.GraphData = path.empty() ? nullptr : m_Resources->LoadAnimGraph(path);
                    an.GraphLayers.clear();
                };
                if (ImGui::BeginCombo("Graph", an.Graph.empty() ? "(none: play a clip)" : an.Graph.c_str())) {
                    if (ImGui::Selectable("(none: play a clip)", an.Graph.empty())) setGraph("");
                    for (const auto& f : ListAnimGraphFiles())
                        if (ImGui::Selectable(f.c_str(), an.Graph == f)) setGraph(f);
                    ImGui::EndCombo();
                }
                ImGui::SetItemTooltip("An animation graph (Assets/AnimGraphs): states, blends, layers and transitions\n"
                                      "driven by parameters. Drop one from the Assets panel.");
                if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::AnimGraph }); !drop.empty()) setGraph(drop);
                if (!an.Graph.empty()) {
                    if (ImGui::Button("Edit graph")) { m_AnimGraph.Open(an.Graph); m_ShowAnimGraph = true; }
                    if (!an.GraphData) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Can't load %s", an.Graph.c_str());
                    else {
                        const AnimGraph& g = *an.GraphData;
                        for (size_t l = 0; l < g.Layers.size(); l++)
                            ImGui::TextDisabled("%s: %s", g.Layers[l].Name.c_str(), AnimGraphStatePath(an, l).c_str());
                        // the parameters' current values (Edit mode: a preview; Play: the running game's)
                        for (const AnimParam& p : g.Params) {
                            auto it = an.Params.find(p.Name);
                            float& v = it != an.Params.end() ? it->second : (an.Params[p.Name] = p.Default);
                            const std::string label = p.Name + "##gp";
                            switch (p.Type) {
                            case AnimParamType::Float: ImGui::DragFloat(label.c_str(), &v, 0.01f); break;
                            case AnimParamType::Int: { int iv = (int)std::round(v); if (ImGui::DragInt(label.c_str(), &iv)) v = (float)iv; break; }
                            case AnimParamType::Bool: { bool b = v > 0.5f; if (ImGui::Checkbox(label.c_str(), &b)) v = b ? 1.0f : 0.0f; break; }
                            case AnimParamType::Trigger:
                                if (ImGui::Button(("Fire " + label).c_str())) v = 1.0f;
                                break;
                            }
                        }
                    }
                }
                if (an.Graph.empty() && ImGui::BeginCombo("Clip", an.Clip.empty() ? "(rest pose)" : an.Clip.c_str())) {
                    if (ImGui::Selectable("(rest pose)", an.Clip.empty())) an.Clip.clear();
                    for (const auto& name : model->AnimationNames())
                        if (ImGui::Selectable(name.c_str(), an.Clip == name)) an.Clip = name;
                    ImGui::EndCombo();
                }
                ImGui::SliderFloat("Speed##anim", &an.Speed, -2.0f, 3.0f);
                if (an.Graph.empty()) { ImGui::Checkbox("Loop##anim", &an.Loop); ImGui::SameLine(); }
                ImGui::Checkbox("Playing##anim", &an.Playing);
                if (an.Graph.empty()) {
                    ImGui::DragFloat("Blend time", &an.BlendTime, 0.01f, 0.0f, 2.0f, "%.2f s");
                    const float duration = model->AnimationDuration(model->FindAnimation(an.ActiveClip));
                    if (duration > 0.0f) ImGui::SliderFloat("Time##anim", &an.Time, 0.0f, duration, "%.2f s");
                }
                ImGui::TextDisabled("%u bones, %d animations. Plays during Play; drag Time to preview.",
                    model->BoneCount(), (int)model->AnimationNames().size());

                auto clipCombo = [&](const char* label, std::string& clip) {
                    if (ImGui::BeginCombo(label, clip.empty() ? "(none)" : clip.c_str())) {
                        for (const auto& name : model->AnimationNames())
                            if (ImGui::Selectable(name.c_str(), clip == name)) clip = name;
                        ImGui::EndCombo();
                    }
                };

                // Root motion: the root bone's sideways travel moves the entity
                ImGui::Checkbox("Root motion", &an.RootMotion);
                ImGui::SetItemTooltip("The root bone's sideways travel in the clip moves the entity\n"
                    "(use no Rigid Body, or a kinematic one)");
                if (an.RootMotion) {
                    if (ImGui::BeginCombo("Root bone", an.RootBone.empty() ? "(automatic)" : an.RootBone.c_str())) {
                        if (ImGui::Selectable("(automatic)", an.RootBone.empty())) an.RootBone.clear();
                        for (const auto& b : model->NodeNames())
                            if (ImGui::Selectable(b.c_str(), an.RootBone == b)) an.RootBone = b;
                        ImGui::EndCombo();
                    }
                }

                // Retarget clips: bake another skeleton's clips into this model (Model::RetargetClipsFrom; for good, list the
                // file in <model>.clips.json)
                if (ImGui::TreeNode("Retarget", "Retarget clips from another skeleton")) {
                    static std::string source;
                    static Model::RetargetReport report;
                    static std::string reportFor, error;
                    if (ImGui::BeginCombo("Source", source.empty() ? "(choose a model)" : source.c_str())) {
                        for (const auto& file : ListModelFiles())
                            if (ImGui::Selectable(file.c_str(), source == file)) source = file;
                        ImGui::EndCombo();
                    }
                    if (std::string dropped = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Model }); !dropped.empty()) source = dropped;
                    Model* m = const_cast<Model*>(model);
                    const std::string key = source + "|" + std::to_string((uintptr_t)m);
                    if (!source.empty() && reportFor != key) {            // the bone map, worked out once per choice
                        Model::RetargetOptions opt;
                        opt.MapOnly = true;
                        error.clear();
                        m->RetargetClipsFrom(Projects::Current().AssetDir() + source, opt, &error, &report);
                        reportFor = key;
                    }
                    if (!source.empty()) {
                        if (!error.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", error.c_str());
                        else {
                            ImGui::TextDisabled("%d bone(s) matched, %d not driven, hip height x %.2f", (int)report.Map.size(),
                                (int)report.Unmapped.size(), report.HeightRatio);
                            if (ImGui::TreeNode("RetargetMap", "Bone map")) {
                                for (const auto& [s, t] : report.Map) ImGui::Text("%s  ->  %s", s.c_str(), t.c_str());
                                for (const auto& u : report.Unmapped) ImGui::TextDisabled("(not driven)  %s", u.c_str());
                                ImGui::TreePop();
                            }
                            if (ImGui::Button("Retarget now")) {
                                std::string err;
                                Model::RetargetReport r;
                                const int n = m->RetargetClipsFrom(Projects::Current().AssetDir() + source, {}, &err, &r);
                                if (!err.empty()) LOG_ERROR("Retarget {}: {}", source, err);
                                else LOG_INFO("Retargeted {} clip(s) from {} onto this model", n, source);
                            }
                            ImGui::SameLine();
                            ImGui::TextDisabled("(until the editor closes; add it to <model>.clips.json to keep it)");
                        }
                    }
                    ImGui::TreePop();
                }

                // Layers: another clip over the base one, on a bone and everything below it
                if (ImGui::TreeNode("Layers", "Layers (%d)", (int)an.Layers.size())) {
                    const auto bones = model->NodeNames();
                    int removeLayer = -1;
                    for (int i = 0; i < (int)an.Layers.size(); i++) {
                        auto& L = an.Layers[i];
                        ImGui::PushID(i);
                        ImGui::SeparatorText(("Layer " + std::to_string(i + 1)).c_str());
                        clipCombo("Clip##layer", L.Clip);
                        if (ImGui::BeginCombo("Mask", L.Mask.empty() ? "(whole skeleton)" : L.Mask.c_str())) {
                            if (ImGui::Selectable("(whole skeleton)", L.Mask.empty())) L.Mask.clear();
                            for (const auto& b : bones)
                                if (ImGui::Selectable(b.c_str(), L.Mask == b)) L.Mask = b;
                            ImGui::EndCombo();
                        }
                        ImGui::SetItemTooltip("The layer moves this bone and everything below it");
                        ImGui::SliderFloat("Weight", &L.Weight, 0.0f, 1.0f);
                        ImGui::SliderFloat("Speed##layer", &L.Speed, -2.0f, 3.0f);
                        ImGui::Checkbox("Loop##layer", &L.Loop);
                        ImGui::SameLine();
                        ImGui::Checkbox("Additive", &L.Additive);
                        ImGui::SetItemTooltip("Add the clip's motion (relative to its first frame) instead of replacing the pose");
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Remove layer")) removeLayer = i;
                        ImGui::PopID();
                    }
                    if (removeLayer >= 0) an.Layers.erase(an.Layers.begin() + removeLayer);
                    if (an.Layers.size() < 8 && ImGui::Button("Add layer")) {
                        AnimLayer L;
                        L.Clip = an.Clip;
                        an.Layers.push_back(L);
                    }
                    ImGui::TreePop();
                }

                // Events: on_anim_event(self, name, clip) in scripts; "sound:Sounds/x.wav" plays a sound
                if (ImGui::TreeNode("Events", "Events (%d)", (int)an.Events.size())) {
                    int removeEvent = -1;
                    for (int i = 0; i < (int)an.Events.size(); i++) {
                        auto& ev = an.Events[i];
                        ImGui::PushID(1000 + i);
                        ImGui::SeparatorText(("Event " + std::to_string(i + 1)).c_str());
                        char buf[128];
                        std::snprintf(buf, sizeof(buf), "%s", ev.Name.c_str());
                        if (ImGui::InputText("Name##event", buf, sizeof(buf))) ev.Name = buf;
                        clipCombo("Clip##event", ev.Clip);
                        const float d = model->AnimationDuration(model->FindAnimation(ev.Clip));
                        ImGui::SliderFloat("Time##event", &ev.Time, 0.0f, std::max(d, 0.01f), "%.2f s");
                        if (ImGui::SmallButton("Remove event")) removeEvent = i;
                        ImGui::PopID();
                    }
                    if (removeEvent >= 0) an.Events.erase(an.Events.begin() + removeEvent);
                    if (ImGui::Button("Add event at current time"))
                        an.Events.push_back({ an.ActiveClip.empty() ? an.Clip : an.ActiveClip, an.Time, "event" });
                    ImGui::TextDisabled("Scripts: on_anim_event(self, name, clip).\nName \"sound:Sounds/x.wav\" plays that sound.");
                    ImGui::TreePop();
                }

                // IK: look at / reach for a target, on the final pose (also previews in Edit mode)
                if (ImGui::TreeNode("IK", "IK (%d)", (int)an.IK.size())) {
                    const auto bones = model->NodeNames();
                    int removeIK = -1;
                    for (int i = 0; i < (int)an.IK.size(); i++) {
                        auto& ik = an.IK[i];
                        ImGui::PushID(2000 + i);
                        ImGui::SeparatorText(("IK " + std::to_string(i + 1)).c_str());
                        int type = (int)ik.Type;
                        static const char* types[] = { "Look at (head)", "Limb (two bones)", "Chain (spine, tail)" };
                        if (ImGui::Combo("Type", &type, types, IM_ARRAYSIZE(types))) ik.Type = (IKType)type;
                        if (ImGui::BeginCombo("Bone##ik", ik.Bone.empty() ? "(choose)" : ik.Bone.c_str())) {
                            for (const auto& b : bones)
                                if (ImGui::Selectable(b.c_str(), ik.Bone == b)) ik.Bone = b;
                            ImGui::EndCombo();
                        }
                        ImGui::SetItemTooltip(ik.Type == IKType::Look ? "The head: it and Chain-1 parents turn"
                                              : ik.Type == IKType::Chain ? "The end of the chain: it reaches the target, the Chain bones above it bend"
                                                                         : "The end of the limb (paw, foot, hand)");
                        // Target: another entity, or a world point
                        const entt::entity targetEntity = ik.TargetID ? m_Scene.FindByID(ik.TargetID) : entt::null;
                        const std::string targetName = ik.TargetID == 0 ? "(world point)"
                            : targetEntity != entt::null ? m_Scene.Registry().get<TagComponent>(targetEntity).Tag : "(missing)";
                        if (ImGui::BeginCombo("Target", targetName.c_str())) {
                            if (ImGui::Selectable("(world point)", ik.TargetID == 0)) ik.TargetID = 0;
                            for (auto [te, tag, id] : m_Scene.Registry().view<TagComponent, IDComponent>().each()) {
                                if (te == e.GetHandle()) continue;
                                ImGui::PushID((int)entt::to_integral(te));
                                if (ImGui::Selectable(tag.Tag.c_str(), ik.TargetID == id.ID)) ik.TargetID = id.ID;
                                ImGui::PopID();
                            }
                            ImGui::EndCombo();
                        }
                        ImGui::DragFloat3(ik.TargetID ? "Offset" : "Point", &ik.Target.x, 0.02f);
                        ImGui::SliderFloat("Weight##ik", &ik.Weight, 0.0f, 1.0f);
                        if (ik.Type == IKType::Look) {
                            ImGui::SliderFloat("Max angle", &ik.MaxAngle, 0.0f, 180.0f, "%.0f deg");
                            ImGui::SliderInt("Chain", &ik.Chain, 1, 4);
                            ImGui::SetItemTooltip("How many bones share the turn: 1 = the head only, 2 = head and neck...");
                        }
                        else if (ik.Type == IKType::Chain) {
                            ImGui::SliderInt("Chain", &ik.Chain, 1, 12);
                            ImGui::SetItemTooltip("How many bones above the end bend (a spine and neck: 3 or 4; a tail: all of it)");
                            ImGui::SliderFloat("Max turn", &ik.MaxAngle, 0.0f, 180.0f, "%.0f deg");
                            ImGui::SetItemTooltip("How far each bone may turn from its animated rotation");
                        }
                        else {
                            ImGui::DragFloat3("Pole", &ik.Pole.x, 0.02f);
                            ImGui::SetItemTooltip("Which way the middle joint bends, in the entity's space (0 = keep the animation's bend)");
                        }
                        if (ImGui::SmallButton("Remove IK")) removeIK = i;
                        ImGui::PopID();
                    }
                    if (removeIK >= 0) an.IK.erase(an.IK.begin() + removeIK);
                    if (an.IK.size() < 8 && ImGui::Button("Add IK")) an.IK.push_back({});
                    ImGui::TextDisabled("Look faces the target within Max angle of the entity's +Z.\nScripts: set_ik, ik_weight, bone_position.");
                    ImGui::TreePop();
                }

                // Foot placement: feet on uneven ground during Play (rays through physics)
                FootPlacement& fp = an.Feet;
                if (ImGui::TreeNode("FootPlacement", "Foot placement%s", fp.Enabled ? " (on)" : "")) {
                    const auto bones = model->NodeNames();
                    ImGui::Checkbox("Enabled##feet", &fp.Enabled);
                    ImGui::SetItemTooltip("During Play, a ray under each foot finds the ground: feet move up or down to it\n"
                        "and turn with its slope, and the pelvis drops for the lowest one.\nThe entity's origin should be at the feet.");
                    int removeFoot = -1;
                    for (int i = 0; i < (int)fp.Feet.size(); i++) {
                        ImGui::PushID(3000 + i);
                        const std::string label = "Foot " + std::to_string(i + 1);
                        if (ImGui::BeginCombo(label.c_str(), fp.Feet[i].Bone.empty() ? "(choose)" : fp.Feet[i].Bone.c_str())) {
                            for (const auto& b : bones)
                                if (ImGui::Selectable(b.c_str(), fp.Feet[i].Bone == b)) fp.Feet[i].Bone = b;
                            ImGui::EndCombo();
                        }
                        ImGui::SetItemTooltip("The end of the leg (ankle, paw): its parent and grandparent bend");
                        ImGui::SameLine();
                        if (ImGui::SmallButton("x")) removeFoot = i;
                        if (m_PlayState != PlayState::Edit && fp.Enabled) {
                            ImGui::TextDisabled("    ground %+.2f m%s", fp.Feet[i].Lift, fp.Feet[i].Ground > 0.5f ? "" : " (no hit)");
                            if (fp.ToeContact) ImGui::TextDisabled("    toe %+.2f m, foot pitched %+.0f deg", fp.Feet[i].ToeLift, fp.Feet[i].FootPitch);
                        }
                        ImGui::PopID();
                    }
                    if (removeFoot >= 0) fp.Feet.erase(fp.Feet.begin() + removeFoot);
                    if (fp.Feet.size() < 8 && ImGui::Button("Add foot")) fp.Feet.push_back({});
                    ImGui::SameLine();
                    if (ImGui::Button("Find feet")) {
                        // The topmost bone of each chain whose name says foot / ankle / paw (Foot01, not its Foot02 child)
                        auto lower = [](std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; };
                        auto isFoot = [&](int n) {
                            const std::string s = lower(bones[n]);
                            return s.find("foot") != std::string::npos || s.find("ankle") != std::string::npos || s.find("paw") != std::string::npos;
                        };
                        std::vector<FootIKLeg> found;
                        for (int n = 0; n < (int)bones.size(); n++) {
                            if (!isFoot(n) || (model->NodeParent(n) >= 0 && isFoot(model->NodeParent(n)))) continue;
                            if (model->NodeParent(n) < 0 || model->NodeParent(model->NodeParent(n)) < 0) continue;
                            found.push_back(FootIKLeg{ bones[n] });
                        }
                        if (!found.empty()) { fp.Feet = std::move(found); fp.Enabled = true; }
                        else LOG_WARN("Find feet: no bone named like foot, ankle or paw (add them by hand)");
                    }
                    if (ImGui::BeginCombo("Pelvis", fp.Pelvis.empty() ? "(automatic)" : fp.Pelvis.c_str())) {
                        if (ImGui::Selectable("(automatic)", fp.Pelvis.empty())) fp.Pelvis.clear();
                        for (const auto& b : bones)
                            if (ImGui::Selectable(b.c_str(), fp.Pelvis == b)) fp.Pelvis = b;
                        ImGui::EndCombo();
                    }
                    ImGui::SetItemTooltip("Lowered so the downhill leg reaches (automatic: the bone all legs hang from)");
                    ImGui::SliderFloat("Weight##feet", &fp.Weight, 0.0f, 1.0f);
                    ImGui::DragFloat("Step up", &fp.RayUp, 0.01f, 0.0f, 5.0f, "%.2f m");
                    ImGui::SetItemTooltip("The highest ground above the origin a foot goes up to");
                    ImGui::DragFloat("Step down", &fp.RayDown, 0.01f, 0.0f, 5.0f, "%.2f m");
                    ImGui::SetItemTooltip("The lowest ground below the origin a foot goes down to");
                    ImGui::DragFloat("Pelvis drop", &fp.MaxPelvisDrop, 0.01f, 0.0f, 5.0f, "%.2f m");
                    ImGui::SliderFloat("Align to slope", &fp.AlignSlope, 0.0f, 1.0f);
                    ImGui::SliderFloat("Max slope", &fp.MaxSlope, 0.0f, 89.0f, "%.0f deg");
                    ImGui::Checkbox("Heel and toe", &fp.ToeContact);
                    ImGui::SetItemTooltip("A second ray under each foot's toe (the foot bone's first child): the foot pitches so its\n"
                        "toe meets its own ground (a step's edge, a kerb) instead of following the slope under the heel");
                    ImGui::DragFloat("Smoothing", &fp.Smoothing, 0.1f, 0.0f, 60.0f, "%.1f /s");
                    ImGui::SetItemTooltip("How fast the feet follow the ground (0 = at once)");
                    ImGui::SliderFloat("Body pitch", &fp.BodyPitch, 0.0f, 1.0f);
                    ImGui::SetItemTooltip("How much the body noses up and down with the slope under the feet\n(quadrupeds: 1; bipeds usually stay upright: 0)");
                    ImGui::SliderFloat("Body roll", &fp.BodyRoll, 0.0f, 1.0f);
                    ImGui::SetItemTooltip("How much the body leans across a side slope");
                    if (fp.BodyPitch > 0.0f || fp.BodyRoll > 0.0f)
                        ImGui::SliderFloat("Max body tilt", &fp.MaxBodyTilt, 0.0f, 60.0f, "%.0f deg");
                    ImGui::TextDisabled("Scripts: e.animator:set_feet{...}, feet().");
                    ImGui::TreePop();
                }
            }
            if (ImGui::Button("Remove##animator")) e.Remove<AnimatorComponent>();
        }

        if (e.Has<ColliderComponent>() && ImGui::CollapsingHeader("Collider", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& c = e.Get<ColliderComponent>();
            // The body this shape joins: the nearest ancestor with a Rigid Body
            entt::entity body = entt::null;
            int guard = 0;
            for (entt::entity p = m_Scene.GetParent(e.GetHandle()); p != entt::null && guard++ < 256; p = m_Scene.GetParent(p))
                if (m_Scene.Registry().all_of<RigidBodyComponent>(p)) { body = p; break; }
            if (e.Has<RigidBodyComponent>())
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "This entity has its own Rigid Body: this collider is not used");
            else if (body == entt::null)
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "No Rigid Body above it: this collider does nothing");
            else
                ImGui::TextDisabled("Part of %s's body", m_Scene.Registry().get<TagComponent>(body).Tag.c_str());
            const bool dynamicBody = body != entt::null && m_Scene.Registry().get<RigidBodyComponent>(body).Type == BodyType::Dynamic;
            ShapeFields(e, c.Shape, c.Size, c.Center, false, dynamicBody);
            if (ImGui::Button("Remove##collider")) e.Remove<ColliderComponent>();
        }

        if (e.Has<ScriptComponent>() && ImGui::CollapsingHeader("Script", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& sc = e.Get<ScriptComponent>();
            if (ImGui::BeginCombo("Script", sc.Path.empty() ? "(none)" : sc.Path.c_str())) {
                // Rescanned while the list is open, so new files show up without a restart
                std::vector<std::string> files;
                std::error_code ec;
                const std::filesystem::path dir = std::filesystem::u8path(Projects::Current().AssetDir()) / "Scripts";
                for (const auto& f : std::filesystem::directory_iterator(dir, ec))
                    if (f.path().extension() == ".lua" || f.path().extension() == ".scriptgraph") files.push_back("Scripts/" + f.path().filename().string());
                std::sort(files.begin(), files.end());
                for (const auto& f : files)
                    if (ImGui::Selectable(f.c_str(), f == sc.Path)) sc.Path = f;
                ImGui::EndCombo();
            }
            if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Script, AssetBrowser::Kind::VisualScript }); !drop.empty()) sc.Path = drop;   // dragged from Assets
            char buf[256];
            std::snprintf(buf, sizeof(buf), "%s", sc.Path.c_str());
            if (ImGui::InputText("Path", buf, sizeof(buf))) sc.Path = buf;
            const bool exists = !sc.Path.empty() && std::filesystem::exists(Projects::Current().AssetDir() + sc.Path);
            if (!exists) ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "File not found in Assets/");
            ImGui::TextDisabled("Relative to Assets/. Loads on Play; F5 reloads while playing.");
            ImGui::BeginDisabled(!exists);
            if (ImGui::Button("Edit##script")) {         // the Script Editor, or the Visual Script Editor for a graph
                if (std::filesystem::path(sc.Path).extension() == ".scriptgraph") {
                    m_VisualScript.Open(sc.Path);
                    m_ShowVisualScript = true;
                    ImGui::SetWindowFocus("###VisualScript");
                }
                else {
                    m_DebuggerWin.OpenFile(sc.Path);
                    m_DebuggerWin.Editor().Focus();
                    m_ShowDebugger = true;
                    m_FocusDebugger = true;
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Remove##script")) e.Remove<ScriptComponent>();
        }

        if (e.Has<CameraComponent>() && ImGui::CollapsingHeader("Camera", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& c = e.Get<CameraComponent>();
            ImGui::SliderFloat("Field of view", &c.FOV, 10.0f, 120.0f, "%.0f deg");
            ImGui::DragFloat("Near", &c.Near, 0.01f, 0.01f, 10.0f);
            ImGui::DragFloat("Far", &c.Far, 1.0f, 1.0f, 5000.0f);
            ImGui::Checkbox("Primary", &c.Primary);
            // Culling: small objects by their size on screen, grass by a multiple of each field's draw distance
            float pct = c.SmallObjects * 100.0f;
            if (ImGui::SliderFloat("Hide small objects", &pct, 0.0f, 5.0f, pct > 0.0f ? "below %.2f%% of view" : "off"))
                c.SmallObjects = std::max(pct, 0.0f) / 100.0f;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("A part whose bounding sphere covers less than this share of the view height is not drawn,\n"
                    "nor its shadow: small props go first, buildings much later. No setup per object.\n"
                    "Scene Settings > Levels of Detail > distance scale stretches it too. 0 = off.");
            if (c.SmallObjects > 0.0f) {
                const float lodScale = std::max(m_Scene.Lod.DistanceScale, 0.01f);
                const float d = 0.866f / (c.SmallObjects * std::tan(glm::radians(c.FOV) * 0.5f)) * lodScale;
                ImGui::TextDisabled("A 1 m crate hides beyond about %.0f m, a 10 m house beyond %.0f m", d, d * 10.0f);   // box half-diagonal 0.866
            }
            ImGui::SliderFloat("Grass distance", &c.GrassDistance, 0.0f, 3.0f, c.GrassDistance > 0.0f ? "x %.2f" : "no grass");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Multiplies every grass field's Draw distance through this camera (1 = their own)");
            ImGui::TextDisabled("Looks along local -Z. Play shows the primary camera.");
            if (ImGui::Button("Remove##camera")) e.Remove<CameraComponent>();
        }

        if (e.Has<AudioSourceComponent>() && ImGui::CollapsingHeader("Audio Source", ImGuiTreeNodeFlags_DefaultOpen)) {
            auto& a = e.Get<AudioSourceComponent>();
            if (ImGui::BeginCombo("Clip", a.Clip.empty() ? "(none)" : a.Clip.c_str())) {
                for (const auto& f : ListSoundFiles())
                    if (ImGui::Selectable(f.c_str(), f == a.Clip)) a.Clip = f;
                ImGui::EndCombo();
            }
            if (auto drop = AssetBrowser::AcceptDrop({ AssetBrowser::Kind::Sound }); !drop.empty()) a.Clip = drop;   // dragged from Assets
            ImGui::SameLine();
            if (ImGui::SmallButton("Preview")) m_Session->Audio().Play(a.Clip, a.Volume, a.Pitch, a.Bus);
            if (ImGui::BeginCombo("Bus##audio", AudioBusLabel(a.Bus))) {
                for (int i = 0; i < kAudioBusCount; i++)
                    if (ImGui::Selectable(AudioBusLabel((AudioBus)i), a.Bus == (AudioBus)i)) a.Bus = (AudioBus)i;
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("The mixer bus: its volume is in Scene Settings > Audio and the game's settings menu");
            ImGui::SliderFloat("Volume##audio", &a.Volume, 0.0f, 2.0f);
            ImGui::SliderFloat("Pitch##audio", &a.Pitch, 0.25f, 3.0f);
            ImGui::Checkbox("Loop", &a.Loop);
            ImGui::SameLine();
            ImGui::Checkbox("Play on start", &a.PlayOnStart);
            ImGui::SameLine();
            ImGui::Checkbox("3D", &a.Spatial);
            if (a.Spatial) {
                ImGui::DragFloat("Full volume within", &a.MinDistance, 0.1f, 0.01f, 100.0f, "%.1f m");
                ImGui::DragFloat("Fades out to", &a.MaxDistance, 0.5f, 0.1f, 500.0f, "%.1f m");
                ImGui::SliderFloat("Occlusion##audio", &a.Occlusion, 0.0f, 1.0f);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much walls between the listener and the source muffle it (quieter, duller). 0 = never");
                ImGui::SliderFloat("Reverb send##audio", &a.Reverb, 0.0f, 1.0f);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much of it goes to the room sound of the Reverb Zone the listener is in (3D sources only)");
                ImGui::Checkbox("Heard round corners", &a.Around);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("When a wall is in the way, it is heard from the way round it (one corner), less muffled");
                if (m_PlayState != PlayState::Edit) {
                    const AudioSourcePath p = m_Session->Audio().SourcePath(e.GetHandle());
                    ImGui::TextDisabled("Occluded now: %.0f%%", m_Session->Audio().SourceOcclusion(e.GetHandle()) * 100.0f);
                    if (p.Around) ImGui::TextDisabled("Heard round a corner: %.1f m, turning %.0f deg", p.Length, p.Bend);
                }
            }
            ImGui::TextDisabled("Plays during Play. Assets/Sounds: .wav .mp3 .flac");
            if (ImGui::Button("Remove##audio")) e.Remove<AudioSourceComponent>();
        }

        ImGui::Separator();
        if (ImGui::Button("Add Component")) ImGui::OpenPopup("AddComponent");
        if (ImGui::BeginPopup("AddComponent")) {
            if (!e.Has<SpinComponent>() && ImGui::MenuItem("Spin"))        e.Add<SpinComponent>().Speed = glm::vec3(0.0f, 1.0f, 0.0f);
            if (!e.Has<OrbitComponent>() && ImGui::MenuItem("Orbit"))       e.Add<OrbitComponent>();
            if (!e.Has<PointLightComponent>() && ImGui::MenuItem("Point Light")) e.Add<PointLightComponent>();
            if (!e.Has<PointLightComponent>() && ImGui::MenuItem("Spot Light")) e.Add<PointLightComponent>().SpotAngle = 45.0f;
            if (!e.Has<MeshRendererComponent>() && ImGui::MenuItem("Mesh Renderer (cube)"))
                e.Add<MeshRendererComponent>().Geometry = m_Cube;
            if (!e.Has<DirectionalLightComponent>() && ImGui::MenuItem("Directional Light")) e.Add<DirectionalLightComponent>();
            if (!e.Has<RigidBodyComponent>() && ImGui::MenuItem("Rigid Body")) {
                auto& rb = e.Add<RigidBodyComponent>();
                if (e.Has<MeshRendererComponent>()) FitCollider(e.Get<MeshRendererComponent>(), rb);
            }
            if (!e.Has<CharacterControllerComponent>() && ImGui::MenuItem("Character Controller")) {
                auto& c = e.Add<CharacterControllerComponent>();
                if (e.Has<MeshRendererComponent>()) {        // fit the capsule round the mesh, like a collider
                    ColliderShape shape = ColliderShape::Capsule;
                    glm::vec3 size(2.0f * c.Radius, c.Height, 2.0f * c.Radius), center = c.Center;
                    FitCollider(e.Get<MeshRendererComponent>(), shape, size, center);
                    c.Radius = std::max(0.05f, 0.5f * std::max(size.x, size.z));
                    c.Height = std::max(2.0f * c.Radius, size.y);
                    c.Center = center;
                }
            }
            if (!e.Has<ParticleEmitterComponent>() && ImGui::MenuItem("Particle Emitter")) e.Add<ParticleEmitterComponent>();
            if (!e.Has<TrailComponent>() && ImGui::MenuItem("Trail")) e.Add<TrailComponent>();
            if (!e.Has<FoliageComponent>() && ImGui::MenuItem("Foliage")) e.Add<FoliageComponent>();
            if (!e.Has<GrassBlockerComponent>() && ImGui::MenuItem("Grass Blocker")) e.Add<GrassBlockerComponent>();
            if (!e.Has<ReflectionProbeComponent>() && ImGui::MenuItem("Reflection Probe")) e.Add<ReflectionProbeComponent>();
            if (!e.Has<LightProbeVolumeComponent>() && ImGui::MenuItem("Light Probe Volume")) e.Add<LightProbeVolumeComponent>();
            if (!e.Has<BehaviorTreeComponent>() && ImGui::MenuItem("Behavior Tree")) e.Add<BehaviorTreeComponent>();
            if (!e.Has<LevelStreamComponent>() && ImGui::MenuItem("Level Stream")) e.Add<LevelStreamComponent>();
            if (!e.Has<ReverbZoneComponent>() && ImGui::MenuItem("Reverb Zone")) e.Add<ReverbZoneComponent>();
            if (!e.Has<FractureComponent>() && ImGui::MenuItem("Fracture")) e.Add<FractureComponent>();
            if (!e.Has<MotionMatchingComponent>() && ImGui::MenuItem("Motion Matching")) {
                e.Add<MotionMatchingComponent>();
                if (!e.Has<AnimatorComponent>()) e.Add<AnimatorComponent>();
            }
            if (!e.Has<PerceptionComponent>() && ImGui::MenuItem("Perception")) e.Add<PerceptionComponent>();
            if (!e.Has<LipSyncComponent>() && ImGui::MenuItem("Lip Sync")) e.Add<LipSyncComponent>();
            if (!e.Has<WaterComponent>() && ImGui::MenuItem("Water")) e.Add<WaterComponent>();
            if (!e.Has<SplineComponent>() && ImGui::MenuItem("Spline")) e.Add<SplineComponent>();
            if (!e.Has<RoadComponent>() && ImGui::MenuItem("Road")) {
                e.Add<RoadComponent>();
                if (!e.Has<SplineComponent>()) e.Add<SplineComponent>();
                if (!e.Has<MeshRendererComponent>())
                    e.Add<MeshRendererComponent>().Materials = { MaterialSlot{ "Materials/road.mat", m_Resources->LoadMaterial("Materials/road.mat") } };
            }
            if (!e.Has<NavLinkComponent>() && ImGui::MenuItem("Nav Link")) e.Add<NavLinkComponent>();
            if (!e.Has<MapMarkerComponent>() && ImGui::MenuItem("Map Marker")) e.Add<MapMarkerComponent>();
            if (!e.Has<NetworkComponent>() && ImGui::MenuItem("Network")) e.Add<NetworkComponent>();
            if (!e.Has<ClothComponent>() && ImGui::MenuItem("Cloth")) {
                e.Add<ClothComponent>();
                if (!e.Has<MeshRendererComponent>()) e.Add<MeshRendererComponent>().DoubleSided = true;
            }
            if (!e.Has<DecalComponent>() && ImGui::MenuItem("Decal")) e.Add<DecalComponent>();
            if (!e.Has<JointComponent>() && ImGui::MenuItem("Joint")) e.Add<JointComponent>();
            if (!e.Has<VehicleComponent>() && ImGui::MenuItem("Vehicle")) e.Add<VehicleComponent>();
            {
                const auto* mr = e.Has<MeshRendererComponent>() ? &e.Get<MeshRendererComponent>() : nullptr;
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (!e.Has<RagdollComponent>() && model && model->IsSkinned() && ImGui::MenuItem("Ragdoll")) {
                    RagdollComponent rc;
                    FitRagdoll(*model, mr->LocalOffset, rc);
                    if (!e.Has<AnimatorComponent>()) e.Add<AnimatorComponent>();
                    e.Add<RagdollComponent>(rc);
                }
            }
            if (!e.Has<NpcComponent>() && ImGui::MenuItem("NPC")) {
                auto db = m_Resources->LoadDatabase();
                e.Add<NpcComponent>().Id = db->Npcs.empty() ? std::string() : db->Npcs.front().Id;
            }
            if (!e.Has<PickupComponent>() && ImGui::MenuItem("Item Pickup")) {
                auto db = m_Resources->LoadDatabase();
                e.Add<PickupComponent>().Item = db->Items.empty() ? std::string() : db->Items.front().Id;
            }
            if (!e.Has<TerrainComponent>() && ImGui::MenuItem("Terrain")) {
                auto& t = e.Add<TerrainComponent>();
                t.Data = std::make_shared<TerrainData>(129);
                t.DataPath = TerrainEditor::NewDataPath(m_Scene, Projects::Current().AssetDir(), m_SceneFile);
            }
            if (!e.Has<AnimatorComponent>() && ImGui::MenuItem("Animator")) {
                auto& an = e.Add<AnimatorComponent>();
                const auto* mr = e.Has<MeshRendererComponent>() ? &e.Get<MeshRendererComponent>() : nullptr;
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (model && !model->AnimationNames().empty()) an.Clip = model->AnimationNames().front();
            }
            if (!e.Has<ColliderComponent>() && ImGui::MenuItem("Collider (part of the parent's body)")) {
                auto& c = e.Add<ColliderComponent>();
                if (e.Has<MeshRendererComponent>()) FitCollider(e.Get<MeshRendererComponent>(), c.Shape, c.Size, c.Center);
            }
            if (!e.Has<ScriptComponent>() && ImGui::MenuItem("Script")) e.Add<ScriptComponent>().Path = "Scripts/mover.lua";
            if (!e.Has<CameraComponent>() && ImGui::MenuItem("Camera")) e.Add<CameraComponent>();
            if (!e.Has<AudioSourceComponent>() && ImGui::MenuItem("Audio Source")) {
                auto files = ListSoundFiles();
                e.Add<AudioSourceComponent>().Clip = files.empty() ? "" : files.front();
            }
            ImGui::EndPopup();
        }

        ImGui::SameLine();
        if (ImGui::Button("Delete Entity")) deleteRequested = true;

        endInspector();

        if (!multiBefore.is_null() && !deleteRequested && m_Scene.Registry().valid(e.GetHandle())) {
            const nlohmann::json after = InspectorValues(e);
            if (after != multiBefore) {
                const nlohmann::json delta = JsonDelta(multiBefore, after);
                int changed = 0;
                for (entt::entity h : m_Selection)
                    if (h != e.GetHandle() && m_Scene.Registry().valid(h) && ApplyInspectorDelta(Entity(h, &m_Scene), delta)) changed++;
                if (changed) m_MixedAge = 0;
            }
        }

        // Delete after the UI is built so we never destroy something mid-draw
        if (deleteRequested) {
            m_Scene.DestroyEntity(e);
            m_Selected = entt::null;
        }
    }

    // ------------------------------------------------------------ helpers
    // True only on the frame the key goes from up to down
    static bool EdgePressed(int key, bool& wasDown) {
        bool down = Engine::Input::IsKeyDown(key);
        bool pressed = down && !wasDown;
        wasDown = down;
        return pressed;
    }

    // World-space box of an entity (its mesh box transformed by its matrices)
    void GetWorldBounds(entt::entity handle, glm::vec3& mn, glm::vec3& mx) {
        using namespace Engine;
        Entity e(handle, &m_Scene);
        auto& t = e.Get<TransformComponent>();

        if (e.Has<MeshRendererComponent>() && e.Get<MeshRendererComponent>().Geometry) {
            auto& mr = e.Get<MeshRendererComponent>();
            glm::vec3 lo, hi;
            mr.Geometry->GetLocalBounds(lo, hi);
            glm::mat4 m = m_Scene.GetWorldMatrix(handle) * mr.LocalOffset;

            mn = glm::vec3(FLT_MAX);
            mx = glm::vec3(-FLT_MAX);
            for (int i = 0; i < 8; i++) {
                glm::vec3 corner((i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z);
                glm::vec3 w = glm::vec3(m * glm::vec4(corner, 1.0f));
                mn = glm::min(mn, w);
                mx = glm::max(mx, w);
            }
        }
        else if (e.Has<TerrainComponent>() && e.Get<TerrainComponent>().Data) {
            const auto& tc = e.Get<TerrainComponent>();
            const glm::vec3 lo(-0.5f * tc.Size.x, tc.Data->MinHeight(), -0.5f * tc.Size.y);
            const glm::vec3 hi(0.5f * tc.Size.x, tc.Data->MaxHeight(), 0.5f * tc.Size.y);
            const glm::mat4 m = m_Scene.GetWorldMatrix(handle);
            mn = glm::vec3(FLT_MAX);
            mx = glm::vec3(-FLT_MAX);
            for (int i = 0; i < 8; i++) {
                const glm::vec3 w = glm::vec3(m * glm::vec4((i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z, 1.0f));
                mn = glm::min(mn, w);
                mx = glm::max(mx, w);
            }
        }
        else {
            const glm::vec3 p(m_Scene.GetWorldMatrix(handle)[3]);   // lights, empties
            mn = p - glm::vec3(0.5f);
            mx = p + glm::vec3(0.5f);
        }
    }

    void FrameSelected() {
        using namespace Engine;
        glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
        auto& reg = m_Scene.Registry();

        SyncSelection();
        if (!m_Selection.empty()) {             // the box around everything selected
            for (entt::entity e : m_Selection) {
                glm::vec3 a, b;
                GetWorldBounds(e, a, b);
                mn = glm::min(mn, a);
                mx = glm::max(mx, b);
            }
        }
        else {
            bool any = false;
            for (auto h : reg.view<TagComponent>()) {
                glm::vec3 a, b;
                GetWorldBounds(h, a, b);
                mn = glm::min(mn, a);
                mx = glm::max(mx, b);
                any = true;
            }
            if (!any) return;
        }

        glm::vec3 center = (mn + mx) * 0.5f;
        float radius = std::max(glm::length(mx - mn) * 0.5f, 0.1f);
        m_Camera->Focus(center, radius);
    }

    float Rand(float lo, float hi) {
        return std::uniform_real_distribution<float>(lo, hi)(m_Rng);
    }

    void SpawnCube() {
        using namespace Engine;
        auto e = m_Scene.CreateEntity("Spawned Cube");
        auto& t = e.Get<TransformComponent>();
        t.Position = m_Camera->Position + m_Camera->GetFront() * 3.0f;
        t.Scale = glm::vec3(0.5f);

        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = m_Cube;
        mr.Overrides.Color = glm::vec3(Rand(0.3f, 1.0f), Rand(0.3f, 1.0f), Rand(0.3f, 1.0f));   // a quick test cube: a colour override

        e.Add<SpinComponent>().Speed = glm::vec3(Rand(-2.0f, 2.0f), Rand(0.5f, 2.0f), Rand(-2.0f, 2.0f));

        m_Spawned.push_back(e);
        m_Selected = e.GetHandle();
    }

    void DeleteLastSpawned() {
        // Skip any that were already deleted from the inspector
        while (!m_Spawned.empty() && !m_Spawned.back().IsValid()) m_Spawned.pop_back();
        if (m_Spawned.empty()) return;
        if (m_Spawned.back().GetHandle() == m_Selected) m_Selected = entt::null;
        m_Scene.DestroyEntity(m_Spawned.back());
        m_Spawned.pop_back();
    }

    float AspectRatio() {
        auto& w = GetWindow();
        return w.GetHeight() ? (float)w.GetWidth() / (float)w.GetHeight() : 1.0f;
    }

    // Declaration order matters: the scene and resources must outlive the session that uses them
    Engine::Scene m_Scene;
    std::unique_ptr<Engine::ResourceLibrary> m_Resources;   // named meshes/textures for files and scripts
    std::unique_ptr<Engine::SceneRenderer> m_Renderer;      // the whole frame pipeline
    std::unique_ptr<Engine::GameSession> m_Session;         // physics, scripts, audio, prefabs (Play mode)
    std::unique_ptr<Engine::Camera> m_Camera;          // the editor camera (Maya-style navigation)
    std::unique_ptr<Engine::Camera> m_GameCamera;      // follows the scene's primary CameraComponent
    // The Game view (DrawGamePanel): its own renderer through m_GameCamera, drawn first each frame while it shows
    std::unique_ptr<Engine::SceneRenderer> m_GameRenderer;
    bool m_GameView = true;               // Window > Game View
    bool m_GameVisible = false;           // drawn last frame (a tab in front, not collapsed)
    bool m_SceneVisible = true;           // the Scene view likewise
    bool m_GameRendered = false;          // it has a picture
    bool m_GameHasCamera = false;         // the scene has a camera to look through this frame
    bool m_GameHovered = false, m_GameFocused = false;   // the game's mouse / keyboard (while playing)
    ImVec2 m_GameSize{ 0.0f, 0.0f }, m_GameOrigin{ 0.0f, 0.0f };   // the picture's place on screen
    int m_GameAspect = 0;                 // 0 free, 1 16:9, 2 16:10, 3 4:3, 4 21:9, 5 9:16
    bool m_ShowGameStats = false;
    bool m_FocusGameOnPlay = true;        // Play brings the Game view to the front (MDB_GAME_CAMERA=0: not)
    int m_FocusGameTab = 0, m_FocusSceneTab = 0;   // bring that view's tab to the front (frames left to keep asking)
    bool m_GameAutoFocused = false;       // Play brought the Game view forward: Stop brings the Scene view back
    bool m_SeqCameraShown = false;        // a Sequencer camera preview was on last frame
    std::string m_GameViewHook;           // MDB_GAME_VIEW=split|float
    int m_GameViewHookFrames = 0;
    int m_GameMaximizeAt = 0;             // frames until MDB_GAME_VIEW=float-max maximizes the torn-off Game view
    int m_GameRestoreAt = 0;              // frames until MDB_GAME_VIEW=float-restore puts it back
    uint32_t m_CameraCuts = 0;                         // Scene::CameraCuts seen
    Engine::UIFonts m_GameFonts;                       // large fonts for script UI (null: the default font)
    float m_LoadAlpha = 0.0f, m_LoadProgress = 0.0f;   // the loading screen while playing (project.json "loadingScreen")
    std::shared_ptr<Engine::Mesh> m_Cube;              // shortcuts into m_Resources
    std::shared_ptr<Engine::Mesh> m_Sphere;
    std::shared_ptr<Engine::Texture2D> m_Checker;
    std::shared_ptr<Engine::Mesh>  m_Plane;
    std::shared_ptr<Engine::Model> m_ModelResource;
    std::vector<Engine::Entity> m_Spawned;
    entt::entity m_Selected = entt::null;              // the active entity (Inspector, gizmo pivot)
    std::vector<entt::entity> m_Selection;             // every selected entity, m_Selected last (see SyncSelection)
    std::mt19937 m_Rng{ std::random_device{}() };
    std::string m_SceneFile = "scene.json";      // in Assets/Scenes
    std::string m_PreviousCrash;                 // a crash / hang report the last run left ("" = none)
    bool m_OpenCrashNotice = false;
    int m_SimulateColorVision = 0;               // Viewport > Debug > Color Vision (0 = normal)
    std::string m_AccessibilityFile;             // %APPDATA%/MDB Engine/accessibility.json: Play > Accessibility
    std::string m_HistoryFor;                    // the scene file the undo history belongs to ("" = none: built, new)
    bool m_StageStudioLight = true;              // prefab mode: Scene::StudioLight on (the prefab bar's checkbox)
    int m_FocusAssetsLater = 0;                  // MDB_ASSETS_FOLDER: bring the Assets tab to the front a few frames in
    int m_FloatSequencer = 0;                    // MDB_SEQUENCE_FLOAT: frames left holding the Sequencer as a big floating window
    std::string m_PendingSceneLoad;              // queued Load: applied at the start of OnUpdate
    char m_SaveAsName[64] = {};

    enum class PlayState { Edit, Play, Paused };
    enum class PlayCmd { None, Play, Stop, Pause, Step, Restart };

    PlayState m_PlayState = PlayState::Edit;
    PlayCmd   m_PlayCmd = PlayCmd::None;     // set by the UI, applied at the start of the next frame
    Engine::SceneSnapshot m_Snapshot;
    Engine::SceneSettings m_PlaySettings;    // the render settings when Play started
    Engine::SkySettings m_PlaySky;           // the sky when Play started
    Engine::Scene::CameraEffectSettings m_PlayCameraFx;   // the camera effects when Play started
    std::vector<Engine::Scene::PostShader> m_PlayPostShaders;   // the post shaders when Play started
    Engine::AudioMix m_PlayMix;              // the mix when Play started: Stop puts it back (scripts may change it)
    Engine::AudioMix m_SavedMix;             // what audio.json holds: saved on quit if the editor mix differs
    int  m_SnapshotSelected = -1;
    bool m_StepFrame = false;
    bool m_PDown = false, m_EscDown = false;

    char m_PrefabName[64] = {};
    std::string m_PrefabStatus;
    float m_PrefabStatusUntil = 0.0f;
    bool  m_ReloadScripts = false;   // queued: applied at the start of the next OnUpdate
    float m_RunTime = 0.0f;
    float m_QuitAfter = 0.0f;        // MDB_QUIT_AFTER test hook (0 = never)
    float m_Gravity = 9.81f;
    bool  m_ShowColliders = false;        // Viewport > View > Colliders (off by default)
    std::unordered_map<const Engine::Renderable*, CollisionWire> m_CollisionWires;
    std::vector<glm::vec3> m_WireScratch;
    bool  m_ShowNavGrid = true;      // the navigation grid, once a script baked it (Play)
    bool  m_ShowNavMesh = true;      // the navigation mesh, once baked (Play)
    uint32_t m_NavMeshDrawn = ~0u;   // NavMesh::BakeCount of the copy below
    std::vector<glm::vec3> m_NavMeshTris, m_NavMeshEdges;
    // Viewport shading (keys 1-4) and the selection outline; looking through the game camera always renders
    using ViewMode = Engine::SceneRenderer::ViewMode;
    ViewMode m_ViewMode = ViewMode::Rendered;
    bool  m_WireXRay = false;        // wireframe: show the edges behind surfaces too
    bool  m_ShowOutline = true;
    std::string m_PendingSelect;     // MDB_SELECT test hook
    std::string m_PendingHide;       // MDB_HIDE test hook
    bool m_EditorGameCulling = true; // Viewport > Camera > Cull Like the Game Camera
    int m_GenLodLevels = 3;          // Inspector > Levels of detail > Generate levels
    int m_MapPixels = 1024;          // Scene Settings > Minimap
    std::shared_ptr<Engine::Texture2D> m_MapPreview;   // the baked map, shown there
    std::string m_MapPreviewKey;
    std::string m_MapStatus;
    float m_GenLodRatio = 0.5f;
    bool  m_Num1Down = false, m_Num2Down = false, m_Num3Down = false, m_Num4Down = false;

    // Editor shell (menu bar, toolbar, panels)
    bool  m_ShowHierarchy = true, m_ShowInspector = true, m_ShowSceneSettings = true, m_ShowConsole = true;
    bool  m_ShowStatsOverlay = true, m_ShowFrustums = true, m_ShowControls = false;
    bool  m_ShowShadowAtlas = false;          // Viewport > Debug > Shadow Atlas
    bool  m_ShowGrid = true;              // Viewport > View > Grid: the ground grid (SceneRenderer::ShowGrid)
    bool  m_EditCameraFx = false;         // Viewport > View > Camera Effects: depth of field / motion blur in the editor view
    float m_GameRenderScale = [] { const char* v = std::getenv("MDB_RENDER_SCALE"); return v ? std::clamp((float)std::atof(v), 0.5f, 1.0f) : 1.0f; }();
    bool  m_GameDynamicRes = std::getenv("MDB_DYNAMIC_RESOLUTION") != nullptr;
    int   m_GameTargetFps = [] { const char* v = std::getenv("MDB_DYNAMIC_RESOLUTION"); return v ? std::clamp(std::atoi(v), 10, 500) : 60; }();
    bool  m_ShowAxisGizmo = true;         // Viewport > View > Axis Gizmo: the world axes in the lower left corner
    bool  m_ShowLightGizmos = true;       // Viewport > View > Light Gizmos: sun arrows and point-light bulbs
    bool  m_ShowGrassBlockers = true;     // Viewport > View > Grass Blockers: their outlines
    AssetBrowser m_Assets{ Projects::Current().AssetDir() };   // the Assets panel
    ModelPreview m_Preview{ Projects::EngineDir(), Projects::Current().AssetDir() };   // Inspector: the model file selected in Assets
    AssetThumbnails m_Thumbs{ Projects::EngineDir(), Projects::Current().AssetDir(), Projects::Current().Root + "Library/Thumbnails/" };
    std::string m_PreviewSource;          // the Assets selection the preview last followed
    bool  m_ShowAssets = true;
    DialogueEditor m_Dialogue{ Projects::Current().AssetDir() };   // the Dialogue Editor window (Window menu, or a dialogue in Assets)
    TerrainEditor m_TerrainEditor;        // the terrain brushes (Inspector > Terrain, used in the Viewport)
    AnimGraphEditor m_AnimGraph{ Projects::Current().AssetDir() };   // the AnimGraph Editor window (Window menu, or a graph in Assets)
    bool  m_ShowAnimGraph = false;
    BehaviorTreeEditor m_BehaviorTree{ Projects::Current().AssetDir() };   // the Behavior Tree Editor (Window menu, or a tree in Assets)
    bool  m_ShowBehaviorTree = false;
    DatabaseEditor m_Database{ Projects::Current().AssetDir() };   // the Database window (items, NPCs, stats)
    QuestEditor m_Quests{ Projects::Current().AssetDir() };        // the Quests window (Data/quests.json)
    bool  m_ShowQuests = false;
    bool  m_AskQuestsQuit = false, m_QuestsDiscarded = false;
    bool  m_ShowDatabase = false;
    bool  m_AskDbQuit = false, m_DbDiscarded = false;
    StringTableEditor m_Strings{ Projects::Current().AssetDir() };   // the String Tables window (Assets/Localization)
    bool  m_ShowStrings = false, m_AskStringsQuit = false, m_StringsDiscarded = false;
    ProfilerWindow m_Profiler;                          // Window > Profiler: the PROFILE_SCOPE timings live
    ScriptDebuggerWindow m_DebuggerWin;                 // Window > Script Debugger: breakpoints, the paused script
    bool  m_ShowDebugger = false, m_FocusDebugger = false;
    Engine::DebugBreak* m_Break = nullptr;              // the pause the editor is waiting in (RunDebugBreak), else null
    bool  m_DebugWarnedNested = false;
    bool  m_ShowProfiler = false;
    ReplayWindow m_Replays;                             // Window > Replays: record and watch play (Runtime/Replay.h)
    bool  m_ShowReplays = false;
    NetworkWindow m_Network;                            // Window > Network: host / join while playing (Network/NetSession.h)
    bool  m_ShowNetwork = false;
    UIEditor m_UIEditor{ Projects::Current().AssetDir() };   // the UI Editor (layouts in Assets/UI for ui.show)
    MaterialEditor m_MaterialEditor{ Projects::EngineDir(), Projects::Current().AssetDir() };   // .mat files
    ShaderGraphEditor m_ShaderGraph{ Projects::EngineDir(), Projects::Current().AssetDir() };    // .shadergraph files
    VisualScriptEditor m_VisualScript{ Projects::Current().AssetDir(), Projects::EngineDir() };  // .scriptgraph files
    bool  m_ShowVisualScript = false;
    bool  m_AskVisualScriptQuit = false, m_VisualScriptDiscarded = false;
    bool  m_ShowUIEditor = false;
    bool  m_ShowSequencer = false;
    float m_SeqPreviewHook = -1.0f;                  // MDB_SEQUENCE_PREVIEW
    bool  m_AskSeqQuit = false, m_SeqDiscarded = false;
    SequenceEditor m_Sequencer{ Projects::Current().AssetDir() };   // the Sequencer (cinematics in Assets/Sequences)
    bool  m_ShowMaterialEditor = false;
    bool  m_ShowShaderGraph = false;
    bool  m_AskGraphEditorQuit = false, m_GraphEditorDiscarded = false;
    bool  m_AskMaterialQuit = false, m_MaterialDiscarded = false;
    bool  m_AskScriptQuit = false, m_ScriptDiscarded = false;
    float m_MaterialCheck = 0.0f;              // seconds since material files were last checked for changes
    bool  m_AskUIQuit = false, m_UIDiscarded = false;
    std::shared_ptr<const Engine::GameDatabase> m_LastDb;   // the database before the last edit (to see what changed)
    bool  m_AskGraphQuit = false, m_GraphDiscarded = false;           // quitting with an unsaved graph
    bool  m_ShowDialogue = false;
    bool  m_AskDialogueQuit = false, m_DialogueDiscarded = false;   // quitting with an unsaved dialogue
    struct AssetDrop { std::string Path; entt::entity Target = entt::null; bool Pending = false; };
    AssetDrop m_AssetDrop;                           // an asset dropped on the Hierarchy, applied after the tree
    bool  m_OpenSaveAs = false, m_OpenAbout = false, m_ResetLayout = false, m_FocusInspector = false;
    bool  m_PendingNewScene = false, m_ToggleFullscreen = false, m_F11Down = false;
    char  m_HierarchyFilter[64] = {};
    ImFont* m_MonoFont = nullptr;                    // Console and the stats overlay
    // The stats overlay, held steady: its text is refreshed 4 times a second, a row stays 3 s after its stat goes
    // away, and the box widens at once but narrows only after it has been too wide for 3 s
    struct StatsRow { std::string Text; double Seen = -1.0; };
    std::vector<std::pair<std::string, StatsRow>> m_StatsRows;   // key, row (in the order rows were first seen)
    std::vector<std::string> m_StatsShown;
    double m_StatsNext = 0.0, m_StatsNarrowSince = -1.0;
    float m_StatsWidth = 0.0f;
    int m_StatsFrames = 0;
    double m_StatsFrameStart = 0.0;
    std::vector<Engine::LogEntry> m_ConsoleLines;    // a copy, refreshed when new lines arrive
    uint64_t m_ConsoleSeen = ~0ull;
    bool  m_ConsoleInfo = true, m_ConsoleWarn = true, m_ConsoleError = true, m_ConsoleAutoScroll = true;
    char  m_ConsoleFilter[64] = {};
    bool  m_TDown = false;

    EditorHistory m_History;              // undo / redo (Edit mode only)
    bool m_MaybeChanged = false;          // an interaction happened: compare the scene once it is over
    bool m_GizmoBusy = false;             // the gizmo is being dragged
    bool m_ZDown = false, m_YDown = false, m_DDown = false, m_SDown = false;
    bool m_HDown = false;
    std::string m_Title;
    enum class ConfirmAction { None, Quit, Load, New };
    ConfirmAction m_Confirm = ConfirmAction::None;   // the "unsaved changes" dialog is open for this
    std::string m_ConfirmFile;            // the scene to load after the dialog
    bool m_QuitConfirmed = false;
    std::string m_SwitchProject;                 // File > Open Project: restart with --project <this> when quitting
    std::string m_RendererChoice;                // Window > Renderer: the saved choice (editor.json), "" until the menu opens
    GameBuilder m_Builder;                       // File > Build Game
    GameBuilder::Target m_BuildTarget = GameBuilder::Target::Windows;
    std::string m_BuildProfile;          // project.json profile to build ("" = none)
    bool m_ShowBuildGame = false, m_BuildExcludeLoaded = false, m_BuildIncludeLoaded = false;
    std::optional<GameBuilder::Check> m_BuildCheck;   // the last check before building (its modal shows it)
    bool m_AskBuild = false, m_BuildCheckOnly = false, m_RecheckBuild = false;
    std::string m_BuildInclude;                       // "Always include", as typed
    std::string m_BuildOutput, m_BuildExclude;
    size_t m_BuildLogLines = 0;

    ImGuizmo::OPERATION m_GizmoOp = ImGuizmo::TRANSLATE;

    ImVec2 m_ViewportSize{ 0.0f, 0.0f };
    ImVec2 m_ViewportOrigin{ 0.0f, 0.0f };            // the viewport image's top left on screen
    bool m_ViewportHovered = false;
    bool m_ViewportFocused = false;      // the Viewport window has ImGui's focus (typing goes to the game's text fields)
    Engine::UITextureCache m_UITextures{ Projects::Current().AssetDir() };   // images for ui.image                  
    bool m_LayoutChecked = false;      
    bool m_GizmoLocal = false;
    bool m_Snap = false;
    bool m_WDown = false, m_EDown = false, m_RDown = false;
    bool m_ADown = false;
    bool m_SelectTool = false;
    bool m_QDown = false, m_NDown = false, m_DelDown = false;

    bool m_F5Down = false, m_FDown = false, m_GDown = false, m_F1Down = false, m_TabDown = false;
    bool m_MouseLook = false, m_FirstMouse = true, m_ShowUI = true;
    float m_LastX = 0, m_LastY = 0;

    enum class NavMode { None, Orbit, Pan, Dolly };
    NavMode m_NavMode = NavMode::None;
    float m_NavDx = 0.0f, m_NavDy = 0.0f, m_NavWheel = 0.0f;
};

std::unique_ptr<Engine::Application> Engine::CreateApplication() {
    return std::make_unique<EditorApp>();
}
