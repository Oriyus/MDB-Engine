#include "Renderer/MapBake.h"
#include "Renderer/SceneRenderer.h"
#include "Renderer/Camera.h"
#include "Renderer/Framebuffer.h"
#include "Renderer/Shadowmap.h"
#include "Renderer/Thumbnail.h"
#include "Scene/Scene.h"
#include "Core/Log.h"
#include "RHI/Gfx.h"
#include <glad/glad.h>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace Engine {

    std::string BakeLevelMap(SceneRenderer& r, Scene& scene, const std::string& file, const glm::vec2& center,
                             float size, int pixels) {
        if (size <= 0.0f) return "the map needs a size";
        pixels = std::clamp(pixels, 64, 4096);
        const auto start = std::chrono::steady_clock::now();

        glm::vec3 lo, hi;
        if (!scene.LevelBounds(lo, hi)) { lo = glm::vec3(0.0f); hi = glm::vec3(0.0f); }
        const float fov = 2.0f;
        const float H = size * 0.5f / std::tan(glm::radians(fov * 0.5f));   // above the lowest ground: the square fits there
        Camera cam;
        cam.SetAspect(1.0f);
        cam.SetLens(fov, std::max(H - (hi.y - lo.y) - 20.0f, 1.0f), H + 50.0f);
        cam.SetPose(glm::vec3(center.x, lo.y + H, center.y), glm::angleAxis(glm::radians(-90.0f), glm::vec3(1, 0, 0)));   // -Z down, +Y north

        // What the picture must not have, put back afterwards
        const PostSettings post = r.Post;
        const VolumetricFogSettings fog = r.VolFog;
        const ShadowSettings shadows = r.Shadows();
        const std::vector<uint32_t> highlight = r.Highlight;
        const bool grid = r.ShowGrid, fogOfWar = r.ShowFog;
        const auto mode = r.Mode;
        const SkySettings sky = scene.Sky;
        const Scene::CameraEffectSettings camFx = scene.CameraFx;
        const bool camFxOn = r.CameraEffectsOn;
        const float renderScale = r.RenderScale;
        const SceneRenderer::DynamicResolution dynamic = r.Dynamic;
        const Scene::ResolutionOverrideSettings resOverride = scene.ResolutionOverride;
        r.RenderScale = 1.0f; r.Dynamic.Enabled = false; scene.ResolutionOverride = {};   // a map at its full size
        r.Post.TAA = false; r.Post.Vignette = 0.0f; r.Post.Grain = 0.0f;
        r.VolFog.Enabled = false;
        r.Highlight.clear(); r.ShowGrid = false; r.ShowFog = false;
        r.Mode = SceneRenderer::ViewMode::Rendered;
        r.Shadows().SunCascades = true; r.Shadows().CascadeCount = 1; r.Shadows().ShadowDistance = H + 50.0f; r.Shadows().SunCacheFrom = 4;
        scene.Sky.VolumetricClouds = false;
        scene.CameraFx = Scene::CameraEffectSettings{};          // no blur, fringes or sharpening on a map
        r.CameraEffectsOn = false;
        for (int i = 0; i < 2; i++) r.Render(scene, cam, (uint32_t)pixels, (uint32_t)pixels);   // the second: caches and lazy things settled

        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        const bool read = ReadTextureScaled(r.GetOutput(), (uint32_t)pixels, (uint32_t)pixels, pixels, rgba, w, h);
#ifndef __EMSCRIPTEN__
        if (read && w == pixels && h == pixels) {     // clear where only the sky was drawn
            std::vector<float> depth((size_t)w * h);
            if (Gfx::IsVulkan())
                Gfx::ReadTexture(r.GetFramebuffer().GetDepthAttachment(), 0, 0, 0, 0, (uint32_t)w, (uint32_t)h, Gfx::Format::Depth32F, depth.data(), depth.size() * sizeof(float));
            else
                glGetTextureImage(r.GetFramebuffer().GetDepthAttachment(), 0, GL_DEPTH_COMPONENT, GL_FLOAT, (GLsizei)(depth.size() * sizeof(float)), depth.data());
            for (size_t i = 0; i < depth.size(); i++) rgba[i * 4 + 3] = depth[i] >= 0.999999f ? 0 : 255;
        }
#endif
        // A map must be readable, whatever the hour: the drawn pixels brightened so their average is a middle grey (a
        // night level's map came out almost black), at most 4x, never darker
        if (read) {
            double sum = 0.0;
            size_t n = 0;
            for (size_t i = 0; i + 3 < rgba.size(); i += 4)
                if (rgba[i + 3]) { sum += 0.2126 * rgba[i] + 0.7152 * rgba[i + 1] + 0.0722 * rgba[i + 2]; n++; }
            const double mean = n ? sum / (double)n : 255.0;
            const float gain = (float)std::clamp(110.0 / std::max(mean, 1.0), 1.0, 4.0);
            if (gain > 1.01f)
                for (size_t i = 0; i + 3 < rgba.size(); i += 4)
                    for (int c = 0; c < 3; c++) rgba[i + c] = (uint8_t)std::min(255.0f, rgba[i + c] * gain);
        }
        r.Post = post; r.VolFog = fog; r.Shadows() = shadows; r.Highlight = highlight;
        r.ShowGrid = grid; r.ShowFog = fogOfWar; r.Mode = mode;
        scene.Sky = sky;
        scene.CameraFx = camFx;
        r.CameraEffectsOn = camFxOn;
        r.RenderScale = renderScale; r.Dynamic = dynamic; scene.ResolutionOverride = resOverride;
        r.ResetTemporalHistory();
        if (!read) return "couldn't read the picture back";

        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(file).parent_path(), ec);
        stbi_flip_vertically_on_write(1);             // GL rows are bottom-up
        const std::string tmp = file + ".tmp";
        const bool ok = stbi_write_png(tmp.c_str(), w, h, 4, rgba.data(), w * 4) != 0;
        stbi_flip_vertically_on_write(0);
        if (!ok) return "couldn't write " + file;
        std::filesystem::rename(tmp, file, ec);
        if (ec) { std::filesystem::remove(tmp, ec); return "couldn't replace " + file; }
        ENGINE_INFO("Baked the level map {} ({} px over {:.0f} m round {:.1f}, {:.1f}) in {:.0f} ms", file, w, size, center.x, center.y,
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        return "";
    }

} // namespace Engine
