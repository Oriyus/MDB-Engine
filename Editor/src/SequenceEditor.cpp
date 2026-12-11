#include "SequenceEditor.h"
#include "EditorWidgets.h"
#include <imgui_internal.h>

#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scripting/ScriptEngine.h"
#include "Core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <set>

namespace fs = std::filesystem;
using json = nlohmann::json;
using namespace Engine;

namespace {
    constexpr float kRowH = 24.0f, kRulerH = 26.0f, kHeaderW = 230.0f;
    constexpr float kFrame = 1.0f / 30.0f;

    ImU32 KindColor(SeqTrackKind k) {
        switch (k) {
        case SeqTrackKind::Transform:  return IM_COL32(110, 170, 255, 255);
        case SeqTrackKind::Camera:     return IM_COL32(255, 190, 90, 255);
        case SeqTrackKind::Animation:  return IM_COL32(140, 220, 130, 255);
        case SeqTrackKind::Audio:      return IM_COL32(220, 130, 230, 255);
        case SeqTrackKind::Event:      return IM_COL32(240, 110, 110, 255);
        case SeqTrackKind::Visibility: return IM_COL32(200, 200, 200, 255);
        case SeqTrackKind::Sub:        return IM_COL32(120, 220, 210, 255);
        }
        return IM_COL32_WHITE;
    }

    std::string NameOf(Scene& scene, entt::entity e) {
        if (e == entt::null || !scene.Registry().valid(e)) return {};
        return scene.Registry().get<TagComponent>(e).Tag;
    }

    std::vector<std::string> EntityNames(Scene& scene, bool camerasOnly) {
        std::set<std::string> names;
        auto& reg = scene.Registry();
        for (auto [e, tag] : reg.view<TagComponent>().each()) {
            if (camerasOnly && !reg.all_of<CameraComponent>(e)) continue;
            names.insert(tag.Tag);
            if (names.size() > 3000) break;
        }
        return { names.begin(), names.end() };
    }
}

SequenceEditor::SequenceEditor(std::string assetDir) : m_AssetDir(std::move(assetDir)) {
    m_SavedText = Text();
    ResetHistory();
    m_Load = [this](const std::string& path) { return LoadSub(path); };
}

std::shared_ptr<const Sequence> SequenceEditor::LoadSub(const std::string& path) {
    if (path.empty() || path == m_Path) return nullptr;     // itself: no
    std::error_code ec;
    const auto time = fs::last_write_time(m_AssetDir + path, ec);
    if (ec) return nullptr;
    auto& c = m_Subs[path];
    if (!c.Seq || c.Time != time) {
        auto s = std::make_shared<Sequence>();
        if (!LoadSequenceFile(m_AssetDir + path, *s)) { c.Seq = nullptr; return nullptr; }
        c.Seq = std::move(s);
        c.Time = time;
    }
    return c.Seq;
}

// ------------------------------------------------------------------ file
std::string SequenceEditor::Text() const { return SequenceToJson(m_Seq).dump(); }
bool SequenceEditor::IsDirty() const { return Text() != m_SavedText; }

std::vector<std::string> SequenceEditor::ListFiles() const {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& f : fs::recursive_directory_iterator(m_AssetDir + "Sequences", ec))
        if (f.path().extension() == ".json")
            out.push_back("Sequences/" + fs::relative(f.path(), m_AssetDir + "Sequences", ec).generic_string());
    std::sort(out.begin(), out.end());
    return out;
}

void SequenceEditor::New() {
    if (IsDirty()) { m_PendingNew = true; m_PendingOpen.clear(); m_AskUnsaved = true; return; }
    m_Seq = Sequence{};
    m_Path.clear();
    m_SavedText = Text();
    m_Time = 0.0f;
    m_SelTrack = m_SelKey = -1;
    m_Revision++;
    ResetHistory();
}

void SequenceEditor::Open(const std::string& path) {
    if (path == m_Path && !IsDirty()) return;
    if (IsDirty()) { m_PendingOpen = path; m_PendingNew = false; m_AskUnsaved = true; return; }
    Load(path);
}

bool SequenceEditor::Load(const std::string& path) {
    Sequence s;
    std::string err;
    if (!LoadSequenceFile(m_AssetDir + path, s, &err)) {
        LOG_ERROR("Sequencer: can't open {}: {}", path, err);
        return false;
    }
    m_Seq = std::move(s);
    m_Path = path;
    m_SavedText = Text();
    m_Time = std::min(m_Time, m_Seq.Length);
    m_SelTrack = m_SelKey = -1;
    m_Revision++;
    ResetHistory();
    return true;
}

bool SequenceEditor::SaveTo(const std::string& path) {
    m_Seq.Sort();
    if (!SaveSequenceFile(m_AssetDir + path, m_Seq)) {
        LOG_ERROR("Sequencer: can't write {}", path);
        return false;
    }
    m_Path = path;
    m_SavedText = Text();
    m_Status = "Saved " + path;
    m_StatusUntil = (float)ImGui::GetTime() + 3.0f;
    LOG_INFO("Saved sequence {}", path);
    return true;
}

bool SequenceEditor::SaveIfNamed() { return !m_Path.empty() && SaveTo(m_Path); }

// ------------------------------------------------------------------ undo
void SequenceEditor::ResetHistory() {
    m_History.assign(1, Text());
    m_HistoryPos = 0;
}

void SequenceEditor::Commit() {
    const std::string s = Text();
    if (m_HistoryPos >= 0 && m_History[m_HistoryPos] == s) return;
    m_History.resize(m_HistoryPos + 1);
    m_History.push_back(s);
    if (m_History.size() > 200) m_History.erase(m_History.begin());
    m_HistoryPos = (int)m_History.size() - 1;
}

void SequenceEditor::Undo() {
    Commit();
    if (m_HistoryPos <= 0) return;
    SequenceFromJson(json::parse(m_History[--m_HistoryPos]), m_Seq);
    m_SelKey = -1;
    if (m_SelTrack >= (int)m_Seq.Tracks.size()) m_SelTrack = -1;
    m_Revision++;
}

void SequenceEditor::Redo() {
    if (m_HistoryPos + 1 >= (int)m_History.size()) return;
    SequenceFromJson(json::parse(m_History[++m_HistoryPos]), m_Seq);
    m_SelKey = -1;
    if (m_SelTrack >= (int)m_Seq.Tracks.size()) m_SelTrack = -1;
    m_Revision++;
}

// ------------------------------------------------------------------ preview
void SequenceEditor::BeginPreview(Scene& scene) {
    m_Saved.clear();
    auto& reg = scene.Registry();
    // Everything a sequence can change: transforms and visibility of track targets, every camera
    auto keep = [&](entt::entity e) {
        if (e == entt::null || !reg.valid(e) || !reg.all_of<IDComponent>(e)) return;
        const uint64_t id = reg.get<IDComponent>(e).ID;
        if (m_Saved.count(id)) return;
        const auto& t = reg.get<TransformComponent>(e);
        Saved s{ t.Position, t.Rotation, t.Scale };
        if (auto* c = reg.try_get<CameraComponent>(e)) { s.HasCamera = true; s.Primary = c->Primary; s.Fov = c->FOV; }
        if (auto* m = reg.try_get<MeshRendererComponent>(e)) { s.HasMesh = true; s.Hidden = m->Hidden; }
        m_Saved[id] = s;
    };
    for (auto [e, c] : reg.view<CameraComponent>().each()) keep(e);
    m_Previewing = true;
    m_AppliedRevision = -1;
    KeepTargets(scene);
}

void SequenceEditor::KeepTargets(Scene& scene) {
    // Every track target (sub-sequences' too) and its subtree (visibility reaches it), unless kept already
    const SeqResolve resolve = SeqResolveByName(scene);
    auto& reg = scene.Registry();
    std::vector<std::string> names;
    SequenceTargets(m_Seq, &m_Load, names);
    for (const auto& name : names) {
        const entt::entity e = resolve(name);
        if (e == entt::null) continue;
        std::vector<entt::entity> todo{ e };
        for (size_t i = 0; i < todo.size(); i++) {
            if (reg.all_of<IDComponent>(todo[i]) && !m_Saved.count(reg.get<IDComponent>(todo[i]).ID)) {
                const auto& tc = reg.get<TransformComponent>(todo[i]);
                Saved s{ tc.Position, tc.Rotation, tc.Scale };
                if (auto* c = reg.try_get<CameraComponent>(todo[i])) { s.HasCamera = true; s.Primary = c->Primary; s.Fov = c->FOV; }
                if (auto* m = reg.try_get<MeshRendererComponent>(todo[i])) { s.HasMesh = true; s.Hidden = m->Hidden; }
                m_Saved[reg.get<IDComponent>(todo[i]).ID] = s;
            }
            for (auto c : scene.GetChildren(todo[i])) todo.push_back(c);
        }
    }
}

void SequenceEditor::EndPreview(Scene& scene) {
    if (!m_Previewing) return;
    auto& reg = scene.Registry();
    for (auto [e, id] : reg.view<IDComponent>().each()) {
        auto it = m_Saved.find(id.ID);
        if (it == m_Saved.end()) continue;
        const Saved& s = it->second;
        auto& t = reg.get<TransformComponent>(e);
        t.Position = s.Position; t.Rotation = s.Rotation; t.Scale = s.Scale;
        if (s.HasCamera) if (auto* c = reg.try_get<CameraComponent>(e)) { c->Primary = s.Primary; c->FOV = s.Fov; }
        if (s.HasMesh) if (auto* m = reg.try_get<MeshRendererComponent>(e)) m->Hidden = s.Hidden;
    }
    m_Saved.clear();
    m_Previewing = false;
    m_PreviewPlaying = false;
}

void SequenceEditor::ApplyPreview(Scene& scene) {
    if (m_AppliedRevision == m_Revision && m_AppliedTime == m_Time) return;
    // Targets added since the preview began are kept too, so they go back as well
    KeepTargets(scene);
    ApplySequenceState(m_Seq, m_Time, scene, SeqResolveByName(scene), false, &m_Load);
    m_AppliedRevision = m_Revision;
    m_AppliedTime = m_Time;
}

// ------------------------------------------------------------------ editing
float SequenceEditor::Snap(float t) const {
    t = std::max(t, 0.0f);
    if (ImGui::GetIO().KeyAlt) return t;
    return std::round(t / kFrame) * kFrame;
}

void SequenceEditor::FillKey(const SeqTrack& track, SeqKey& k, const Context& ctx, bool fresh) const {
    Scene& scene = *ctx.Scene;
    auto& reg = scene.Registry();
    const entt::entity target = SeqTrackHasTarget(track.Kind) ? SeqResolveByName(scene)(track.Target) : entt::null;
    switch (track.Kind) {
    case SeqTrackKind::Transform:
        if (target != entt::null) {
            const auto& t = reg.get<TransformComponent>(target);
            k.Position = t.Position;
            k.Rotation = glm::degrees(t.Rotation);
            k.Scale = t.Scale;
            if (auto* c = reg.try_get<CameraComponent>(target)) k.Fov = c->FOV;
        }
        break;
    case SeqTrackKind::Camera:
        if (fresh) {
            std::string name = NameOf(scene, ctx.Selected);
            if (name.empty() || !reg.all_of<CameraComponent>(ctx.Selected)) {
                const auto cams = EntityNames(scene, true);
                name = cams.empty() ? std::string() : cams.front();
            }
            k.Text = name;
        }
        break;
    case SeqTrackKind::Animation:
        if (fresh && target != entt::null)
            if (auto* an = reg.try_get<AnimatorComponent>(target)) k.Text = an->Clip;
        break;
    case SeqTrackKind::Event:
        if (fresh) k.Text = "cutscene_event";
        break;
    case SeqTrackKind::Visibility:
        if (fresh) {
            const int before = KeyAtOrBefore(track, k.Time - 1e-4f);
            k.Flag = before >= 0 ? !track.Keys[before].Flag : false;
        }
        break;
    case SeqTrackKind::Sub:
        if (fresh) {                                          // the first other sequence file, not looping
            k.Flag = false;
            k.Value = 1.0f;
            for (const auto& f : ListFiles()) if (f != m_Path) { k.Text = f; break; }
        }
        break;
    default: break;
    }
}

int SequenceEditor::AddKey(int ti, float t, const Context& ctx) {
    if (ti < 0 || ti >= (int)m_Seq.Tracks.size()) return -1;
    SeqTrack& track = m_Seq.Tracks[ti];
    t = std::max(t, 0.0f);
    // A key already there (within half a frame) is updated instead
    for (int i = 0; i < (int)track.Keys.size(); i++)
        if (std::fabs(track.Keys[i].Time - t) < kFrame * 0.5f) {
            FillKey(track, track.Keys[i], ctx, false);
            m_Revision++;
            m_WantCommit = true;
            return i;
        }
    SeqKey k;
    k.Time = t;
    const int before = KeyAtOrBefore(track, t);
    if (before >= 0) {   // carry the previous key's settings (sound, bus, clip...)
        const SeqKey& p = track.Keys[before];
        k.Ease = p.Ease; k.Text = p.Text; k.At = p.At; k.Bus = p.Bus; k.Value = p.Value; k.Blend = p.Blend;
        k.Flag = p.Flag; k.Data = p.Data; k.Fov = p.Fov;
    }
    FillKey(track, k, ctx, before < 0 || track.Kind == SeqTrackKind::Visibility);
    track.Keys.push_back(k);
    track.Sort();
    if (t > m_Seq.Length) m_Seq.Length = t;
    m_Revision++;
    m_WantCommit = true;
    for (int i = 0; i < (int)track.Keys.size(); i++) if (track.Keys[i].Time == t) return i;
    return -1;
}

int SequenceEditor::KeySelection(const Context& ctx) {
    if (!ctx.Scene) return 0;
    int keyed = 0;
    for (entt::entity e : ctx.Selection) {
        const std::string name = NameOf(*ctx.Scene, e);
        if (name.empty()) continue;
        int ti = -1;
        for (int i = 0; i < (int)m_Seq.Tracks.size(); i++)
            if (m_Seq.Tracks[i].Kind == SeqTrackKind::Transform && m_Seq.Tracks[i].Target == name) { ti = i; break; }
        if (ti < 0) {
            SeqTrack t;
            t.Kind = SeqTrackKind::Transform;
            t.Target = name;
            m_Seq.Tracks.push_back(t);
            ti = (int)m_Seq.Tracks.size() - 1;
        }
        const int key = AddKey(ti, m_Time, ctx);
        if (key >= 0) { keyed++; m_SelTrack = ti; m_SelKey = key; }
    }
    if (keyed > 0) {
        m_Status = "Keyed " + std::to_string(keyed) + " object" + (keyed == 1 ? "" : "s");
        m_StatusUntil = (float)ImGui::GetTime() + 3.0f;
    }
    return keyed;
}

bool SequenceEditor::StartRecording(const Context& ctx) {
    if (!ctx.Playing || !ctx.Scripts || !ctx.Scene || m_RecordId) return false;
    std::vector<entt::entity> who = ctx.Selection;
    if (who.empty() && m_SelTrack >= 0 && m_SelTrack < (int)m_Seq.Tracks.size() && m_Seq.Tracks[m_SelTrack].Kind == SeqTrackKind::Transform) {
        const entt::entity e = SeqResolveByName(*ctx.Scene)(m_Seq.Tracks[m_SelTrack].Target);
        if (e != entt::null) who.push_back(e);
    }
    m_RecordId = ctx.Scripts->StartRecording(who, 30.0f);
    m_RecordStart = m_Time;
    return m_RecordId != 0;
}

void SequenceEditor::FinishRecording(ScriptEngine& scripts) {
    if (!m_RecordId) return;
    float length = 0.0f;
    std::vector<SeqTrack> tracks = scripts.StopRecording(m_RecordId, length);
    m_RecordId = 0;
    const int keys = MergeRecording(std::move(tracks), m_RecordStart, length);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "Recorded %d keys over %.1f s", keys, length);
    m_Status = buf;
    m_StatusUntil = (float)ImGui::GetTime() + 4.0f;
}

int SequenceEditor::MergeRecording(std::vector<SeqTrack> tracks, float start, float length) {
    int added = 0;
    for (SeqTrack& rec : tracks) {
        if (rec.Keys.empty()) continue;
        for (SeqKey& k : rec.Keys) k.Time += start;
        int ti = -1;
        for (int i = 0; i < (int)m_Seq.Tracks.size(); i++)
            if (m_Seq.Tracks[i].Kind == SeqTrackKind::Transform && m_Seq.Tracks[i].Target == rec.Target) { ti = i; break; }
        if (ti < 0) { m_Seq.Tracks.push_back(rec); added += (int)rec.Keys.size(); continue; }
        SeqTrack& tr = m_Seq.Tracks[ti];
        const float from = start - kFrame * 0.5f, to = start + length + kFrame * 0.5f;
        tr.Keys.erase(std::remove_if(tr.Keys.begin(), tr.Keys.end(), [&](const SeqKey& k) { return k.Time >= from && k.Time <= to; }), tr.Keys.end());
        tr.Keys.insert(tr.Keys.end(), rec.Keys.begin(), rec.Keys.end());
        tr.Sort();
        tr.Spline = false;                       // the samples' straight lines (a curve through them would overshoot)
        added += (int)rec.Keys.size();
    }
    if (start + length > m_Seq.Length) m_Seq.Length = start + length;
    if (added > 0) { m_Revision++; m_WantCommit = true; }
    return added;
}

void SequenceEditor::AddTrack(SeqTrackKind kind, const Context& ctx) {
    SeqTrack t;
    t.Kind = kind;
    if (SeqTrackHasTarget(kind)) t.Target = NameOf(*ctx.Scene, ctx.Selected);
    m_Seq.Tracks.push_back(t);
    m_SelTrack = (int)m_Seq.Tracks.size() - 1;
    m_SelKey = -1;
    // A first key at the playhead, so the track does something at once
    if (kind != SeqTrackKind::Audio) m_SelKey = AddKey(m_SelTrack, m_Time, ctx);
    m_Revision++;
    m_WantCommit = true;
}

void SequenceEditor::DeleteSelectedKey() {
    if (m_SelTrack < 0 || m_SelTrack >= (int)m_Seq.Tracks.size()) return;
    auto& keys = m_Seq.Tracks[m_SelTrack].Keys;
    if (m_SelKey < 0 || m_SelKey >= (int)keys.size()) return;
    keys.erase(keys.begin() + m_SelKey);
    m_SelKey = -1;
    m_Revision++;
    m_WantCommit = true;
}

// ------------------------------------------------------------------ drawing
bool SequenceEditor::BezierEditor(glm::vec4& h) {
    // A square graph: time across, progress up (room above and below for overshoot); the handles are the two dots
    bool changed = false;
    ImGui::TextDisabled("Bezier: drag the handles");
    const float W = std::min(StableAvailWidth(), 220.0f), H = W;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##bezier", ImVec2(W, H));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float m = 0.25f;                                    // the square sits between -0.25 and 1.25 in progress
    auto toS = [&](float x, float y) { return ImVec2(p0.x + x * W, p0.y + (1.0f + m - y) / (1.0f + 2.0f * m) * H); };
    auto toC = [&](const ImVec2& s) { return glm::vec2((s.x - p0.x) / W, 1.0f + m - (s.y - p0.y) / H * (1.0f + 2.0f * m)); };
    dl->AddRectFilled(p0, ImVec2(p0.x + W, p0.y + H), IM_COL32(25, 25, 30, 255));
    dl->AddRect(toS(0, 0), toS(1, 1), IM_COL32(80, 80, 90, 255));
    for (int i = 1; i < 4; i++) {
        dl->AddLine(toS(i / 4.0f, 0), toS(i / 4.0f, 1), IM_COL32(50, 50, 58, 255));
        dl->AddLine(toS(0, i / 4.0f), toS(1, i / 4.0f), IM_COL32(50, 50, 58, 255));
    }
    ImVec2 pts[49];
    for (int i = 0; i <= 48; i++) { const float s = i / 48.0f; pts[i] = toS(s, SeqBezier(h, s)); }
    dl->AddPolyline(pts, 49, IM_COL32(120, 200, 255, 255), 0, 2.0f);
    const ImVec2 a = toS(h.x, h.y), b = toS(h.z, h.w);
    dl->AddLine(toS(0, 0), a, IM_COL32(255, 200, 90, 200), 1.0f);
    dl->AddLine(toS(1, 1), b, IM_COL32(255, 200, 90, 200), 1.0f);
    static int dragging = -1;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    auto near = [&](const ImVec2& q) { return (mouse.x - q.x) * (mouse.x - q.x) + (mouse.y - q.y) * (mouse.y - q.y) < 64.0f; };
    if (ImGui::IsItemActivated()) dragging = near(a) ? 0 : near(b) ? 1 : -1;
    if (!ImGui::IsItemActive()) dragging = -1;
    if (dragging >= 0) {
        glm::vec2 c = toC(mouse);
        c.x = std::clamp(c.x, 0.0f, 1.0f);
        c.y = std::clamp(c.y, -m, 1.0f + m);
        if (dragging == 0) { h.x = c.x; h.y = c.y; } else { h.z = c.x; h.w = c.y; }
        changed = true;
    }
    dl->AddCircleFilled(a, dragging == 0 || near(a) ? 6.0f : 5.0f, IM_COL32(255, 200, 90, 255));
    dl->AddCircleFilled(b, dragging == 1 || near(b) ? 6.0f : 5.0f, IM_COL32(255, 200, 90, 255));
    changed |= ImGui::DragFloat4("Handles", &h.x, 0.005f);
    h.x = std::clamp(h.x, 0.0f, 1.0f); h.z = std::clamp(h.z, 0.0f, 1.0f);
    struct Preset { const char* Name; glm::vec4 H; };
    static const Preset presets[] = { { "Ease", { 0.25f, 0.1f, 0.25f, 1.0f } }, { "In-out", { 0.42f, 0.0f, 0.58f, 1.0f } },
        { "In", { 0.42f, 0.0f, 1.0f, 1.0f } }, { "Out", { 0.0f, 0.0f, 0.58f, 1.0f } }, { "Back", { 0.34f, 1.56f, 0.64f, 1.0f } },
        { "Anticipate", { 0.36f, -0.25f, 0.6f, 1.0f } } };
    for (int i = 0; i < 6; i++) {
        if (i > 0 && i != 3) ImGui::SameLine();
        if (ImGui::SmallButton(presets[i].Name)) { h = presets[i].H; changed = true; }
    }
    return changed;
}

bool SequenceEditor::InputString(const char* label, std::string& s) {
    char buf[512];
    std::snprintf(buf, sizeof(buf), "%s", s.c_str());
    if (ImGui::InputText(label, buf, sizeof(buf))) { s = buf; return true; }
    return false;
}

bool SequenceEditor::EntityCombo(const char* label, std::string& name, const Context& ctx, bool camerasOnly) {
    bool changed = false;
    ImGui::PushID(label);
    ImGui::SetNextItemWidth(ImGui::CalcItemWidth() - 60.0f);
    if (ImGui::BeginCombo("##combo", name.empty() ? "(none)" : name.c_str())) {
        for (const auto& n : EntityNames(*ctx.Scene, camerasOnly))
            if (ImGui::Selectable(n.c_str(), n == name)) { name = n; changed = true; }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    const std::string sel = NameOf(*ctx.Scene, ctx.Selected);
    ImGui::BeginDisabled(sel.empty() || (camerasOnly && !ctx.Scene->Registry().all_of<CameraComponent>(ctx.Selected)));
    if (ImGui::Button("Selected", ImVec2(56, 0))) { name = sel; changed = true; }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Use the selected entity");
    ImGui::EndDisabled();
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(label);
    ImGui::PopID();
    return changed;
}

void SequenceEditor::Draw(bool* open, const Context& ctx, float dt) {
    if (!(ImGui::GetCurrentContext()->NextWindowData.Flags & ImGuiNextWindowDataFlags_HasSize))   // (unless the editor set one)
        ImGui::SetNextWindowSize(ImVec2(900, 380), ImGuiCond_FirstUseEver);
    const std::string title = "Sequencer" + std::string(m_Path.empty() ? "" : " - " + fs::path(m_Path).stem().string()) +
                              (IsDirty() ? " *" : "") + "###Sequencer";
    const bool visible = ImGui::Begin(title.c_str(), open, ImGuiWindowFlags_MenuBar);
    m_Focused = visible && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (!visible || !ctx.Scene) {
        ImGui::End();
        if (open && !*open && ctx.Scene) EndPreview(*ctx.Scene);
        return;
    }
    if (ctx.Playing && m_Previewing) EndPreview(*ctx.Scene);

    // Shortcuts while the window has focus (not while typing)
    if (m_Focused && !ImGui::GetIO().WantTextInput) {
        const bool ctrl = ImGui::GetIO().KeyCtrl, shift = ImGui::GetIO().KeyShift;
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) { if (!SaveIfNamed()) m_AskSaveAs = true; }
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (shift) Redo(); else Undo(); }
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) Redo();
        if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_Delete, false)) DeleteSelectedKey();
        if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_K, false)) {
            if (ctx.Selection.size() > 1) KeySelection(ctx);
            else if (m_SelTrack >= 0) m_SelKey = AddKey(m_SelTrack, m_Time, ctx);
        }
        if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_Space, false) && !ctx.Playing) {
            if (!m_Previewing) BeginPreview(*ctx.Scene);
            m_PreviewPlaying = !m_PreviewPlaying;
            if (m_PreviewPlaying && m_Time >= m_Seq.Length) m_Time = 0.0f;
        }
    }

    DrawMenuBar(ctx);
    DrawToolbar(ctx, dt);
    const bool curves = m_CurveView && m_SelTrack >= 0 && m_SelTrack < (int)m_Seq.Tracks.size()
        && m_Seq.Tracks[m_SelTrack].Kind == SeqTrackKind::Transform;
    const float total = ImGui::GetContentRegionAvail().y;
    // With the curves the properties give up room first (a short dock still shows timeline + curves)
    const float propsH = curves ? std::clamp(total * 0.25f, 60.0f, 150.0f) : 150.0f;
    const float area = std::max(total - propsH, 80.0f);
    const float timelineH = curves ? std::min(std::max(area * 0.35f, 60.0f), std::max(kRulerH + 8.0f + (float)m_Seq.Tracks.size() * kRowH, 60.0f)) : area;
    const float curvesH = curves ? std::max(area - timelineH - ImGui::GetStyle().ItemSpacing.y, 80.0f) : 0.0f;
    ImGui::BeginChild("##timeline", ImVec2(0, timelineH), ImGuiChildFlags_Border,
                      ImGuiWindowFlags_NoScrollWithMouse);
    DrawTimeline(ctx);
    ImGui::EndChild();
    if (curves) {
        ImGui::BeginChild("##curves", ImVec2(0, curvesH), ImGuiChildFlags_Border, ImGuiWindowFlags_NoScrollWithMouse);
        DrawCurves(ctx);
        ImGui::EndChild();
    }
    ImGui::BeginChild("##props", ImVec2(0, 0), ImGuiChildFlags_Border);
    DrawProperties(ctx);
    ImGui::EndChild();
    DrawPopups();

    // One undo step per finished interaction
    if (m_WantCommit && !ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        m_Seq.Sort();
        Commit();
        m_WantCommit = false;
        if (ctx.Scripts && !m_Path.empty())   // what plays in game is what is here
            ctx.Scripts->SetSequenceOverride(m_Path, IsDirty() ? std::make_shared<Sequence>(m_Seq) : nullptr);
    }

    if (m_Previewing) ApplyPreview(*ctx.Scene);
    ImGui::End();
}

void SequenceEditor::DrawMenuBar(const Context& ctx) {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New")) New();
        if (ImGui::BeginMenu("Open")) {
            const auto files = ListFiles();
            if (files.empty()) ImGui::TextDisabled("No sequences in Assets/Sequences");
            for (const auto& f : files) if (ImGui::MenuItem(f.c_str(), nullptr, f == m_Path)) Open(f);
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Save", "Ctrl+S")) { if (!SaveIfNamed()) m_AskSaveAs = true; }
        if (ImGui::MenuItem("Save As...")) m_AskSaveAs = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, m_HistoryPos > 0)) Undo();
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, m_HistoryPos + 1 < (int)m_History.size())) Redo();
        ImGui::Separator();
        if (ImGui::MenuItem("Delete key", "Delete", false, m_SelKey >= 0)) DeleteSelectedKey();
        if (ImGui::MenuItem("Key selected track", "K", false, m_SelTrack >= 0)) m_SelKey = AddKey(m_SelTrack, m_Time, ctx);
        if (ImGui::MenuItem("Key every selected object", "K", false, !ctx.Selection.empty())) KeySelection(ctx);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Track")) {
        for (int k = 0; k < kSeqKinds; k++) {
            std::string label = SeqTrackKindName((SeqTrackKind)k);
            label[0] = (char)std::toupper((unsigned char)label[0]);
            if (ImGui::MenuItem(("Add " + label).c_str())) AddTrack((SeqTrackKind)k, ctx);
        }
        ImGui::EndMenu();
    }
    if (ImGui::GetTime() < m_StatusUntil) ImGui::TextDisabled("%s", m_Status.c_str());
    ImGui::EndMenuBar();
}

void SequenceEditor::DrawToolbar(const Context& ctx, float dt) {
    // Live: a play of this sequence in the running game moves the playhead
    float live = -1.0f;
    if (ctx.Playing && ctx.Scripts && !m_Path.empty()) live = ctx.Scripts->SequenceTime(m_Path);
    if (live >= 0.0f) m_Time = live;

    if (ctx.Playing) {
        ImGui::BeginDisabled(m_Path.empty() || !ctx.Scripts);
        if (ImGui::Button(live >= 0.0f ? "Restart in game" : "Play in game")) {
            ctx.Scripts->StopSequence(m_Path);
            ctx.Scripts->PlaySequence(m_Path, 0.0f);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(m_Path.empty() ? "Save the sequence first" : "Play it through the script engine (sequence.play), with these edits");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(live < 0.0f);
        if (ImGui::Button("Stop")) ctx.Scripts->StopSequence(m_Path);
        ImGui::EndDisabled();
    }
    else {
        bool preview = m_Previewing;
        if (ImGui::Checkbox("Preview", &preview)) { if (preview) BeginPreview(*ctx.Scene); else EndPreview(*ctx.Scene); }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Show the sequence at the playhead in the scene. Turning it off puts everything back.\n"
                              "While previewing, the scene's undo history waits.");
        ImGui::SameLine();
        if (ImGui::Button("|<")) m_Time = 0.0f;
        ImGui::SameLine();
        if (ImGui::Button(m_PreviewPlaying ? "Pause" : "Play", ImVec2(52, 0))) {
            if (!m_Previewing) BeginPreview(*ctx.Scene);
            m_PreviewPlaying = !m_PreviewPlaying;
            if (m_PreviewPlaying && m_Time >= m_Seq.Length) m_Time = 0.0f;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Previewing);
        ImGui::Checkbox("Camera view", &m_CameraView);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Look through the sequence's camera in the Viewport while previewing");
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Curves", &m_CurveView);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The selected transform track's position, rotation, scale and field of view over time,\n"
                          "as they play (eases, the curved path). Drag a key's point up or down to change that value.");
    if (m_PreviewPlaying) {
        m_Time += dt;
        if (m_Time >= m_Seq.Length) { m_Time = m_Seq.Length; m_PreviewPlaying = false; }
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    ImGui::DragFloat("##time", &m_Time, 0.01f, 0.0f, m_Seq.Length, "%.2f s");
    m_Time = std::clamp(m_Time, 0.0f, std::max(m_Seq.Length, 0.0f));
    ImGui::SameLine();
    ImGui::TextUnformatted("of");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    if (ImGui::DragFloat("##length", &m_Seq.Length, 0.05f, 0.1f, 3600.0f, "%.2f s")) { m_Revision++; m_WantCommit = true; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The sequence's length");
    ImGui::SameLine();
    ImGui::BeginDisabled(m_SelTrack < 0 && ctx.Selection.size() < 2);
    if (ImGui::Button("Key (K)")) {
        if (ctx.Selection.size() > 1) KeySelection(ctx);
        else m_SelKey = AddKey(m_SelTrack, m_Time, ctx);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Add or update a key on the selected track at the playhead: a transform track keys its entity where it is now.\n"
                          "With several objects selected, each one's transform track (made if missing)");
    ImGui::EndDisabled();
    if (ctx.Playing) {
        ImGui::SameLine();
        if (m_RecordId) {
            const float t = ctx.Scripts ? ctx.Scripts->RecordingTime(m_RecordId) : -1.0f;
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.15f, 0.15f, 1.0f));
            char label[48];
            std::snprintf(label, sizeof(label), "Stop recording (%.1f s)", std::max(t, 0.0f));
            if (ImGui::Button(label) && ctx.Scripts) FinishRecording(*ctx.Scripts);
            ImGui::PopStyleColor();
            if (t >= 0.0f) m_Time = m_RecordStart + t;
        }
        else {
            ImGui::BeginDisabled(!ctx.Scripts || (ctx.Selection.empty() && m_SelTrack < 0));
            if (ImGui::Button("Record")) StartRecording(ctx);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Record the selected objects (else the selected track's) as they move in the game, from the playhead on.\n"
                                  "Stopping (or stopping Play) puts the keys in: each object's transform track, thinned to 1 cm / 0.5 degrees");
            ImGui::EndDisabled();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("+ Track")) ImGui::OpenPopup("##addtrack");
    if (ImGui::BeginPopup("##addtrack")) {
        for (int k = 0; k < kSeqKinds; k++) {
            std::string label = SeqTrackKindName((SeqTrackKind)k);
            label[0] = (char)std::toupper((unsigned char)label[0]);
            if (ImGui::MenuItem(label.c_str())) AddTrack((SeqTrackKind)k, ctx);
        }
        ImGui::EndPopup();
    }
}

void SequenceEditor::DrawTimeline(const Context& ctx) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float rows = (float)m_Seq.Tracks.size();
    const float tlX = origin.x + kHeaderW;                       // the timeline's left edge
    const float tlW = std::max(avail.x - kHeaderW, 50.0f);
    const float bottom = origin.y + std::max(avail.y, kRulerH + rows * kRowH);
    auto toX = [&](float t) { return tlX + (t - m_ViewStart) * m_PxPerSec; };
    auto toT = [&](float x) { return m_ViewStart + (x - tlX) / m_PxPerSec; };
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool hovered = ImGui::IsWindowHovered();

    // Zoom (wheel about the pointer) and pan (middle / right drag)
    if (hovered && mouse.x > tlX) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) {
            const float t = toT(mouse.x);
            m_PxPerSec = std::clamp(m_PxPerSec * std::pow(1.15f, wheel), 5.0f, 2000.0f);
            m_ViewStart = t - (mouse.x - tlX) / m_PxPerSec;
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Right))
            m_ViewStart -= ImGui::GetIO().MouseDelta.x / m_PxPerSec;
    }
    m_ViewStart = std::max(m_ViewStart, -1.0f);

    // Background, the sequence's span
    dl->AddRectFilled(ImVec2(tlX, origin.y), ImVec2(tlX + tlW, bottom), IM_COL32(28, 30, 34, 255));
    dl->AddRectFilled(ImVec2(std::max(toX(0.0f), tlX), origin.y + kRulerH), ImVec2(std::min(toX(m_Seq.Length), tlX + tlW), bottom),
                      IM_COL32(36, 39, 45, 255));
    dl->PushClipRect(ImVec2(tlX, origin.y), ImVec2(tlX + tlW, bottom), true);

    // Ruler: a tick spacing about 60 px apart
    const float steps[] = { 0.1f, 0.2f, 0.5f, 1, 2, 5, 10, 20, 30, 60, 120, 300 };
    float step = steps[0];
    for (float s : steps) { step = s; if (s * m_PxPerSec >= 60.0f) break; }
    dl->AddRectFilled(ImVec2(tlX, origin.y), ImVec2(tlX + tlW, origin.y + kRulerH), IM_COL32(45, 48, 55, 255));
    for (float t = std::floor(m_ViewStart / step) * step; toX(t) < tlX + tlW; t += step) {
        const float x = toX(t);
        dl->AddLine(ImVec2(x, origin.y + kRulerH - 8), ImVec2(x, origin.y + kRulerH), IM_COL32(150, 150, 150, 255));
        dl->AddLine(ImVec2(x, origin.y + kRulerH), ImVec2(x, bottom), IM_COL32(255, 255, 255, 14));
        char s[16];
        std::snprintf(s, sizeof(s), step < 1.0f ? "%.1f" : "%.0f", t);
        dl->AddText(ImVec2(x + 3, origin.y + 3), IM_COL32(190, 190, 190, 255), s);
        for (int i = 1; i < 5; i++) {
            const float xs = toX(t + step * i / 5.0f);
            dl->AddLine(ImVec2(xs, origin.y + kRulerH - 4), ImVec2(xs, origin.y + kRulerH), IM_COL32(110, 110, 110, 255));
        }
    }

    // Track rows and keys
    int hitTrack = -1, hitKey = -1;
    for (int ti = 0; ti < (int)m_Seq.Tracks.size(); ti++) {
        const SeqTrack& tr = m_Seq.Tracks[ti];
        const float y0 = origin.y + kRulerH + ti * kRowH, yc = y0 + kRowH * 0.5f;
        if (ti == m_SelTrack) dl->AddRectFilled(ImVec2(tlX, y0), ImVec2(tlX + tlW, y0 + kRowH), IM_COL32(255, 255, 255, 12));
        dl->AddLine(ImVec2(tlX, y0 + kRowH), ImVec2(tlX + tlW, y0 + kRowH), IM_COL32(0, 0, 0, 90));
        const ImU32 col = tr.Muted ? IM_COL32(110, 110, 110, 255) : KindColor(tr.Kind);
        // transform: a line joining the keys
        if (tr.Kind == SeqTrackKind::Transform && tr.Keys.size() > 1)
            dl->AddLine(ImVec2(toX(tr.Keys.front().Time), yc), ImVec2(toX(tr.Keys.back().Time), yc), (col & 0x00FFFFFF) | 0x50000000, 2.0f);
        // sequence: a bar for each sub-sequence, while it plays (to the next key, or its end when it doesn't loop)
        if (tr.Kind == SeqTrackKind::Sub)
            for (size_t ki = 0; ki < tr.Keys.size(); ki++) {
                const SeqKey& k = tr.Keys[ki];
                float end = ki + 1 < tr.Keys.size() ? tr.Keys[ki + 1].Time : std::max(m_Seq.Length, k.Time);
                if (auto sub = LoadSub(k.Text); sub && !k.Flag && k.Value > 0.0f)
                    end = std::min(end, k.Time + std::max(sub->Length - k.Start, 0.0f) / k.Value);
                dl->AddRectFilled(ImVec2(toX(k.Time), y0 + 4), ImVec2(std::max(toX(end), toX(k.Time) + 2.0f), y0 + kRowH - 4),
                    (col & 0x00FFFFFF) | 0x40000000, 3.0f);
            }
        for (int ki = 0; ki < (int)tr.Keys.size(); ki++) {
            const float x = toX(tr.Keys[ki].Time);
            const float r = 6.0f;
            const bool sel = ti == m_SelTrack && ki == m_SelKey;
            const ImVec2 pts[4] = { { x, yc - r }, { x + r, yc }, { x, yc + r }, { x - r, yc } };
            dl->AddConvexPolyFilled(pts, 4, sel ? IM_COL32(255, 255, 255, 255) : col);
            dl->AddPolyline(pts, 4, IM_COL32(0, 0, 0, 200), ImDrawFlags_Closed, 1.0f);
            if (tr.Kind != SeqTrackKind::Transform && !tr.Keys[ki].Text.empty() && m_PxPerSec > 40.0f)
                dl->AddText(ImVec2(x + r + 3, y0 + 4), IM_COL32(200, 200, 200, 200),
                    tr.Kind == SeqTrackKind::Sub ? fs::path(tr.Keys[ki].Text).stem().string().c_str() : tr.Keys[ki].Text.c_str());
            if (std::fabs(mouse.x - x) <= r + 1 && std::fabs(mouse.y - yc) <= r + 1) { hitTrack = ti; hitKey = ki; }
        }
    }

    // The playhead
    const float px = toX(m_Time);
    dl->AddLine(ImVec2(px, origin.y), ImVec2(px, bottom), IM_COL32(255, 80, 70, 255), 1.5f);
    dl->AddTriangleFilled(ImVec2(px - 6, origin.y), ImVec2(px + 6, origin.y), ImVec2(px, origin.y + 9), IM_COL32(255, 80, 70, 255));
    dl->PopClipRect();

    // Interaction on the timeline
    const bool inTimeline = hovered && mouse.x >= tlX && mouse.x < tlX + tlW && mouse.y >= origin.y && mouse.y < bottom;
    const bool inRuler = inTimeline && mouse.y < origin.y + kRulerH;
    const int rowAt = inTimeline && !inRuler ? (int)((mouse.y - origin.y - kRulerH) / kRowH) : -1;
    if (inTimeline && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (inRuler) m_Scrubbing = true;
        else if (hitKey >= 0) {
            m_SelTrack = hitTrack; m_SelKey = hitKey;
            m_DragTrack = hitTrack; m_DragKey = hitKey;
            m_DragGrab = toT(mouse.x) - m_Seq.Tracks[hitTrack].Keys[hitKey].Time;
        }
        else if (rowAt >= 0 && rowAt < (int)m_Seq.Tracks.size()) { m_SelTrack = rowAt; m_SelKey = -1; }
    }
    if (inTimeline && !inRuler && hitKey < 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
        rowAt >= 0 && rowAt < (int)m_Seq.Tracks.size()) {
        m_SelTrack = rowAt;
        m_SelKey = AddKey(rowAt, Snap(toT(mouse.x)), ctx);
    }
    if (m_Scrubbing) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) m_Scrubbing = false;
        else if (!ctx.Playing) { m_Time = std::clamp(Snap(toT(mouse.x)), 0.0f, m_Seq.Length); m_PreviewPlaying = false; }
    }
    if (m_DragKey >= 0) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            // Re-sort, keeping the selection on the moved key
            if (m_DragTrack < (int)m_Seq.Tracks.size()) {
                auto& keys = m_Seq.Tracks[m_DragTrack].Keys;
                const float t = keys[m_DragKey].Time;
                const SeqKey moved = keys[m_DragKey];
                m_Seq.Tracks[m_DragTrack].Sort();
                for (int i = 0; i < (int)keys.size(); i++)
                    if (keys[i].Time == t && keys[i].Text == moved.Text && keys[i].Position == moved.Position) { m_SelKey = i; break; }
                if (t > m_Seq.Length) m_Seq.Length = t;
            }
            m_DragKey = m_DragTrack = -1;
        }
        else if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f) && m_DragTrack < (int)m_Seq.Tracks.size()) {
            float& kt = m_Seq.Tracks[m_DragTrack].Keys[m_DragKey].Time;
            const float t = Snap(toT(mouse.x) - m_DragGrab);
            if (t != kt) { kt = t; m_Revision++; m_WantCommit = true; }
            ImGui::SetTooltip("%.2f s", kt);
        }
    }
    if (hitKey >= 0 && m_DragKey < 0) {
        const SeqKey& k = m_Seq.Tracks[hitTrack].Keys[hitKey];
        ImGui::SetTooltip("%.2f s%s%s", k.Time, k.Text.empty() ? "" : "  ", k.Text.c_str());
    }

    // Track headers (widgets) on the left
    for (int ti = 0; ti < (int)m_Seq.Tracks.size(); ti++) {
        SeqTrack& tr = m_Seq.Tracks[ti];
        ImGui::PushID(ti);
        const float y0 = origin.y + kRulerH + ti * kRowH;
        dl->AddRectFilled(ImVec2(origin.x, y0 + 3), ImVec2(origin.x + 4, y0 + kRowH - 3), KindColor(tr.Kind));
        ImGui::SetCursorScreenPos(ImVec2(origin.x + 8, y0 + 2));
        bool on = !tr.Muted;
        if (ImGui::Checkbox("##on", &on)) { tr.Muted = !on; m_Revision++; m_WantCommit = true; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Track on / off");
        ImGui::SameLine();
        if (ImGui::Selectable(tr.Label().c_str(), ti == m_SelTrack, 0, ImVec2(kHeaderW - 40, kRowH - 4))) { m_SelTrack = ti; m_SelKey = -1; }
        if (ImGui::BeginPopupContextItem("##trackmenu")) {
            if (ImGui::MenuItem("Move up", nullptr, false, ti > 0)) { std::swap(m_Seq.Tracks[ti], m_Seq.Tracks[ti - 1]); m_SelTrack = ti - 1; m_Revision++; m_WantCommit = true; }
            if (ImGui::MenuItem("Move down", nullptr, false, ti + 1 < (int)m_Seq.Tracks.size())) { std::swap(m_Seq.Tracks[ti], m_Seq.Tracks[ti + 1]); m_SelTrack = ti + 1; m_Revision++; m_WantCommit = true; }
            if (ImGui::MenuItem("Duplicate")) { m_Seq.Tracks.insert(m_Seq.Tracks.begin() + ti + 1, tr); m_Revision++; m_WantCommit = true; }
            if (ImGui::MenuItem("Delete")) {
                m_Seq.Tracks.erase(m_Seq.Tracks.begin() + ti);
                m_SelTrack = -1; m_SelKey = -1;
                m_Revision++; m_WantCommit = true;
                ImGui::EndPopup();
                ImGui::PopID();
                break;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (m_Seq.Tracks.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(origin.x + 8, origin.y + kRulerH + 6));
        ImGui::TextDisabled("No tracks: + Track, or Track > Add...");
    }
    ImGui::SetCursorScreenPos(ImVec2(origin.x, bottom));
    ImGui::Dummy(ImVec2(1, 1));
}

void SequenceEditor::DrawProperties(const Context& ctx) {
    if (m_SelTrack < 0 || m_SelTrack >= (int)m_Seq.Tracks.size()) {
        ImGui::TextDisabled("Select a track or a key. Double-click a row to add a key; K keys the selected track at the playhead.");
        return;
    }
    SeqTrack& tr = m_Seq.Tracks[m_SelTrack];
    bool changed = false;
    ImGui::PushItemWidth(220);
    if (ImGui::BeginTable("##props", 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextColumn();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(KindColor(tr.Kind)), "%s track", SeqTrackKindName(tr.Kind));
        changed |= InputString("Label", tr.Name);
        if (SeqTrackHasTarget(tr.Kind)) {
            changed |= EntityCombo("Target", tr.Target, ctx);
            if (!tr.Target.empty() && SeqResolveByName(*ctx.Scene)(tr.Target) == entt::null)
                ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "No entity named %s here (a script may bind it)", tr.Target.c_str());
        }
        if (tr.Kind == SeqTrackKind::Transform) {
            changed |= ImGui::Checkbox("Curved path", &tr.Spline);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Positions follow a smooth curve through the keys (off: straight lines)");
        }
        bool on = !tr.Muted;
        if (ImGui::Checkbox("Enabled", &on)) { tr.Muted = !on; changed = true; }

        ImGui::TableNextColumn();
        if (m_SelKey >= 0 && m_SelKey < (int)tr.Keys.size()) {
            SeqKey& k = tr.Keys[m_SelKey];
            ImGui::Text("Key %d of %d", m_SelKey + 1, (int)tr.Keys.size());
            if (ImGui::DragFloat("Time", &k.Time, 0.01f, 0.0f, 3600.0f, "%.2f s")) { k.Time = std::max(k.Time, 0.0f); changed = true; }
            switch (tr.Kind) {
            case SeqTrackKind::Transform: {
                changed |= ImGui::DragFloat3("Position", &k.Position.x, 0.05f);
                changed |= ImGui::DragFloat3("Rotation", &k.Rotation.x, 0.5f);
                changed |= ImGui::DragFloat3("Scale", &k.Scale.x, 0.01f);
                changed |= ImGui::DragFloat("Field of view", &k.Fov, 0.2f, 0.0f, 170.0f, k.Fov > 0.0f ? "%.1f" : "unchanged");
                int e = (int)k.Ease;
                if (ImGui::Combo("Ease to next", &e, "Linear\0Smooth\0Step\0In\0Out\0Bezier\0")) { k.Ease = (SeqEase)e; changed = true; }
                if (ImGui::TreeNode("Per value")) {   // each value's own ease (else the key's)
                    static const char* kLabels[] = { "Position", "Rotation", "Scale", "Field of view" };
                    for (int v = 0; v < kSeqValues; v++) {
                        int ev = k.Eases[v] + 1;
                        if (ImGui::Combo(kLabels[v], &ev, "As the key\0Linear\0Smooth\0Step\0In\0Out\0Bezier\0")) { k.Eases[v] = (int8_t)(ev - 1); changed = true; }
                    }
                    ImGui::TreePop();
                }
                bool bez = false;
                for (int v = 0; v < kSeqValues; v++) bez = bez || k.EaseOf((SeqValue)v) == SeqEase::Bezier;
                if (bez) changed |= BezierEditor(k.Bezier);
                if (ImGui::Button("Set from target")) { FillKey(tr, k, ctx, false); changed = true; }
                break;
            }
            case SeqTrackKind::Camera:
                changed |= EntityCombo("Camera", k.Text, ctx, true);
                break;
            case SeqTrackKind::Animation: {
                const entt::entity t = SeqResolveByName(*ctx.Scene)(tr.Target);
                const auto clips = t != entt::null && ctx.ClipsOf ? ctx.ClipsOf(t) : std::vector<std::string>{};
                if (!clips.empty()) {
                    if (ImGui::BeginCombo("Clip", k.Text.c_str())) {
                        for (const auto& c : clips) if (ImGui::Selectable(c.c_str(), c == k.Text)) { k.Text = c; changed = true; }
                        ImGui::EndCombo();
                    }
                }
                else changed |= InputString("Clip / state", k.Text);
                changed |= ImGui::DragFloat("Blend", &k.Blend, 0.01f, 0.0f, 5.0f, "%.2f s");
                changed |= ImGui::DragFloat("Speed", &k.Value, 0.01f, 0.0f, 10.0f);
                changed |= ImGui::Checkbox("Loop", &k.Flag);
                break;
            }
            case SeqTrackKind::Audio:
                changed |= InputString("Sound", k.Text);
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MDB_ASSET")) { k.Text = std::string((const char*)p->Data); changed = true; }
                    ImGui::EndDragDropTarget();
                }
                changed |= ImGui::DragFloat("Volume", &k.Value, 0.01f, 0.0f, 4.0f);
                if (ImGui::BeginCombo("Bus", k.Bus.c_str())) {
                    for (const char* b : { "sfx", "music", "voice", "ui", "ambience" })
                        if (ImGui::Selectable(b, k.Bus == b)) { k.Bus = b; changed = true; }
                    ImGui::EndCombo();
                }
                changed |= EntityCombo("Play at", k.At, ctx);
                break;
            case SeqTrackKind::Event: {
                changed |= InputString("Event", k.Text);
                std::string data = k.Data.is_object() && !k.Data.empty() ? k.Data.dump() : "";
                if (InputString("Data (JSON)", data)) {
                    try { k.Data = data.empty() ? json::object() : json::parse(data); if (!k.Data.is_object()) k.Data = json::object(); changed = true; }
                    catch (...) {}
                }
                break;
            }
            case SeqTrackKind::Visibility:
                changed |= ImGui::Checkbox("Visible", &k.Flag);
                break;
            case SeqTrackKind::Sub: {
                if (ImGui::BeginCombo("Sequence", k.Text.empty() ? "(none)" : k.Text.c_str())) {
                    for (const auto& f : ListFiles())
                        if (f != m_Path && ImGui::Selectable(f.c_str(), f == k.Text)) { k.Text = f; changed = true; }
                    ImGui::EndCombo();
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MDB_ASSET")) {
                        const std::string f((const char*)p->Data);
                        if (f != m_Path && f.rfind("Sequences/", 0) == 0) { k.Text = f; changed = true; }
                    }
                    ImGui::EndDragDropTarget();
                }
                auto sub = LoadSub(k.Text);
                if (!k.Text.empty() && !sub) ImGui::TextColored(ImVec4(1, 0.5f, 0.3f, 1), "Can't read it");
                else if (sub) ImGui::TextDisabled("%.2f s long, %d tracks", sub->Length, (int)sub->Tracks.size());
                if (ImGui::DragFloat("Start at", &k.Start, 0.01f, 0.0f, 3600.0f, "%.2f s")) { k.Start = std::max(k.Start, 0.0f); changed = true; }
                if (ImGui::DragFloat("Speed", &k.Value, 0.01f, 0.0f, 10.0f)) { k.Value = std::max(k.Value, 0.0f); changed = true; }
                changed |= ImGui::Checkbox("Loop", &k.Flag);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Off: it holds its last moment until the next key");
                std::string data = k.Data.is_object() && !k.Data.empty() ? k.Data.dump() : "";
                if (InputString("Bindings (JSON)", data)) {
                    try { k.Data = data.empty() ? json::object() : json::parse(data); if (!k.Data.is_object()) k.Data = json::object(); changed = true; }
                    catch (...) {}
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("{ \"name in it\": \"name here\" }: the sub-sequence moves these entities instead");
                if (sub && ImGui::Button("Open it")) Open(k.Text);
                break;
            }
            }
            if (ImGui::Button("Delete key")) DeleteSelectedKey();
        }
        else ImGui::TextDisabled("No key selected (%d keys)", (int)tr.Keys.size());
        ImGui::EndTable();
    }
    ImGui::PopItemWidth();
    if (changed) { m_Revision++; m_WantCommit = true; }
}

void SequenceEditor::DrawPopups() {
    if (m_AskUnsaved) { ImGui::OpenPopup("Unsaved sequence"); m_AskUnsaved = false; }
    if (ImGui::BeginPopupModal("Unsaved sequence", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s has unsaved changes.", m_Path.empty() ? "This sequence" : m_Path.c_str());
        auto proceed = [&]() {
            m_SavedText = Text();   // treated as handled
            if (m_PendingNew) New(); else Load(m_PendingOpen);
            m_PendingOpen.clear();
            m_PendingNew = false;
            ImGui::CloseCurrentPopup();
        };
        if (!m_Path.empty() && ImGui::Button("Save", ImVec2(100, 0)) && SaveTo(m_Path)) proceed();
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(100, 0))) proceed();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) { m_PendingOpen.clear(); m_PendingNew = false; ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    if (m_AskSaveAs) {
        ImGui::OpenPopup("Save sequence as");
        m_AskSaveAs = false;
        std::snprintf(m_SaveAsName, sizeof(m_SaveAsName), "%s", m_Path.empty() ? "sequence" : fs::path(m_Path).stem().string().c_str());
    }
    if (ImGui::BeginPopupModal("Save sequence as", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Assets/Sequences/");
        ImGui::SameLine(0, 0);
        ImGui::SetNextItemWidth(180);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputText("##name", m_SaveAsName, sizeof(m_SaveAsName), ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine(0, 0);
        ImGui::TextUnformatted(".json");
        const std::string path = std::string("Sequences/") + m_SaveAsName + ".json";
        if (fs::exists(m_AssetDir + path) && path != m_Path) ImGui::TextColored(ImVec4(1, 0.7f, 0.2f, 1), "A sequence with this name exists: it will be replaced");
        ImGui::BeginDisabled(m_SaveAsName[0] == '\0');
        if ((ImGui::Button("Save", ImVec2(100, 0)) || enter) && m_SaveAsName[0] && SaveTo(path)) ImGui::CloseCurrentPopup();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ---------------------------------------------------------------- curves
namespace {
    const char* kChannelNames[SequenceEditor::kCurveChannels] = {
        "Position X", "Position Y", "Position Z", "Rotation X", "Rotation Y", "Rotation Z", "Scale X", "Scale Y", "Scale Z", "Field of view" };
    ImU32 ChannelColor(int c, int alpha = 255) {
        const int axis = c < 9 ? c % 3 : 3, group = c / 3;
        static const int rgb[4][3] = { { 235, 85, 80 }, { 110, 210, 90 }, { 90, 150, 245 }, { 230, 200, 90 } };
        const float k = group == 0 ? 1.0f : group == 1 ? 0.75f : 0.55f;
        auto ch = [&](int v) { return (int)(v * k + 255 * (1.0f - k) * 0.25f); };
        return IM_COL32(ch(rgb[axis][0]), ch(rgb[axis][1]), ch(rgb[axis][2]), alpha);
    }
}

float& SequenceEditor::KeyChannel(SeqKey& k, int c) {
    if (c < 3) return k.Position[c];
    if (c < 6) return k.Rotation[c - 3];
    if (c < 9) return k.Scale[c - 6];
    return k.Fov;
}

float SequenceEditor::CurveValue(const SeqTrack& tr, float t, int c, float nearValue) {
    SeqPose p;
    if (!SampleTransformTrack(tr, t, p)) return 0.0f;
    if (c < 3) return p.Position[c];
    if (c < 9 && c >= 6) return p.Scale[c - 6];
    if (c == 9) return p.Fov;
    glm::vec3 nearE = tr.Keys.front().Rotation;
    nearE[c - 3] = nearValue;
    return CurveRotation(tr, t, nearE)[c - 3];
}

glm::vec3 SequenceEditor::CurveRotation(const SeqTrack& tr, float t, const glm::vec3& nearE) {
    SeqPose p;
    if (!SampleTransformTrack(tr, t, p)) return glm::vec3(0.0f);
    // A turn has two Euler triples (x, y, z) and (x + 180, 180 - y, z + 180), each also +- whole turns: the one nearest the
    // last sample, so the lines don't jump at +-180 or when y passes 90
    const glm::vec3 a = glm::degrees(Scene::EulerFromQuat(p.Rotation));
    const glm::vec3 b(a.x + 180.0f, 180.0f - a.y, a.z + 180.0f);
    auto unwrap = [&](glm::vec3 e) {
        for (int i = 0; i < 3; i++) e[i] += 360.0f * std::round((nearE[i] - e[i]) / 360.0f);
        return e;
    };
    const glm::vec3 ua = unwrap(a), ub = unwrap(b);
    auto dist = [&](const glm::vec3& e) { return std::fabs(e.x - nearE.x) + std::fabs(e.y - nearE.y) + std::fabs(e.z - nearE.z); };
    return dist(ua) <= dist(ub) ? ua : ub;
}

bool SequenceEditor::SetKeyChannel(int track, int key, int channel, float value) {
    if (track < 0 || track >= (int)m_Seq.Tracks.size() || channel < 0 || channel >= kCurveChannels) return false;
    SeqTrack& tr = m_Seq.Tracks[track];
    if (tr.Kind != SeqTrackKind::Transform || key < 0 || key >= (int)tr.Keys.size()) return false;
    KeyChannel(tr.Keys[key], channel) = value;
    m_Revision++;
    Commit();
    return true;
}

void SequenceEditor::DrawCurves(const Context& ctx) {
    (void)ctx;
    SeqTrack& tr = m_Seq.Tracks[m_SelTrack];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float tlX = origin.x + kHeaderW, tlW = std::max(avail.x - kHeaderW, 50.0f);
    const float top = origin.y + 6.0f, bottom = origin.y + avail.y - 6.0f, h = std::max(bottom - top, 20.0f);
    auto toX = [&](float t) { return tlX + (t - m_ViewStart) * m_PxPerSec; };
    auto toT = [&](float x) { return m_ViewStart + (x - tlX) / m_PxPerSec; };
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool hovered = ImGui::IsWindowHovered();

    // Channel switches on the left (colour = the line's)
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 6, origin.y + 4));
    ImGui::BeginGroup();
    ImGui::TextDisabled("%s", tr.Label().c_str());
    static const char* kGroups[] = { "Position", "Rotation", "Scale" };
    for (int c = 0; c < kCurveChannels; c++) {
        ImGui::PushID(c);
        if (c < 9 && c % 3 == 0) { ImGui::AlignTextToFramePadding(); ImGui::TextUnformatted(kGroups[c / 3]); ImGui::SameLine(80.0f); }
        ImGui::PushStyleColor(ImGuiCol_CheckMark, ChannelColor(c));
        ImGui::Checkbox(c < 9 ? (c % 3 == 0 ? "X" : c % 3 == 1 ? "Y" : "Z") : "Field of view", &m_CurveOn[c]);
        ImGui::PopStyleColor();
        ImGui::PopID();
        if (c < 9 && c % 3 != 2) ImGui::SameLine();
    }
    if (ImGui::SmallButton("Position")) for (int c = 0; c < kCurveChannels; c++) m_CurveOn[c] = c < 3;
    ImGui::SameLine();
    if (ImGui::SmallButton("Rotation")) for (int c = 0; c < kCurveChannels; c++) m_CurveOn[c] = c >= 3 && c < 6;
    ImGui::SameLine();
    if (ImGui::SmallButton("All")) for (bool& on : m_CurveOn) on = true;
    ImGui::EndGroup();

    // Zoom and pan in time, as the timeline above (they share the view)
    if (hovered && mouse.x > tlX) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) {
            const float t = toT(mouse.x);
            m_PxPerSec = std::clamp(m_PxPerSec * std::pow(1.15f, wheel), 5.0f, 2000.0f);
            m_ViewStart = t - (mouse.x - tlX) / m_PxPerSec;
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Right))
            m_ViewStart -= ImGui::GetIO().MouseDelta.x / m_PxPerSec;
    }

    // Sample every visible channel (2 px apart); fit the value range unless a key is being dragged
    const int n = std::max(2, (int)(tlW / 2.0f));
    std::vector<float> samples[kCurveChannels];
    float lo = 1e30f, hi = -1e30f;
    for (int c = 0; c < kCurveChannels; c++) {
        if (!m_CurveOn[c] || tr.Keys.empty()) continue;
        if (c == 9 && std::none_of(tr.Keys.begin(), tr.Keys.end(), [](const SeqKey& k) { return k.Fov > 0.0f; })) continue;
        samples[c].resize(n + 1);
        glm::vec3 prevE = tr.Keys.front().Rotation;     // rotations: the triple, unwrapped as a whole
        for (int i = 0; i <= n; i++) {
            const float t = toT(tlX + tlW * i / n);
            float v;
            if (c >= 3 && c < 6) { prevE = CurveRotation(tr, t, prevE); v = prevE[c - 3]; }
            else v = CurveValue(tr, t, c, 0.0f);
            samples[c][i] = v;
            lo = std::min(lo, v); hi = std::max(hi, v);
        }
        for (const SeqKey& k : tr.Keys) {
            const float v = KeyChannel(const_cast<SeqKey&>(k), c);
            lo = std::min(lo, v); hi = std::max(hi, v);
        }
    }
    if (m_CurveDragKey < 0 && lo <= hi) {
        const float pad = std::max((hi - lo) * 0.1f, 0.05f);
        m_CurveMin = lo - pad;
        m_CurveMax = hi + pad;
    }
    const float span = std::max(m_CurveMax - m_CurveMin, 1e-4f);
    auto toY = [&](float v) { return bottom - (v - m_CurveMin) / span * h; };
    auto toV = [&](float y) { return m_CurveMin + (bottom - y) / h * span; };

    dl->AddRectFilled(ImVec2(tlX, origin.y), ImVec2(tlX + tlW, origin.y + avail.y), IM_COL32(26, 28, 32, 255));
    dl->PushClipRect(ImVec2(tlX, origin.y), ImVec2(tlX + tlW, origin.y + avail.y), true);
    // Value grid lines about 40 px apart, with their values
    {
        const float raw = span * 40.0f / h, mag = std::pow(10.0f, std::floor(std::log10(raw)));
        const float step = raw / mag < 2 ? 2 * mag : raw / mag < 5 ? 5 * mag : 10 * mag;
        for (float v = std::ceil(m_CurveMin / step) * step; v <= m_CurveMax; v += step) {
            const float y = toY(v);
            dl->AddLine(ImVec2(tlX, y), ImVec2(tlX + tlW, y), std::fabs(v) < step * 0.01f ? IM_COL32(255, 255, 255, 50) : IM_COL32(255, 255, 255, 14));
            char s[24];
            std::snprintf(s, sizeof(s), "%g", std::fabs(v) < step * 0.01f ? 0.0f : v);
            dl->AddText(ImVec2(tlX + 3, y - 14), IM_COL32(150, 150, 150, 200), s);
        }
    }
    // The sequence's span, the playhead
    dl->AddLine(ImVec2(toX(0.0f), origin.y), ImVec2(toX(0.0f), origin.y + avail.y), IM_COL32(255, 255, 255, 40));
    dl->AddLine(ImVec2(toX(m_Seq.Length), origin.y), ImVec2(toX(m_Seq.Length), origin.y + avail.y), IM_COL32(255, 255, 255, 40));
    // Lines, then the keys' points on them
    int hitKey = -1, hitChannel = -1;
    float best = 7.0f;
    for (int c = 0; c < kCurveChannels; c++) {
        if (samples[c].empty()) continue;
        std::vector<ImVec2> pts(samples[c].size());
        for (int i = 0; i <= n; i++) pts[i] = ImVec2(tlX + tlW * i / n, toY(samples[c][i]));
        dl->AddPolyline(pts.data(), (int)pts.size(), ChannelColor(c, 220), 0, c < 3 ? 2.0f : 1.5f);
        for (int ki = 0; ki < (int)tr.Keys.size(); ki++) {
            const ImVec2 p(toX(tr.Keys[ki].Time), toY(KeyChannel(tr.Keys[ki], c)));
            const bool sel = ki == m_SelKey;
            dl->AddCircleFilled(p, sel ? 5.5f : 4.5f, sel ? IM_COL32(255, 255, 255, 255) : ChannelColor(c));
            dl->AddCircle(p, sel ? 5.5f : 4.5f, IM_COL32(0, 0, 0, 220));
            const float d = std::hypot(mouse.x - p.x, mouse.y - p.y);
            if (hovered && d < best) { best = d; hitKey = ki; hitChannel = c; }
        }
    }
    const float px = toX(m_Time);
    dl->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + avail.y), IM_COL32(255, 80, 70, 200), 1.5f);
    dl->PopClipRect();
    if (lo > hi) {
        dl->AddText(ImVec2(tlX + 10, origin.y + 10), IM_COL32(160, 160, 160, 255),
            tr.Keys.empty() ? "No keys yet: K keys the target at the playhead" : "Switch a channel on, on the left");
    }

    // Dragging a key's point: its value (Ctrl: 0.1 steps, 1 degree for rotation)
    if (hitKey >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && mouse.x > tlX) {
        m_SelKey = hitKey;
        m_CurveDragKey = hitKey;
        m_CurveDragChannel = hitChannel;
    }
    if (m_CurveDragKey >= 0) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || m_CurveDragKey >= (int)tr.Keys.size()) { m_CurveDragKey = -1; }
        else if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0f)) {
            float v = toV(mouse.y);
            if (ImGui::GetIO().KeyCtrl) { const float q = m_CurveDragChannel >= 3 && m_CurveDragChannel < 6 ? 1.0f : 0.1f; v = std::round(v / q) * q; }
            if (m_CurveDragChannel >= 6 && m_CurveDragChannel < 9) v = std::max(v, 0.001f);
            if (m_CurveDragChannel == 9) v = std::clamp(v, 1.0f, 170.0f);
            float& kv = KeyChannel(tr.Keys[m_CurveDragKey], m_CurveDragChannel);
            if (kv != v) { kv = v; m_Revision++; m_WantCommit = true; }
            ImGui::SetTooltip("%s  %.3f", kChannelNames[m_CurveDragChannel], kv);
        }
    }
    else if (hitKey >= 0)
        ImGui::SetTooltip("%s  %.3f at %.2f s (drag up or down)", kChannelNames[hitChannel], KeyChannel(tr.Keys[hitKey], hitChannel), tr.Keys[hitKey].Time);
    else if (hovered && mouse.x > tlX && mouse.x < tlX + tlW && mouse.y > top && mouse.y < bottom)
        ImGui::SetTooltip("%.2f s  %.3f", toT(mouse.x), toV(mouse.y));
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + avail.y));
    ImGui::Dummy(ImVec2(1, 1));
}
