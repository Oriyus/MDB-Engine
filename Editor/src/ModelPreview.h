#pragma once
#include "Renderer/Camera.h"
#include "Scene/Scene.h"

#include <entt/entt.hpp>
#include <imgui.h>
#include <map>
#include <memory>
#include <string>

namespace Engine { class SceneRenderer; class ResourceLibrary; class Model; }

// The Inspector's preview of a model file selected in the Assets panel (glTF, GLB, FBX, OBJ ...): its own small
// scene (the model scaled to 2 m and standing on a ground plane, a sun, the procedural sky) drawn by its own
// SceneRenderer, so it never touches the level being edited. Drag to orbit, wheel to zoom, double-click to reset;
// animated models play a clip (paused: a slider picks the moment), and "Fit bones" turns the mesh a bone carries
// about its head (a hand round the weapon it holds: Model::SetBoneFit, saved beside the model). A material file (".mat") is shown on a sphere, cube or capsule instead.
//
// Render (outside the ImGui frame, from OnUpdate) draws only if Draw ran the frame before, so a hidden preview
// costs nothing. The renderer is made the first time a model is shown.
class ModelPreview {
public:
    ModelPreview(std::string engineDir, std::string assetDir);
    ~ModelPreview();

    // "" = nothing. The model loads at the next Render.
    void SetAsset(const std::string& path);
    const std::string& Asset() const { return m_Path; }
    bool Active() const { return !m_Path.empty(); }

    void Render(float dt, Engine::ResourceLibrary& resources);
    // The Inspector section: header, picture, info. height = the space it gets.
    void Draw(float height);
    // How tall Draw would like to be for a panel this wide
    float PreferredHeight(float width) const;

    void ReloadShaders();
    // In its own window (the editor draws it there, any size, instead of in the Inspector); the header's button flips it
    bool PoppedOut = false;
    // The mouse was over the picture last frame (its keys, like F, are its own then)
    bool PictureHovered() const { return m_HoverFrame >= ImGui::GetFrameCount() - 1; }
    float OrbitSensitivity = 0.3f;            // degrees per pixel: the editor gives it the Scene view's
    bool Closable = true;                   // the header's x button (the Material Editor's preview has none)
    std::string Title;                        // shown instead of the file name, when set

private:
    void Build(Engine::ResourceLibrary& resources);
    void ResetView();
    void UpdateCamera();
    void FrameView();                         // F: the fitted bone (when fitting) or the model

    std::string m_EngineDir, m_AssetDir;
    std::string m_Path;                       // the asset shown
    std::string m_Built;                      // the asset the scene was built for
    bool m_Failed = false;

    Engine::Scene m_Scene;
    std::unique_ptr<Engine::SceneRenderer> m_Renderer;
    Engine::Camera m_Camera{ 35.0f, 1.0f, 0.02f, 200.0f };
    std::shared_ptr<Engine::Model> m_Model;
    entt::entity m_ModelEntity = entt::null, m_Ground = entt::null;

    // Framing: the model's radius after it is scaled to 2 m (its centre: m_ModelCenter); the camera navigates as the
    // Scene view's does (Camera::Orbit / Pan / Dolly about a pivot FocusDistance in front)
    float m_Radius = 1.0f;
    glm::vec3 m_FileSize{ 0.0f };             // bounds in file units

    uint32_t m_Width = 0, m_Height = 0;       // the picture's size last frame (pixels)
    bool m_Drawn = false;                     // Draw ran since the last Render
    bool m_ShowGround = true, m_Spin = false, m_Playing = true;
    // A material file (".mat") is shown on a shape instead of a model
    bool IsMaterial() const;
    int m_Shape = 0, m_BuiltShape = -1;       // 0 sphere, 1 cube, 2 capsule
    int m_Clip = 0;
    float m_Time = 0.0f;                      // seconds into the clip (set by the slider while paused)

    // Bone fit (Model::SetBoneFit): turn the mesh a bone carries, live, saved to <model name>.bones.json
    bool Animated() const;                    // a skinned model with clips
    float ExtraRows() const { return Animated() ? (m_FitOpen ? 4.0f : 1.0f) : 0.0f; }   // timeline + bone fit rows
    void DrawBoneFit();
    void DrawBoneMarker(const ImVec2& p0, const ImVec2& size);   // the fitted bone's head and axes on the picture
    bool BoneWorld(glm::mat4& out);           // the fitted bone in the preview scene (false: not posed)
    int m_HoverFrame = -10;
    bool m_Follow = false;                    // Focus: the camera's centre stays on the fitted bone (until a pan or reset)
    glm::vec3 m_ModelCenter{ 0.0f, 1.0f, 0.0f };   // the centre the view resets to
    std::string FitFile() const;
    bool m_FitOpen = false;
    std::string m_FitBone;                    // the bone being fitted
    std::map<std::string, glm::vec3> m_FitSaved;   // the fits as on disk (Revert, and the unsaved mark)
    std::string m_FitStatus;
};
