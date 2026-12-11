#pragma once
#include "Renderer/PostProcess.h"
#include "Renderer/Shadowmap.h"
#include "Renderer/VolumetricFog.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class Scene;
    class Camera;
    class Renderable;
    class Shader;
    class Framebuffer;
    class Environment;
    class SSAO;
    class Bloom;
    struct SceneSettings;

    // The whole frame: shadow passes -> HDR scene (+ entity IDs for picking) -> skybox -> SSAO ->
    // bloom -> exposure / tone map / gamma -> FXAA. The result is an 8-bit texture (GetOutput) for
    // the app to show: the editor puts it in its Viewport panel, the game draws it full screen.
    // Owns every shader, render target and the environment (IBL). Needs a GL context.
    class SceneRenderer {
    public:
        // Light probe volumes bake again by themselves when the level changes (the editor sets it in Edit mode)
        bool LightVolumeAutoRebake = false;
        // A second view of a scene another renderer draws this frame (the editor's Scene view beside its Game view): it draws
        // through its own camera but moves nothing on: no wind time, no GPU particle simulation, no probe or light volume
        // bakes, no impostor or lightmap bake steps, the main view's levels of detail (Scene::SecondaryView), no GPU scene,
        // and its draw counts are not kept (RenderStats). Set it on whichever renders second; the first one renders as usual.
        bool Secondary = false;
        // Share the main renderer's GPU particles, reflection probes and light probe volumes (so a second view of the same
        // scene shows the same particles and baked light without simulating or baking them twice). Call once, early.
        void ShareWorldFrom(SceneRenderer& owner);
        // engineDir: the engine's files (Shaders/); assetDir: the project's Assets (Environments/). Both end in '/'.
        SceneRenderer(const std::string& engineDir, const std::string& assetDir, uint32_t width = 1280, uint32_t height = 720);
        ~SceneRenderer();
        SceneRenderer(const SceneRenderer&) = delete;
        SceneRenderer& operator=(const SceneRenderer&) = delete;

        // Render at width x height (resizes the targets when the size changes). Call outside the
        // ImGui frame: it also bakes a requested environment first.
        void Render(Scene& scene, const Camera& camera, uint32_t width, uint32_t height);

        uint32_t GetOutput() const;               // final image (GL texture), bottom-up
        uint32_t GetWidth() const;
        uint32_t GetHeight() const;
        Framebuffer& GetFramebuffer();            // HDR color + entity ID + depth (for picking)

        void ReloadShaders();

        // Environment: "" = procedural sky, otherwise a .hdr file name in Assets/Environments.
        // The bake happens at the start of the next Render.
        void RequestEnvironment(const std::string& hdrFile);
        std::string CurrentEnvironment() const;   // the requested one if a bake is pending
        std::vector<std::string> ListEnvironments() const;
        Environment& GetEnvironment();
        // How geometry is named in files ("cube", "model:Models/x.glb"): lightmap bakes need it (Scene::LightmapBake)
        void SetGeometryNamer(std::function<std::string(const std::shared_ptr<Renderable>&)> namer);

        // Copy the rendering parts of a level's settings in or out (environment, sky, post, AO,
        // bloom, shadows). Gravity and the editor camera are left alone.
        void ApplySettings(const SceneSettings& s);
        void GatherSettings(SceneSettings& s) const;

        // How the scene is shaded (an editor view setting, not saved; the game always renders).
        //   Wireframe  every triangle's edges, no lighting (XRay: also the edges behind surfaces)
        //   Solid      object colours under a simple light that follows the camera, no textures
        //   Textured   the same with albedo textures
        //   Rendered   the full pipeline: lights, shadows, environment, fog, post-processing
        // The first three skip shadows, the sky, volumetric fog, fog of war, bloom and colour grading.
        enum class ViewMode { Wireframe, Solid, Textured, Rendered };
        ViewMode Mode = ViewMode::Rendered;
        bool XRay = false;

        // Selection outline: entity handles (entt integral) whose Mesh Renderers get an outline over the final
        // image, bright where visible and dimmer where hidden. The editor sets it each frame; empty = none.
        std::vector<uint32_t> Highlight;
        glm::vec3 OutlineColor{ 1.0f, 0.55f, 0.1f };   // sRGB
        float OutlineWidth = 2.0f;                      // pixels

        bool ShowMotionVectors = false;                 // debug view of the TAA motion vectors (not saved)
        // Depth of field and motion blur (Scene::CameraFx). The game leaves it on; the editor turns it on while looking
        // through the game camera, or in its own view with Viewport > View > Camera Effects.
        bool CameraEffectsOn = true;
        // Accessibility (the player's settings, set by the app each frame). ReduceMotion: no motion blur, chromatic
        // aberration or film grain. ColorVision 1..3 (protanopia, deuteranopia, tritanopia): the tone map corrects the
        // picture for it, or with ColorVisionSimulate shows what that eye sees (the editor's preview).
        bool ReduceMotion = false;
        int ColorVision = 0;
        float ColorVisionStrength = 1.0f;
        bool ColorVisionSimulate = false;
        // Editor ground grid on y = 0 (1 / 10 / 100 m lines, red X and blue Z axes), over the final image and hidden
        // behind the scene. The editor sets it; the game never does.
        bool ShowGrid = false;
        // Draw the opaque scene and grass depth-only first, so lighting runs once per pixel (heavy foliage overdraw).
        // On by default; a debug switch (not saved).
        bool DepthPrepass = true;
        // Forget the TAA history (the next frame starts fresh). Call on a camera cut: a level change or a teleport,
        // so the old view doesn't bleed into the new one for a few frames.
        void ResetTemporalHistory();

        // ---- Render scale and dynamic resolution (Rendered view only). The scene passes run at RenderScale x the output
        // size (0.5 .. 1 a side) and one upscale step brings the picture to the output size before bloom and the tone map:
        // with TAA a temporal one (the jittered low-resolution frames gathered into an output-size history: more jitter
        // phases, each output pixel taking the samples that fall near it), else a spatial one (Lanczos 2 with clamping).
        // UpscaleSharpen: sharpening added while scaled (the finished picture). Dynamic: the scale follows the GPU time
        // of a frame (GL timer queries; the web: the time between frames) towards TargetMs, in steps of 0.05 at most twice
        // a second, between MinScale and MaxScale. Scripts can override both (Scene::ResolutionOverride).
        struct DynamicResolution {
            bool  Enabled = false;
            float TargetMs = 16.0f;
            float MinScale = 0.6f;   // below about 0.6 fine detail that moves (grass in wind) looks blocky
            float MaxScale = 1.0f;
        };
        float RenderScale = 1.0f;
        DynamicResolution Dynamic;
        float UpscaleSharpen = 0.3f;
        float CurrentRenderScale() const;      // what the last frame used
        float GpuFrameMs() const;              // the latest measured GPU time of Render (0 until known)
        uint32_t GetRenderWidth() const;       // the scene passes' size (GetWidth / GetHeight = the output's)
        uint32_t GetRenderHeight() const;

        PostSettings Post;
        bool ShowFog = true;                // draw fog of war when a script turned it on (the editor can hide it)
        VolumetricFogSettings VolFog;          // volumetric fog (part of the level settings)
        ShadowSettings& Shadows();
        // The shadow atlas as it stands (Viewport > Debug > Shadow Atlas): its lights' squares, its size, and a texture
        // to look at (0 until the atlas is first used)
        const ShadowContext& ShadowState() const;
        uint32_t ShadowAtlasView() const;
        SSAO& GetSSAO();
        Bloom& GetBloom();

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

} // namespace Engine
