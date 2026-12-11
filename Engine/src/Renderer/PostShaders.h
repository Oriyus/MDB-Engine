#pragma once
#include "Scene/Scene.h"     // Scene::PostShader

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

namespace Engine {

    class PostProcess;
    class Shader;
    class Texture2D;

    // The project's own full-screen passes (Scene::PostShaders, the "postShaders" settings section) over the finished
    // picture, after the tone map, FXAA and sharpening; and the captured frame (scene.capture_frame) they can read.
    //
    // A post shader is a fragment shader under Assets, drawn with the engine's full-screen triangle (tonemap.vert):
    //   in vec2 v_UV;  out vec4 FragColor;
    //   uniform sampler2D u_Src;         the picture so far (display colours, 0..1; rows bottom first)
    //   uniform vec2  u_Resolution;      its size in pixels
    //   uniform float u_Time;            seconds (the renderer's clock: runs while paused too)
    //   uniform int   u_Frame;           counts frames
    //   uniform sampler2D u_Captured;    the frame kept by the last capture (u_Src until there is one)
    //   uniform float u_CaptureAge;      seconds since that capture (-1: none yet)
    // and its params: a number or vec2..4 sets the uniform of that name, a texture (an Assets path, read as it is
    // stored: no sRGB decoding) binds a sampler2D of that name. A shader that fails to compile is skipped (its error
    // logged once); the files are compiled again when they change on disk (checked about once a second) and with
    // ReloadShaders. Works with OpenGL, Vulkan and WebGL2 (the shader is written as GLSL 4.50, like the engine's).
    class PostShaders {
    public:
        PostShaders(const std::string& engineDir, const std::string& assetDir);
        ~PostShaders();

        // Run the enabled passes over pp's output, then take a capture when one was asked for (captureRequest differs
        // from the last one seen): the finished picture, the passes included.
        void Apply(PostProcess& pp, const std::vector<Scene::PostShader>& list, uint32_t captureRequest, uint32_t width, uint32_t height);
        bool CapturedSince(uint32_t request) const { return m_CaptureSeen == request && m_CaptureTex != 0; }
        uint32_t CaptureRevision() const { return m_CaptureSeen; }
        void Reload();                       // every shader compiled again from its file
        void ResetCapture();                 // forget the kept frame

    private:
        struct Entry {
            std::unique_ptr<Shader> Program;
            std::string File;
            int64_t Stamp = 0;               // the file's time when compiled
            bool Reported = false;           // its error logged
        };
        Entry* Get(const std::string& path);
        uint32_t TextureFor(const std::string& path);
        void Capture(uint32_t srcFBO, uint32_t w, uint32_t h);

        std::string m_EngineDir, m_AssetDir;
        std::unordered_map<std::string, Entry> m_Shaders;
        std::unordered_map<std::string, std::shared_ptr<Texture2D>> m_Textures;
        double m_Start = 0.0, m_LastCheck = -10.0, m_CaptureTime = -1.0;
        int m_Frame = 0;
        uint32_t m_CaptureTex = 0, m_CaptureFBO = 0, m_CaptureW = 0, m_CaptureH = 0;
        uint32_t m_CaptureSeen = 0;           // the capture request carried out last
        uint32_t m_Placeholder = 0;           // 1x1 black for a texture param that isn't there
    };

} // namespace Engine
