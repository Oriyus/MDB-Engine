#include "ModelPreview.h"

#include "Renderer/SceneRenderer.h"
#include "Renderer/Environment.h"
#include "Renderer/Model.h"
#include "Runtime/ResourceLibrary.h"
#include "Scene/Entity.h"
#include "Core/Log.h"
#include "Core/Mounts.h"

#include <imgui.h>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>

using namespace Engine;

ModelPreview::ModelPreview(std::string engineDir, std::string assetDir)
    : m_EngineDir(std::move(engineDir)), m_AssetDir(std::move(assetDir)) {}

ModelPreview::~ModelPreview() = default;

void ModelPreview::SetAsset(const std::string& path) {
    if (path == m_Path) return;
    m_Path = path;
    m_Failed = false;
}

void ModelPreview::ReloadShaders() { if (m_Renderer) m_Renderer->ReloadShaders(); }

float ModelPreview::PreferredHeight(float width) const {
    const ImGuiStyle& st = ImGui::GetStyle();
    const float line = ImGui::GetFrameHeightWithSpacing();
    const float picture = std::clamp(width * 0.8f, 120.0f, 320.0f);
    // header + picture + options row + info lines
    return st.ItemSpacing.y + line + picture + st.ItemSpacing.y + line + ImGui::GetTextLineHeightWithSpacing() * 3.0f + ExtraRows() * line;
}

bool ModelPreview::Animated() const {
    return m_Model && m_Model->IsSkinned() && !m_Model->AnimationNames().empty();
}

// ---------------------------------------------------------------- the scene
bool ModelPreview::IsMaterial() const {
    return m_Path.size() > 4 && m_Path.compare(m_Path.size() - 4, 4, ".mat") == 0;
}

void ModelPreview::Build(ResourceLibrary& resources) {
    m_Built = m_Path;
    m_BuiltShape = m_Shape;
    m_Scene.Clear();
    m_ModelEntity = m_Ground = entt::null;
    const bool material = IsMaterial();
    m_Model = material ? nullptr : resources.LoadModel(m_Path);
    m_Failed = !material && (!m_Model || !m_Model->IsValid());
    m_Clip = 0;
    m_Playing = true;
    m_Time = 0.0f;
    m_FitBone.clear();
    m_FitStatus.clear();
    m_FitSaved.clear();
    if (m_Failed) { m_Model.reset(); return; }
    if (!material && m_Model->IsSkinned()) {
        // The fits as on disk (edits not saved when another file was picked are dropped, here and in the level)
        if (!m_Model->LoadBoneFits(FitFile())) m_Model->SetBoneFits({});
        m_FitSaved = m_Model->BoneFits();
    }

    // Sun from the upper front left, the same kind as the example levels
    {
        Entity sun = m_Scene.CreateEntity("Sun");
        sun.Get<TransformComponent>().Rotation = glm::vec3(-0.75f, 0.6f, 0.0f);
        sun.Add<DirectionalLightComponent>().Intensity = 1.6f;
    }
    {
        Entity g = m_Scene.CreateEntity("Ground");           // 12 x 12 m
        auto& mr = g.Add<MeshRendererComponent>();
        mr.Geometry = resources.Plane();
        mr.Overrides.Color = glm::vec3(0.42f, 0.43f, 0.45f);   // the preview's own scene: overrides, no material file
        mr.Overrides.Roughness = 0.9f;
        m_Ground = g.GetHandle();
    }

    // A material: on a 1.6 m shape standing on the ground
    if (material) {
        Entity e = m_Scene.CreateEntity("Shape");
        auto& mr = e.Add<MeshRendererComponent>();
        const float size = 1.6f;
        const float height = m_Shape == 2 ? 2.0f * size : size;            // the capsule is twice as tall as wide
        mr.Geometry = m_Shape == 1 ? std::shared_ptr<Renderable>(resources.Cube())
                    : m_Shape == 2 ? std::shared_ptr<Renderable>(resources.Capsule()) : std::shared_ptr<Renderable>(resources.Sphere());
        mr.LocalOffset = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, height * 0.5f, 0.0f)) * glm::scale(glm::mat4(1.0f), glm::vec3(size));
        MaterialSlot slot;
        slot.Path = m_Path;
        slot.Asset = resources.LoadMaterial(m_Path);
        mr.Materials.push_back(slot);
        m_ModelEntity = e.GetHandle();
        m_FileSize = glm::vec3(0.0f);
        m_Center = m_ModelCenter = glm::vec3(0.0f, height * 0.5f, 0.0f);
        m_Radius = 0.5f * glm::length(glm::vec3(size, height, size)) * (m_Shape == 1 ? 1.0f : 0.85f);
        ResetView();
        if (m_Renderer) m_Renderer->ResetTemporalHistory();
        return;
    }

    // The model: 2 m across at its largest side, standing on the origin (as the editor places it), own materials
    Entity e = m_Scene.CreateEntity("Model");
    auto& mr = e.Add<MeshRendererComponent>();
    mr.Geometry = m_Model;
    mr.LocalOffset = m_Model->GetGroundedMatrix(2.0f);
    mr.UseModelMaterials = m_Model->HasTexturedMaterials();
    if (m_Model->HasVertexWind()) mr.Wind = 1.0f;
    if (m_Model->IsSkinned() && !m_Model->AnimationNames().empty()) {
        auto& an = e.Add<AnimatorComponent>();
        an.Clip = m_Model->AnimationNames().front();
        an.BlendTime = 0.0f;
    }
    m_ModelEntity = e.GetHandle();

    // Framing: the scaled bounds
    glm::vec3 mn, mx;
    m_Model->GetLocalBounds(mn, mx);
    m_FileSize = mx - mn;
    glm::vec3 wmn(1e30f), wmx(-1e30f);
    for (int i = 0; i < 8; i++) {
        const glm::vec3 c((i & 1) ? mx.x : mn.x, (i & 2) ? mx.y : mn.y, (i & 4) ? mx.z : mn.z);
        const glm::vec3 w = glm::vec3(mr.LocalOffset * glm::vec4(c, 1.0f));
        wmn = glm::min(wmn, w);
        wmx = glm::max(wmx, w);
    }
    m_Center = m_ModelCenter = (wmn + wmx) * 0.5f;
    m_Radius = std::max(0.5f * glm::length(wmx - wmn), 0.05f);
    ResetView();

    if (m_Renderer) m_Renderer->ResetTemporalHistory();
}

void ModelPreview::ResetView() {
    m_Yaw = 35.0f;
    m_Pitch = 18.0f;
    m_Center = m_ModelCenter;
    m_Follow = false;
    // far enough for the bounding sphere to fit the vertical field of view, with a margin
    m_Distance = m_Radius / std::sin(glm::radians(m_Camera.GetFov() * 0.5f)) * 1.05f;
}

void ModelPreview::UpdateCamera() {
    m_Pitch = std::clamp(m_Pitch, -85.0f, 85.0f);
    m_Distance = std::clamp(m_Distance, m_Radius * 0.02f, m_Radius * 30.0f);   // close enough for a finger
    const float yaw = glm::radians(m_Yaw), pitch = glm::radians(m_Pitch);
    const glm::vec3 dir(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
    const glm::vec3 pos = m_Center + dir * m_Distance;
    m_Camera.SetLens(m_Camera.GetFov(), std::max(0.01f, m_Distance * 0.02f), m_Distance + m_Radius * 40.0f);
    m_Camera.SetAspect(m_Height ? (float)m_Width / (float)m_Height : 1.0f);
    m_Camera.SetPose(pos, glm::quatLookAt(glm::normalize(m_Center - pos), glm::vec3(0.0f, 1.0f, 0.0f)));
}

// ---------------------------------------------------------------- frame
void ModelPreview::Render(float dt, ResourceLibrary& resources) {
    const bool drawn = m_Drawn;
    m_Drawn = false;
    if (!drawn || m_Path.empty() || m_Width < 8 || m_Height < 8) return;

    if (!m_Renderer) {
        m_Renderer = std::make_unique<SceneRenderer>(m_EngineDir, m_AssetDir, m_Width, m_Height);
        auto& sh = m_Renderer->Shadows();
        sh.ShadowDistance = 12.0f;              // a 2 m model: the cascades close in
        sh.CascadeCount = 2;
        m_Renderer->GetEnvironment().Blur = 2.0f;
        m_Renderer->Post.Vignette = 0.25f;
    }
    if (m_Built != m_Path || (IsMaterial() && m_BuiltShape != m_Shape)) Build(resources);
    if (m_Failed) return;

    if (m_Ground != entt::null) {
        auto& mr = m_Scene.Registry().get<MeshRendererComponent>(m_Ground);
        mr.Hidden = !m_ShowGround;
    }
    if (m_Spin) m_Yaw += dt * 20.0f;
    if (m_ModelEntity != entt::null && m_Scene.Registry().all_of<AnimatorComponent>(m_ModelEntity)) {
        auto& an = m_Scene.Registry().get<AnimatorComponent>(m_ModelEntity);
        const auto& clips = m_Model->AnimationNames();
        m_Clip = std::clamp(m_Clip, 0, (int)clips.size() - 1);
        an.Clip = clips[m_Clip];
        an.Playing = m_Playing;
        if (!m_Playing && an.ActiveClip == an.Clip) an.Time = m_Time;   // paused: the moment the slider picks
    }
    m_Scene.UpdateAnimations(dt);
    if (m_Playing && m_ModelEntity != entt::null && m_Scene.Registry().all_of<AnimatorComponent>(m_ModelEntity))
        m_Time = m_Scene.Registry().get<AnimatorComponent>(m_ModelEntity).Time;
    glm::mat4 bone;
    if (m_Follow && m_FitOpen && BoneWorld(bone)) m_Center = glm::vec3(bone[3]);   // Focus: the camera keeps to the bone
    UpdateCamera();
    m_Renderer->Render(m_Scene, m_Camera, m_Width, m_Height);
}

// ---------------------------------------------------------------- the Inspector section
void ModelPreview::Draw(float height) {
    if (m_Path.empty()) return;
    const float startY = ImGui::GetCursorPosY();
    const size_t slash = m_Path.find_last_of('/');
    const std::string name = !Title.empty() ? Title : slash == std::string::npos ? m_Path : m_Path.substr(slash + 1);

    ImGui::SeparatorText(("Preview: " + name).c_str());
    ImGui::SetItemTooltip("%s", m_Path.c_str());
    if (Closable) {                                            // the Inspector's preview can have its own window
        const char* pop = PoppedOut ? "Dock##poppreview" : "Pop out##poppreview";
        const float popW = ImGui::CalcTextSize(PoppedOut ? "Dock" : "Pop out").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x - popW);
        if (ImGui::SmallButton(pop)) PoppedOut = !PoppedOut;
        ImGui::SetItemTooltip(PoppedOut ? "Put the preview back at the bottom of the Inspector"
                                        : "Show the preview in its own window (drag its edges to make it any size)");
    }
    if (Closable) {
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight());
        if (ImGui::SmallButton("x##closepreview")) { SetAsset(""); return; }
        ImGui::SetItemTooltip("Close the preview (select a model or material in Assets to show it again)");
    }

    const float lines = ImGui::GetFrameHeightWithSpacing() * (1.0f + ExtraRows()) + ImGui::GetTextLineHeightWithSpacing() * 3.0f;
    const float avail = ImGui::GetContentRegionAvail().x;
    const float picH = std::max(64.0f, height - (ImGui::GetCursorPosY() - startY) - lines - ImGui::GetStyle().ItemSpacing.y);
    const ImVec2 size(avail, picH);

    if (m_Failed) {
        ImGui::Dummy(ImVec2(avail, 8.0f));
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "Can't load %s", m_Path.c_str());
        return;
    }

    // The picture, and the mouse on it: drag orbits, middle or Shift drag pans, right drag zooms, wheel zooms, double-click resets
    m_Width = (uint32_t)size.x;
    m_Height = (uint32_t)size.y;
    m_Drawn = true;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##previewimage", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    const bool ready = m_Renderer && m_Built == m_Path && m_Renderer->GetWidth() == m_Width && m_Renderer->GetHeight() == m_Height;
    if (ready) dl->AddImage((ImTextureID)(intptr_t)m_Renderer->GetOutput(), p0, p1, ImVec2(0, 1), ImVec2(1, 0));
    else {
        dl->AddRectFilled(p0, p1, IM_COL32(30, 31, 34, 255));
        const char* t = "Loading...";
        const ImVec2 ts = ImGui::CalcTextSize(t);
        dl->AddText(ImVec2(p0.x + (size.x - ts.x) * 0.5f, p0.y + (size.y - ts.y) * 0.5f), IM_COL32(150, 150, 150, 255), t);
    }
    dl->AddRect(p0, p1, IM_COL32(0, 0, 0, 90));
    if (ready && m_FitOpen && Animated()) DrawBoneMarker(p0, size);

    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsItemActive()) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Middle) || (ImGui::IsMouseDown(ImGuiMouseButton_Left) && io.KeyShift)) {
            // pan: the centre moves in the picture's plane, as far as the mouse at that distance
            const float yaw = glm::radians(m_Yaw), pitch = glm::radians(m_Pitch);
            const glm::vec3 dir(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
            const glm::vec3 right = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), dir));
            const glm::vec3 up = glm::cross(dir, right);
            const float perPixel = 2.0f * m_Distance * std::tan(glm::radians(m_Camera.GetFov() * 0.5f)) / std::max(1.0f, size.y);
            m_Center += (-right * io.MouseDelta.x + up * io.MouseDelta.y) * perPixel;
            m_Follow = false;
        }
        else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            m_Yaw -= io.MouseDelta.x * 0.4f;
            m_Pitch += io.MouseDelta.y * 0.4f;
        }
        else if (ImGui::IsMouseDown(ImGuiMouseButton_Right))
            m_Distance *= std::exp(io.MouseDelta.y * 0.006f);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);       // the wheel zooms instead of scrolling the panel
        if (io.MouseWheel != 0.0f) m_Distance *= std::pow(0.88f, io.MouseWheel);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) ResetView();
        if (!ImGui::IsItemActive()) ImGui::SetTooltip("Drag to orbit, middle-drag or Shift+drag to pan, wheel or right-drag to zoom, double-click to reset");
    }

    // Options
    ImGui::Checkbox("Ground", &m_ShowGround);
    ImGui::SameLine();
    ImGui::Checkbox("Turn", &m_Spin);
    ImGui::SetItemTooltip("Turn the camera slowly round the model");
    if (IsMaterial()) {
        static const char* kShapes[] = { "Sphere", "Cube", "Capsule" };
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x));
        ImGui::Combo("##shape", &m_Shape, kShapes, IM_ARRAYSIZE(kShapes));
        ImGui::SetItemTooltip("The shape the material is shown on");
    }
    if (m_Model && m_Model->IsSkinned() && !m_Model->AnimationNames().empty()) {
        const auto& clips = m_Model->AnimationNames();
        ImGui::SameLine();
        if (ImGui::SmallButton(m_Playing ? "||" : ">")) m_Playing = !m_Playing;
        ImGui::SetItemTooltip(m_Playing ? "Pause the animation" : "Play the animation");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x));
        m_Clip = std::clamp(m_Clip, 0, (int)clips.size() - 1);
        if (ImGui::BeginCombo("##clip", clips[m_Clip].c_str())) {
            for (int i = 0; i < (int)clips.size(); i++)
                if (ImGui::Selectable(clips[i].c_str(), i == m_Clip) && i != m_Clip) { m_Clip = i; m_Time = 0.0f; }
            ImGui::EndCombo();
        }

        // The timeline (paused: drag to a moment) and the bone fit
        ImGui::Checkbox("Fit bones", &m_FitOpen);
        ImGui::SetItemTooltip("Turn the mesh a bone carries about the bone's head (a hand round the weapon it holds).\n"
                              "The bone, its animation and what it holds stay put. Saved beside the model as %s",
                              FitFile().substr(FitFile().find_last_of("/\\") + 1).c_str());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x));
        const float duration = std::max(m_Model->AnimationDuration(m_Clip), 1e-3f);
        ImGui::BeginDisabled(m_Playing);
        float t = std::clamp(m_Time, 0.0f, duration);
        if (ImGui::SliderFloat("##cliptime", &t, 0.0f, duration, "%.2f s")) m_Time = t;
        ImGui::EndDisabled();
        ImGui::SetItemTooltip(m_Playing ? "Pause (||) to pick a moment of the clip" : "The moment of the clip shown");
        if (m_FitOpen) DrawBoneFit();
    }

    // Facts about the file
    if (m_Model) {
        ImGui::TextDisabled("%u triangles, %u part%s%s", m_Model->TriangleCount(), m_Model->SubmeshCount(),
                            m_Model->SubmeshCount() == 1 ? "" : "s", m_Model->HasTexturedMaterials() ? ", textured" : "");
        ImGui::TextDisabled("Size %.2f x %.2f x %.2f%s", m_FileSize.x, m_FileSize.y, m_FileSize.z,
                            m_Model->NativeSize ? " m (kit piece)" : " (file units)");
        std::string extra;
        if (m_Model->IsSkinned()) extra += std::to_string(m_Model->BoneCount()) + " bones, " + std::to_string(m_Model->AnimationNames().size()) + " clips";
        if (m_Model->LodCount()) extra += (extra.empty() ? "" : ", ") + std::to_string(m_Model->LodCount() + 1) + " LOD levels";
        if (m_Model->HasCollisionMesh()) extra += (extra.empty() ? "" : ", ") + std::string("collision mesh");
        if (m_Model->HasVertexWind()) extra += (extra.empty() ? "" : ", ") + std::string("wind weights");
        ImGui::TextDisabled("%s", extra.empty() ? "Static model" : extra.c_str());
    }
}

// ---------------------------------------------------------------- bone fit
std::string ModelPreview::FitFile() const {
    return Model::BoneFitFile(Mounts::File(m_AssetDir, m_Path));
}

void ModelPreview::DrawBoneFit() {
    const std::vector<std::string> bones = m_Model->BoneNames();
    if (bones.empty()) return;
    if (std::find(bones.begin(), bones.end(), m_FitBone) == bones.end()) {
        // a hand to start with, when there is one (the usual reason to be here)
        m_FitBone = bones.front();
        for (const char* guess : { "hand_R", "hand.R", "Hand_R", "RightHand", "mixamorig:RightHand" })
            if (std::find(bones.begin(), bones.end(), guess) != bones.end()) { m_FitBone = guess; break; }
    }
    const auto& fits = m_Model->BoneFits();

    // The bone (the ones already turned are marked)
    const ImGuiStyle& st = ImGui::GetStyle();
    const float buttonsW = ImGui::CalcTextSize("Zero").x + ImGui::CalcTextSize("Focus").x + st.FramePadding.x * 4.0f + st.ItemSpacing.x * 2.0f;
    ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - buttonsW));
    const std::string label = m_FitBone + (fits.count(m_FitBone) ? "  (turned)" : "");
    if (ImGui::BeginCombo("##fitbone", label.c_str(), ImGuiComboFlags_HeightLarge)) {
        for (const std::string& b : bones) {
            const std::string item = (fits.count(b) ? "* " : "   ") + b;
            if (ImGui::Selectable(item.c_str(), b == m_FitBone)) m_FitBone = b;
            if (b == m_FitBone) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("The bone whose mesh to turn (* = turned already)");
    ImGui::SameLine();
    const bool following = m_Follow;
    if (following) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::Button("Focus")) {
        m_Follow = !m_Follow;
        if (m_Follow) m_Distance = m_Radius * 0.35f;          // close: about a hand across the picture
    }
    if (following) ImGui::PopStyleColor();
    ImGui::SetItemTooltip(following ? "Following the bone: click (or pan, or double-click the picture) to stop"
                                    : "Zoom in on the bone and keep it in the middle as the clip plays");
    ImGui::SameLine();
    ImGui::BeginDisabled(!fits.count(m_FitBone));
    if (ImGui::Button("Zero")) m_Model->SetBoneFit(m_FitBone, glm::vec3(0.0f));
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Back to the mesh as the file has it");

    // The turn: degrees about the bone's own axes, drawn on the picture (X red, Y green, Z blue)
    glm::vec3 deg = m_Model->BoneFit(m_FitBone);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    if (ImGui::DragFloat3("##fitdeg", &deg.x, 0.5f, -180.0f, 180.0f, "%.1f deg")) m_Model->SetBoneFit(m_FitBone, deg);
    ImGui::SetItemTooltip("Degrees about the bone's own axes, the lines on the picture: X red, Y green, Z blue.\n"
                          "Drag, or Ctrl+click to type. It turns about the dot (the bone's head).");

    // Keep it
    const bool dirty = fits != m_FitSaved;
    ImGui::BeginDisabled(!dirty);
    if (ImGui::Button("Save")) {
        std::string error;
        if (m_Model->SaveBoneFits(FitFile(), &error)) {
            m_FitSaved = fits;
            const std::string f = FitFile();
            m_FitStatus = fits.empty() ? "no fits: file removed" : "saved " + f.substr(f.find_last_of("/\\") + 1);
        }
        else m_FitStatus = "not saved: " + error;
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert")) { m_Model->SetBoneFits(m_FitSaved); m_FitStatus.clear(); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (dirty) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.35f, 1.0f), "unsaved (the level shows it already)");
    else ImGui::TextDisabled("%s", !m_FitStatus.empty() ? m_FitStatus.c_str()
                                  : m_FitSaved.empty() ? "no bones turned" : (std::to_string(m_FitSaved.size()) + " bone(s) turned").c_str());
}

bool ModelPreview::BoneWorld(glm::mat4& out) {
    auto& reg = m_Scene.Registry();
    if (!m_Model || m_ModelEntity == entt::null || !reg.all_of<AnimatorComponent, MeshRendererComponent>(m_ModelEntity)) return false;
    const int node = m_Model->FindNode(m_FitBone);
    const auto& an = reg.get<AnimatorComponent>(m_ModelEntity);
    if (node < 0 || node >= (int)an.Globals.size()) return false;
    out = m_Scene.GetWorldMatrix(m_ModelEntity) * reg.get<MeshRendererComponent>(m_ModelEntity).LocalOffset * an.Globals[node];
    return true;
}

void ModelPreview::DrawBoneMarker(const ImVec2& p0, const ImVec2& size) {
    glm::mat4 bone;
    if (!BoneWorld(bone)) return;
    const glm::mat4 vp = m_Camera.GetUnjitteredViewProjection();
    auto toScreen = [&](const glm::vec3& w, ImVec2& out) {
        const glm::vec4 c = vp * glm::vec4(w, 1.0f);
        if (c.w <= 1e-4f) return false;
        out = ImVec2(p0.x + (c.x / c.w * 0.5f + 0.5f) * size.x, p0.y + (0.5f - c.y / c.w * 0.5f) * size.y);
        return true;
    };
    const glm::vec3 head(bone[3]);
    ImVec2 h;
    if (!toScreen(head, h)) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, ImVec2(p0.x + size.x, p0.y + size.y), true);
    const float len = m_Radius * 0.14f;                       // the axes: a little longer than a hand
    const ImU32 cols[3] = { IM_COL32(235, 70, 60, 255), IM_COL32(90, 210, 80, 255), IM_COL32(70, 130, 245, 255) };
    for (int i = 0; i < 3; i++) {
        const glm::vec3 axis = glm::vec3(bone[i]);
        if (glm::length(axis) < 1e-6f) continue;
        ImVec2 e;
        if (toScreen(head + glm::normalize(axis) * len, e)) dl->AddLine(h, e, cols[i], 2.0f);
    }
    dl->AddCircleFilled(h, 4.0f, IM_COL32(255, 255, 255, 255));
    dl->AddCircle(h, 4.0f, IM_COL32(0, 0, 0, 200), 0, 1.5f);
    dl->PopClipRect();
}
