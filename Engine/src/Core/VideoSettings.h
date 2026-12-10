#pragma once
#include <string>

namespace Engine {

    // The player's video preferences: the Game app applies them (window, renderer) and scripts read and change them
    // through video.* (Scripting/ScriptEngine.h). Quality switches only turn OFF what a level has on: a level
    // without volumetric fog stays without it when the switch is on. Brightness multiplies the level's exposure.
    struct VideoSettings {
        bool  Fullscreen = false;
        bool  VSync = true;
        bool  Shadows = true;
        bool  AmbientOcclusion = true;
        bool  Bloom = true;
        bool  VolumetricFog = true;
        int   AntiAliasing = 2;          // 0 off, 1 FXAA, 2 TAA
        float Brightness = 1.0f;         // 0.5 .. 2
        float RenderScale = 1.0f;        // 0.5 .. 1: the scene drawn smaller, upscaled (SceneRenderer::RenderScale)
        bool  DynamicResolution = false; // the scale follows the GPU time towards TargetFps (from 0.5 to RenderScale)
        int   TargetFps = 60;            // 30 .. 240
        std::string Renderer = "opengl"; // "opengl" or "vulkan": the graphics API, used from the next start (RHI/Gfx.h)

        bool operator==(const VideoSettings& o) const = default;
    };

    // A settings file's "video" key (Core/SettingsFile.h):
    // { "fullscreen", "vsync", "shadows", "ambientOcclusion", "bloom", "volumetricFog", "antiAliasing": "taa", "brightness",
    //   "renderScale", "dynamicResolution", "targetFps", "renderer": "opengl" | "vulkan" }
    // Load keeps the defaults for whatever is missing, and is false if there is no such section (video unchanged).
    bool LoadVideoSettings(const std::string& file, VideoSettings& video);
    bool SaveVideoSettings(const std::string& file, const VideoSettings& video);

    const char* AntiAliasingName(int mode);              // "off" "fxaa" "taa"
    int AntiAliasingFromName(const std::string& name);   // -1 if unknown
    bool RendererKnown(const std::string& name);         // "opengl" or "vulkan"

} // namespace Engine
