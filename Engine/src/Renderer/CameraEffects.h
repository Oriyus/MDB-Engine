#pragma once
#include "Scene/Scene.h"
#include "RHI/Gfx.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>

namespace Engine {

    class Shader;

    // Depth of field and motion blur on the HDR picture (SceneRenderer, after the TAA resolve, before bloom).
    //   - Depth of field: a signed circle of confusion per pixel from the depth (dof_coc.frag: thin-lens shaped, 0 inside
    //     FocusDistance +- FocusRange, behind it growing towards BlurSize, in front of it towards BlurSize x NearBlur),
    //     the picture and the CoC halved (dof_prefilter.frag), a 48-tap disc gathered at half resolution that keeps the
    //     background behind in-focus parts and lets near blur spread over them (dof_bokeh.frag), a tent filter
    //     (dof_postfilter.frag), and a full-resolution mix by the CoC (dof_combine.frag). Auto focus: a 1 x 1 target
    //     eased towards the depth in the middle of the view (dof_focus.frag), read by the CoC pass on the GPU and
    //     read back without a wait a few frames later (desktop) for FocusNow.
    //   - Motion blur (motion_blur.frag): each pixel gathers along its own motion (the motion vectors, else the camera's
    //     from the depth, as in TAA) x Shutter, with McGuire's depth-aware weights, so a still object in front of a
    //     moving background keeps its edge.
    class CameraEffects {
    public:
        explicit CameraEffects(const std::string& shaderDir);
        ~CameraEffects();
        CameraEffects(const CameraEffects&) = delete;
        CameraEffects& operator=(const CameraEffects&) = delete;

        struct Frame {
            uint32_t Color = 0, Depth = 0, Velocity = 0;     // the HDR picture, its depth, the motion vectors (0 = none)
            uint32_t Width = 0, Height = 0;
            glm::mat4 InvViewProj{ 1.0f };                   // of the (jittered) camera the depth was drawn with
            glm::mat4 CurViewProj{ 1.0f }, PrevViewProj{ 1.0f };   // unjittered, this frame's and last frame's
            float Near = 0.1f, Far = 1000.0f;
            float Dt = 0.0f;                                 // seconds since the last frame (auto focus easing)
            glm::vec2 DepthScale{ 1.0f };                    // Depth / Velocity size over Width / Height (render scale)
        };
        // Returns the texture to use from here on (Color itself when nothing ran)
        uint32_t Apply(const Scene::CameraEffectSettings& s, const Frame& f);
        void ResetFocus() { m_FocusValid = false; }
        float FocusNow() const { return m_FocusNow; }     // metres (auto focus: the last read-back value)
        bool RanDepthOfField() const { return m_RanDof; }
        bool RanMotionBlur() const { return m_RanBlur; }
        void Reload();

    private:
        struct Target { uint32_t Tex = 0, FBO = 0, W = 0, H = 0; };
        void Ensure(Target& t, uint32_t w, uint32_t h, Gfx::Format format);
        static void Free(Target& t);
        void Draw(const Target& t);

        std::string m_ShaderDir;
        std::unique_ptr<Shader> m_Coc, m_Prefilter, m_Bokeh, m_Postfilter, m_Combine, m_Focus, m_Blur;
        uint32_t m_VAO = 0;
        Target m_CocTex, m_HalfA, m_HalfB, m_OutA, m_OutB, m_FocusTex[2];
        int m_FocusIndex = 0;
        bool m_FocusValid = false;
        float m_FocusNow = 10.0f;
        uint32_t m_Readback = 0;          // 4 floats, persistently mapped (desktop): the focus written each frame
        float* m_ReadbackPtr = nullptr;
        uint32_t m_Frame = 0;
        bool m_RanDof = false, m_RanBlur = false;
    };

} // namespace Engine
