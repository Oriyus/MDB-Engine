#include "AnimGraphEditor.h"
#include "EditorWidgets.h"
#include "Scene/Components.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <functional>
#include <set>

namespace fs = std::filesystem;
using json = nlohmann::json;
using namespace Engine;

namespace {
    // Sizes in canvas units (pixels at zoom 1)
    constexpr float kNodeW = 200.0f, kHeaderH = 26.0f, kPinR = 6.0f, kPillW = 120.0f, kPillH = 30.0f, kBarH = 8.0f;

    ImVec2 Add(ImVec2 a, ImVec2 b) { return ImVec2(a.x + b.x, a.y + b.y); }
    ImVec2 Sub(ImVec2 a, ImVec2 b) { return ImVec2(a.x - b.x, a.y - b.y); }
    ImVec2 Mul(ImVec2 a, float s) { return ImVec2(a.x * s, a.y * s); }
    float Len(ImVec2 a) { return std::sqrt(a.x * a.x + a.y * a.y); }
    bool Inside(ImVec2 p, ImVec2 mn, ImVec2 mx) { return p.x >= mn.x && p.y >= mn.y && p.x <= mx.x && p.y <= mx.y; }
    ImVec2 V(glm::vec2 v) { return ImVec2(v.x, v.y); }
    glm::vec2 G(ImVec2 v) { return glm::vec2(v.x, v.y); }

    float SegmentDistance(ImVec2 p, ImVec2 a, ImVec2 b) {
        const ImVec2 ab = Sub(b, a), ap = Sub(p, a);
        const float l2 = ab.x * ab.x + ab.y * ab.y;
        const float t = l2 > 0.0f ? std::clamp((ap.x * ab.x + ap.y * ab.y) / l2, 0.0f, 1.0f) : 0.0f;
        return Len(Sub(p, Add(a, Mul(ab, t))));
    }
    // Where the ray from a box's centre towards `toward` leaves the box
    ImVec2 EdgePoint(ImVec2 mn, ImVec2 mx, ImVec2 toward) {
        const ImVec2 c((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
        const ImVec2 d = Sub(toward, c);
        const float hx = (mx.x - mn.x) * 0.5f, hy = (mx.y - mn.y) * 0.5f;
        float t = 1e9f;
        if (std::abs(d.x) > 1e-4f) t = std::min(t, hx / std::abs(d.x));
        if (std::abs(d.y) > 1e-4f) t = std::min(t, hy / std::abs(d.y));
        if (t > 1e8f) return c;
        return Add(c, Mul(d, t));
    }

    int ResizeCallback(ImGuiInputTextCallbackData* d) {
        if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* s = static_cast<std::string*>(d->UserData);
            s->resize(d->BufTextLen);
            d->Buf = s->data();
        }
        return 0;
    }

    const char* TypeLabel(AnimParamType t) {
        return t == AnimParamType::Int ? "int" : t == AnimParamType::Bool ? "bool" : t == AnimParamType::Trigger ? "trigger" : "float";
    }
    std::string ConditionText(const AnimCondition& c, const AnimGraph& g) {
        const AnimParam* p = g.FindParam(c.Param);
        if (p && p->Type == AnimParamType::Trigger) return c.Param;
        char v[32];
        std::snprintf(v, sizeof(v), p && p->Type == AnimParamType::Int ? "%.0f" : "%g", c.Value);
        switch (c.Op) {
        case AnimCondOp::Greater:  return c.Param + " > " + v;
        case AnimCondOp::Less:     return c.Param + " < " + v;
        case AnimCondOp::Equal:    return c.Param + " == " + v;
        case AnimCondOp::NotEqual: return c.Param + " != " + v;
        case AnimCondOp::IsTrue:   return c.Param;
        case AnimCondOp::IsFalse:  return "not " + c.Param;
        }
        return c.Param;
    }
}

AnimGraphEditor::AnimGraphEditor(std::string assetDir) : m_AssetDir(std::move(assetDir)) {
    New();
}

// ------------------------------------------------------------------ file
bool AnimGraphEditor::Load(const std::string& path) {
    std::string error;
    auto g = AnimGraph::Load(m_AssetDir + path, &error);
    if (!g) { m_Status = "Can't open " + path + ": " + error; return false; }
    m_Graph = *g;
    m_Path = path;
    m_Layer = 0;
    m_MachinePath.clear();
    m_Sel = Sel::None;
    m_SelState = 0;
    m_SelTransition = -1;
    m_SavedText = m_Graph.ToJson().dump();
    m_PublishedText.clear();
    ResetHistory();
    m_FrameNext = true;
    m_Status = "Opened " + path;
    Publish();
    return true;
}

bool AnimGraphEditor::SaveTo(const std::string& path) {
    if (!m_Graph.Save(m_AssetDir + path)) { m_Status = "Can't write " + path; return false; }
    m_Path = path;
    m_SavedText = m_Graph.ToJson().dump();
    m_PublishedText.clear();
    Publish();
    m_Status = "Saved " + path;
    return true;
}

bool AnimGraphEditor::SaveIfNamed() { return !m_Path.empty() && SaveTo(m_Path); }
bool AnimGraphEditor::IsDirty() const { return m_Graph.ToJson().dump() != m_SavedText; }

std::vector<std::string> AnimGraphEditor::ListFiles() const {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(fs::u8path(m_AssetDir) / "AnimGraphs", ec))
        if (e.is_regular_file() && e.path().extension() == ".json") out.push_back("AnimGraphs/" + e.path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}

void AnimGraphEditor::Publish() {
    if (m_Path.empty() || !OnChanged) return;
    std::string text = m_Graph.ToJson().dump();
    if (text == m_PublishedText) return;
    m_PublishedText = std::move(text);
    OnChanged(m_Path, std::make_shared<const AnimGraph>(m_Graph));
}

void AnimGraphEditor::New() {
    if (IsDirty() && !m_Graph.Layers.empty()) { m_PendingNew = true; m_AskUnsaved = true; return; }
    m_Graph = AnimGraph{};
    m_Graph.Layers.push_back(AnimGraphLayer{});
    m_Path.clear();
    m_Layer = 0;
    m_MachinePath.clear();
    AnimState& s = AddState(AnimStateKind::Clip, ImVec2(240, 70), m_Clips.empty() ? std::string() : m_Clips.front());
    s.Name = "Idle";
    m_Sel = Sel::None;
    m_SavedText = m_Graph.ToJson().dump();
    m_PublishedText.clear();
    ResetHistory();
    m_FrameNext = true;
    m_Status.clear();
}

void AnimGraphEditor::Open(const std::string& path) {
    if (IsDirty()) { m_PendingOpen = path; m_PendingNew = false; m_AskUnsaved = true; return; }
    Load(path);
}

void AnimGraphEditor::SetLive(AnimatorComponent* animator, const std::string& entityName) {
    m_Live = animator;
    m_LiveName = entityName;
}

void AnimGraphEditor::SetModel(const std::vector<std::string>& clips, const std::vector<std::string>& bones) {
    m_Clips = clips;
    m_Bones = bones;
}

void AnimGraphEditor::SelectState(const std::string& name) {
    // "Move/Fast/Run": open the machines on the way, select the last one
    std::vector<std::string> parts;
    for (size_t at = 0; at <= name.size();) {
        const size_t slash = std::min(name.find('/', at), name.size());
        parts.push_back(name.substr(at, slash - at));
        at = slash + 1;
    }
    for (size_t li = 0; li < m_Graph.Layers.size(); li++)
        for (const AnimState& s : m_Graph.Layers[li].States) {
            if (s.Name != parts.front()) continue;
            m_Layer = (int)li;
            m_MachinePath.clear();
            m_Sel = Sel::State;
            m_SelState = s.Id;
            m_SelTransition = -1;
            for (size_t k = 1; k < parts.size(); k++) {
                OpenMachine(m_SelState);
                const AnimGraphLayer& m = Machine();
                const AnimState* next = nullptr;
                for (const AnimState& x : m.States) if (x.Name == parts[k]) { next = &x; break; }
                if (!next) break;
                m_Sel = Sel::State;
                m_SelState = next->Id;
            }
            return;
        }
}

// ------------------------------------------------------------------ graph helpers
AnimGraphLayer& AnimGraphEditor::Layer() {
    if (m_Graph.Layers.empty()) m_Graph.Layers.push_back(AnimGraphLayer{});
    m_Layer = std::clamp(m_Layer, 0, (int)m_Graph.Layers.size() - 1);
    return m_Graph.Layers[m_Layer];
}

// The machine shown: down m_MachinePath from the layer (an id that is no longer a Machine state ends the walk)
const AnimGraphLayer& AnimGraphEditor::Machine() const {
    const AnimGraphLayer* m = &m_Graph.Layers[std::clamp(m_Layer, 0, (int)m_Graph.Layers.size() - 1)];
    for (int id : m_MachinePath) {
        const AnimState* s = m->Find(id);
        if (!s || !s->IsMachine()) break;
        m = &s->Sub.front();
    }
    return *m;
}

AnimGraphLayer& AnimGraphEditor::Machine() {
    AnimGraphLayer* m = &Layer();
    for (size_t i = 0; i < m_MachinePath.size(); i++) {
        AnimState* s = m->Find(m_MachinePath[i]);
        if (!s || !s->IsMachine()) { m_MachinePath.resize(i); break; }   // gone (undo, deleted): show what is left
        m = &s->Sub.front();
    }
    return *m;
}

// A new machine's inside: one state (the clip given, else the first clip), the entry
static AnimGraphLayer NewMachine(const std::string& clip) {
    AnimGraphLayer m;
    m.Name.clear();
    AnimState s;
    s.Id = m.NewId();
    s.Clip = clip;
    s.Name = clip.empty() ? "State" : clip;
    s.Pos = { 240.0f, 70.0f };
    m.States.push_back(s);
    m.Entry = s.Id;
    return m;
}

void AnimGraphEditor::OpenMachine(int stateId) {
    AnimState* s = Machine().Find(stateId);
    if (!s || s->Kind != AnimStateKind::Machine) return;
    if (s->IsShared()) {                       // a file of its own: edit it there (a button comes back)
        const std::string file = s->MachineFile, back = m_Path;
        Open(file);
        m_ReturnTo = back;
        return;
    }
    if (s->Sub.empty()) s->Sub.push_back(NewMachine(m_Clips.empty() ? std::string() : m_Clips.front()));
    m_MachinePath.push_back(stateId);
    m_Sel = Sel::None;
    m_SelTransition = -1;
    m_FrameNext = true;
}

bool AnimGraphEditor::ExitShown() const { return !m_MachinePath.empty() || (m_Graph.SubGraph && m_Layer == 0); }

// An inline machine becomes AnimGraphs/<state name>.json (a shared machine file with this graph's parameters, which the
// inside may use) and the state uses that file
void AnimGraphEditor::MakeShared(AnimState& s) {
    if (s.Sub.empty()) return;
    std::string stem;
    for (char c : s.Name) stem += (std::isalnum((unsigned char)c) || c == '_' || c == '-') ? (char)std::tolower((unsigned char)c) : '_';
    if (stem.empty()) stem = "machine";
    std::string path = "AnimGraphs/" + stem + ".json";
    std::error_code ec;
    for (int i = 2; fs::exists(fs::u8path(m_AssetDir + path), ec); i++) path = "AnimGraphs/" + stem + "_" + std::to_string(i) + ".json";
    AnimGraph file;
    file.SubGraph = true;
    file.Params = m_Graph.Params;
    file.Layers.push_back(s.Sub.front());
    file.Layers.front().Name = s.Name;
    if (!file.Save(m_AssetDir + path)) { m_Status = "Can't write " + path; return; }
    s.MachineFile = path;
    s.Sub.clear();
    m_Status = "Made " + path + " (save this graph to keep using it)";
    Commit();
}

// The live runtime of the machine shown, if the animator is inside it now (every machine state on the path current)
const AnimGraphLayerState* AnimGraphEditor::LiveLevel() const {
    if (!m_Live || m_Layer >= (int)m_Live->GraphLayers.size()) return nullptr;
    const AnimGraphLayerState* r = &m_Live->GraphLayers[m_Layer];
    for (int id : m_MachinePath) {
        if (r->State != id || r->Sub.empty()) return nullptr;
        r = &r->Sub.front();
    }
    return r;
}

std::string AnimGraphEditor::LivePath(const std::string& state) const {
    std::string path;
    const AnimGraphLayer* m = &m_Graph.Layers[std::clamp(m_Layer, 0, (int)m_Graph.Layers.size() - 1)];
    for (int id : m_MachinePath) {
        const AnimState* s = m->Find(id);
        if (!s || !s->IsMachine()) break;
        path += s->Name + "/";
        m = &s->Sub.front();
    }
    return path + state;
}

std::string AnimGraphEditor::UniqueStateName(const std::string& base) const {
    const AnimGraphLayer& L = Machine();
    auto used = [&](const std::string& n) { for (const AnimState& s : L.States) if (s.Name == n) return true; return false; };
    if (!used(base)) return base;
    for (int i = 2; ; i++) if (!used(base + " " + std::to_string(i))) return base + " " + std::to_string(i);
}

std::string AnimGraphEditor::UniqueParamName(const std::string& base) const {
    if (!m_Graph.FindParam(base)) return base;
    for (int i = 2; ; i++) if (!m_Graph.FindParam(base + std::to_string(i))) return base + std::to_string(i);
}

// A starting 2D blend: still in the middle, then forward, right, back and left (the clips in turn, as placeholders)
void AnimGraphEditor::Default2DPoints(AnimState& s) const {
    const glm::vec2 at[] = { { 0, 0 }, { 0, 1 }, { 1, 0 }, { 0, -1 }, { -1, 0 } };
    s.Points.clear();
    for (size_t i = 0; i < 5; i++) {
        AnimBlendPoint p{ m_Clips.empty() ? std::string() : m_Clips[i % m_Clips.size()], 0.0f, 1.0f };
        p.Position = at[i];
        s.Points.push_back(p);
    }
}

AnimState& AnimGraphEditor::AddState(AnimStateKind kind, ImVec2 pos, const std::string& clip) {
    AnimGraphLayer& L = Machine();
    AnimState s;
    s.Id = L.NewId();
    s.Kind = kind;
    s.Pos = G(pos);
    if (kind == AnimStateKind::Clip) {
        s.Clip = !clip.empty() ? clip : m_Clips.empty() ? std::string() : m_Clips.front();
        s.Name = UniqueStateName(s.Clip.empty() ? "State" : s.Clip);
    }
    else if (kind == AnimStateKind::Blend1D) {
        s.Name = UniqueStateName("Blend");
        for (const AnimParam& p : m_Graph.Params)
            if (p.Type == AnimParamType::Float) { s.BlendParam = p.Name; break; }
        for (size_t i = 0; i < 2; i++)
            s.Points.push_back({ i < m_Clips.size() ? m_Clips[i] : std::string(), (float)i, 1.0f });
    }
    else if (kind == AnimStateKind::Machine) {
        s.Name = UniqueStateName("Machine");
        s.Sub.push_back(NewMachine(!clip.empty() ? clip : m_Clips.empty() ? std::string() : m_Clips.front()));
    }
    else {
        s.Name = UniqueStateName("Blend 2D");
        for (const AnimParam& p : m_Graph.Params) {
            if (p.Type != AnimParamType::Float) continue;
            if (s.BlendParam.empty()) s.BlendParam = p.Name;
            else if (s.BlendParamY.empty()) { s.BlendParamY = p.Name; break; }
        }
        Default2DPoints(s);
    }
    if (L.States.empty()) L.Entry = s.Id;
    L.States.push_back(s);
    m_Sel = Sel::State;
    m_SelState = s.Id;
    return L.States.back();
}

void AnimGraphEditor::RemoveState(int id) {
    AnimGraphLayer& L = Machine();
    L.States.erase(std::remove_if(L.States.begin(), L.States.end(), [&](const AnimState& s) { return s.Id == id; }), L.States.end());
    L.Transitions.erase(std::remove_if(L.Transitions.begin(), L.Transitions.end(),
        [&](const AnimTransition& t) { return t.From == id || t.To == id; }), L.Transitions.end());
    if (L.Entry == id) L.Entry = L.States.empty() ? 0 : L.States.front().Id;
    if (m_SelState == id) { m_Sel = Sel::None; m_SelState = 0; }
    m_SelTransition = -1;
}

void AnimGraphEditor::RemoveTransition(int index) {
    AnimGraphLayer& L = Machine();
    if (index < 0 || index >= (int)L.Transitions.size()) return;
    L.Transitions.erase(L.Transitions.begin() + index);
    if (m_Sel == Sel::Transition) m_Sel = Sel::None;
    m_SelTransition = -1;
}

// How a blend point reads in lists: its clip, or "blend by x[, y]" for a nested blend space
std::string AnimGraphEditor::PointLabel(const AnimBlendPoint& p) {
    if (!p.IsNested()) return p.Clip.empty() ? std::string("?") : p.Clip;
    const AnimBlendSpace& b = p.Nested.front();
    auto name = [](const std::string& n) { return n.empty() ? std::string("?") : n; };
    return "[blend by " + name(b.BlendParam) + (b.Kind == AnimStateKind::Blend2D ? ", " + name(b.BlendParamY) : std::string()) + "]";
}

// Rename a parameter everywhere it is used (and in the live animator's values)
void AnimGraphEditor::RenameParam(const std::string& from, const std::string& to) {
    if (from == to || from.empty()) return;
    auto fix = [&](std::string& s) { if (s == from) s = to; };
    std::function<void(std::vector<AnimBlendPoint>&)> fixPoints = [&](std::vector<AnimBlendPoint>& pts) {
        for (AnimBlendPoint& p : pts)
            for (AnimBlendSpace& b : p.Nested) { fix(b.BlendParam); fix(b.BlendParamY); fixPoints(b.Points); }
    };
    std::function<void(AnimGraphLayer&)> fixMachine = [&](AnimGraphLayer& L) {
        fix(L.WeightParam);
        for (AnimState& s : L.States) {
            fix(s.BlendParam); fix(s.BlendParamY); fix(s.SpeedParam); fixPoints(s.Points);
            for (AnimGraphLayer& m : s.Sub) fixMachine(m);
        }
        for (AnimTransition& t : L.Transitions) for (AnimCondition& c : t.Conditions) fix(c.Param);
    };
    for (AnimGraphLayer& L : m_Graph.Layers) fixMachine(L);
    if (m_Live) {
        if (auto it = m_Live->Params.find(from); it != m_Live->Params.end()) { m_Live->Params[to] = it->second; m_Live->Params.erase(from); }
    }
}

// ------------------------------------------------------------------ undo
void AnimGraphEditor::ResetHistory() {
    m_History.assign(1, m_Graph.ToJson().dump());
    m_HistoryPos = 0;
}

void AnimGraphEditor::Commit() {
    const std::string s = m_Graph.ToJson().dump();
    if (m_HistoryPos >= 0 && m_History[m_HistoryPos] == s) return;
    m_History.resize(m_HistoryPos + 1);
    m_History.push_back(s);
    if (m_History.size() > 200) m_History.erase(m_History.begin());
    m_HistoryPos = (int)m_History.size() - 1;
}

void AnimGraphEditor::Undo() {
    Commit();
    if (m_HistoryPos <= 0) return;
    m_Graph = AnimGraph::FromJson(json::parse(m_History[--m_HistoryPos]));
    m_Sel = Sel::None;
    m_SelTransition = -1;
}

void AnimGraphEditor::Redo() {
    if (m_HistoryPos + 1 >= (int)m_History.size()) return;
    m_Graph = AnimGraph::FromJson(json::parse(m_History[++m_HistoryPos]));
    m_Sel = Sel::None;
    m_SelTransition = -1;
}

// ------------------------------------------------------------------ view helpers
ImVec2 AnimGraphEditor::ToScreen(ImVec2 c) const { return Add(Add(m_CanvasMin, m_Pan), Mul(c, m_Zoom)); }
ImVec2 AnimGraphEditor::ToCanvas(ImVec2 s) const { return Mul(Sub(Sub(s, m_CanvasMin), m_Pan), 1.0f / m_Zoom); }

AnimGraphEditor::Geo AnimGraphEditor::StateGeo(const AnimState& s) const {
    const float line = ImGui::GetFontSize() * 1.25f;
    const int lines = s.Kind == AnimStateKind::Clip ? 1 : s.Kind == AnimStateKind::Machine ? 2 : 1 + (int)std::min<size_t>(s.Points.size(), 4);
    const float h = kHeaderH + lines * line + 10.0f + kBarH;
    Geo g;
    g.Min = ToScreen(V(s.Pos));
    g.Max = Add(g.Min, ImVec2(kNodeW * m_Zoom, h * m_Zoom));
    g.Out = ImVec2(g.Max.x, g.Min.y + kHeaderH * 0.5f * m_Zoom);
    return g;
}

AnimGraphEditor::Geo AnimGraphEditor::PillGeo(glm::vec2 pos) const {
    Geo g;
    g.Min = ToScreen(V(pos));
    g.Max = Add(g.Min, ImVec2(kPillW * m_Zoom, kPillH * m_Zoom));
    g.Out = ImVec2(g.Max.x, (g.Min.y + g.Max.y) * 0.5f);
    return g;
}

int AnimGraphEditor::StateAt(ImVec2 p) const {
    const AnimGraphLayer& L = Machine();
    if (m_Sel == Sel::State) if (const AnimState* s = L.Find(m_SelState)) { Geo g = StateGeo(*s); if (Inside(p, g.Min, g.Max)) return s->Id; }
    for (auto it = L.States.rbegin(); it != L.States.rend(); ++it) {
        Geo g = StateGeo(*it);
        if (Inside(p, g.Min, g.Max)) return it->Id;
    }
    return 0;
}

// The two ends of a transition's arrow on screen (box edges, shifted sideways so A->B and B->A sit apart).
// False for a state's transition to itself (drawn as a loop).
bool AnimGraphEditor::ArrowEnds(const AnimTransition& t, ImVec2& a, ImVec2& b) const {
    const AnimGraphLayer& L = Machine();
    const AnimState* to = L.Find(t.To);
    const bool exit = t.To == AnimTransition::Exit && ExitShown();
    if ((!to && !exit) || t.From == t.To) return false;
    Geo from;
    if (t.From == AnimTransition::AnyState) from = PillGeo(L.AnyPos);
    else if (const AnimState* f = L.Find(t.From)) from = StateGeo(*f);
    else return false;
    const Geo dst = exit ? PillGeo(L.ExitPos) : StateGeo(*to);
    const ImVec2 ca((from.Min.x + from.Max.x) * 0.5f, (from.Min.y + from.Max.y) * 0.5f);
    const ImVec2 cb((dst.Min.x + dst.Max.x) * 0.5f, (dst.Min.y + dst.Max.y) * 0.5f);
    ImVec2 d = Sub(cb, ca);
    const float len = Len(d);
    if (len < 1e-3f) return false;
    d = Mul(d, 1.0f / len);
    const ImVec2 side = Mul(ImVec2(-d.y, d.x), 6.0f * m_Zoom);
    a = Add(EdgePoint(from.Min, from.Max, Add(cb, side)), side);
    b = Add(EdgePoint(dst.Min, dst.Max, Add(ca, side)), side);
    return true;
}

int AnimGraphEditor::TransitionAt(ImVec2 p) const {
    const AnimGraphLayer& L = Machine();
    for (int i = (int)L.Transitions.size() - 1; i >= 0; i--) {
        const AnimTransition& t = L.Transitions[i];
        ImVec2 a, b;
        if (ArrowEnds(t, a, b)) { if (SegmentDistance(p, a, b) < 6.0f) return i; continue; }
        if (t.From == t.To) if (const AnimState* s = L.Find(t.To)) {        // the loop above the node
            const Geo g = StateGeo(*s);
            const ImVec2 c(g.Max.x - 24 * m_Zoom, g.Min.y);
            if (std::abs(Len(Sub(p, c)) - 12 * m_Zoom) < 5.0f) return i;
        }
    }
    return -1;
}

void AnimGraphEditor::FrameAll() {
    if (m_CanvasSize.x <= 0) return;
    const AnimGraphLayer& L = Machine();
    ImVec2 mn(FLT_MAX, FLT_MAX), mx(-FLT_MAX, -FLT_MAX);
    auto add = [&](glm::vec2 p, float w, float h) {
        mn = ImVec2(std::min(mn.x, p.x), std::min(mn.y, p.y));
        mx = ImVec2(std::max(mx.x, p.x + w), std::max(mx.y, p.y + h));
    };
    add(L.EntryPos, kPillW, kPillH);
    add(L.AnyPos, kPillW, kPillH);
    if (ExitShown()) add(L.ExitPos, kPillW, kPillH);
    for (const AnimState& s : L.States) add(s.Pos, kNodeW, 110.0f);
    const float zx = (m_CanvasSize.x - 80) / std::max(1.0f, mx.x - mn.x), zy = (m_CanvasSize.y - 80) / std::max(1.0f, mx.y - mn.y);
    m_Zoom = std::clamp(std::min(zx, zy), 0.25f, 1.25f);
    m_Pan = Sub(ImVec2(40, 40), Mul(mn, m_Zoom));
}

bool AnimGraphEditor::InputString(const char* label, std::string& s) {
    const bool changed = ImGui::InputText(label, s.data(), s.capacity() + 1, ImGuiInputTextFlags_CallbackResize, ResizeCallback, &s);
    if (ImGui::IsItemDeactivatedAfterEdit()) m_WantCommit = true;
    return changed;
}

bool AnimGraphEditor::ClipCombo(const char* label, std::string& clip) {
    if (m_Clips.empty()) return InputString(label, clip);   // no model to list: type the name
    bool changed = false;
    const bool known = std::find(m_Clips.begin(), m_Clips.end(), clip) != m_Clips.end();
    const std::string preview = clip.empty() ? std::string("(none)") : known ? clip : clip + " (missing)";
    if (ImGui::BeginCombo(label, preview.c_str())) {
        for (const std::string& c : m_Clips)
            if (ImGui::Selectable(c.c_str(), c == clip)) { clip = c; changed = true; }
        ImGui::EndCombo();
    }
    return changed;
}

bool AnimGraphEditor::ParamCombo(const char* label, std::string& param, bool numbersOnly, const char* none) {
    bool changed = false;
    const std::string preview = param.empty() ? std::string(none ? none : "(choose)") : m_Graph.FindParam(param) ? param : param + " (missing)";
    if (ImGui::BeginCombo(label, preview.c_str())) {
        if (none && ImGui::Selectable(none, param.empty())) { param.clear(); changed = true; }
        for (const AnimParam& p : m_Graph.Params) {
            if (numbersOnly && (p.Type == AnimParamType::Bool || p.Type == AnimParamType::Trigger)) continue;
            const std::string item = p.Name + "  (" + TypeLabel(p.Type) + ")";
            if (ImGui::Selectable(item.c_str(), p.Name == param)) { param = p.Name; changed = true; }
        }
        if (m_Graph.Params.empty()) ImGui::TextDisabled("No parameters yet: add them on the left");
        ImGui::EndCombo();
    }
    return changed;
}

// ------------------------------------------------------------------ the window
void AnimGraphEditor::Draw(bool* open) {
    const std::string name = m_Path.empty() ? std::string("(unsaved)") : fs::path(m_Path).filename().string();
    const std::string title = "AnimGraph Editor - " + name + (IsDirty() ? " *" : "") + "###AnimGraphEditor";
    ImGui::SetNextWindowSize(ImVec2(1280, 760), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(title.c_str(), open, ImGuiWindowFlags_MenuBar)) {
        m_Focused = false;
        ImGui::End();
        return;
    }
    m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    Layer();                                          // keeps m_Layer in range

    const ImGuiIO& io = ImGui::GetIO();
    if (m_Focused) {
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) { if (m_Path.empty()) m_AskSaveAs = true; else SaveTo(m_Path); }
        if (!io.WantTextInput) {
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (io.KeyShift) Redo(); else Undo(); }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) Redo();
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && m_Sel == Sel::State) {
                if (const AnimState* s = Machine().Find(m_SelState)) {
                    AnimState copy = *s;
                    copy.Id = Machine().NewId();
                    copy.Name = UniqueStateName(copy.Name);
                    copy.Pos += glm::vec2(30.0f);
                    Machine().States.push_back(copy);
                    m_SelState = copy.Id;
                    Commit();
                }
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
                if (m_Sel == Sel::State) { RemoveState(m_SelState); Commit(); }
                else if (m_Sel == Sel::Transition) { RemoveTransition(m_SelTransition); Commit(); }
            }
            if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) FrameAll();
            if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) && !m_MachinePath.empty()) {   // up one machine
                m_MachinePath.pop_back(); m_Sel = Sel::None; m_SelTransition = -1; m_FrameNext = true;
            }
        }
    }

    DrawMenuBar();

    // The side panels take a share of the window (the canvas gets at least half of it)
    const float avail = ImGui::GetContentRegionAvail().x;
    const float sideW = std::clamp(avail * 0.24f, 250.0f, 320.0f), propsW = std::clamp(avail * 0.24f, 240.0f, 360.0f);
    ImGui::BeginChild("##side", ImVec2(sideW, 0), ImGuiChildFlags_Border);
    DrawSidePanel();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##canvas", ImVec2(ImGui::GetContentRegionAvail().x - propsW - 6.0f, 0), ImGuiChildFlags_Border,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove);
    DrawCanvas();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##props", ImVec2(0, 0), ImGuiChildFlags_Border);
    DrawProperties();
    ImGui::EndChild();

    DrawPopups();
    // One undo step per finished interaction (nothing held), and every change goes live at once
    if (!ImGui::IsAnyItemActive() && m_Drag == Sel::None && m_LinkFrom == Sel::None) { Commit(); m_WantCommit = false; }
    Publish();
    ImGui::End();
}

void AnimGraphEditor::DrawMenuBar() {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New")) New();
        if (ImGui::BeginMenu("Open")) {
            const auto files = ListFiles();
            if (files.empty()) ImGui::TextDisabled("No graphs in Assets/AnimGraphs yet");
            for (const std::string& f : files)
                if (ImGui::MenuItem(fs::path(f).filename().string().c_str(), nullptr, f == m_Path)) Open(f);
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Save", "Ctrl+S")) { if (m_Path.empty()) m_AskSaveAs = true; else SaveTo(m_Path); }
        if (ImGui::MenuItem("Save As...")) m_AskSaveAs = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, m_HistoryPos > 0)) Undo();
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, m_HistoryPos + 1 < (int)m_History.size())) Redo();
        ImGui::Separator();
        const ImVec2 at = ToCanvas(Add(m_CanvasMin, ImVec2(m_CanvasSize.x * 0.4f, m_CanvasSize.y * 0.4f)));
        if (ImGui::MenuItem("Add State")) { AddState(AnimStateKind::Clip, at); Commit(); }
        if (ImGui::MenuItem("Add Blend State (1D)")) { AddState(AnimStateKind::Blend1D, at); Commit(); }
        if (ImGui::MenuItem("Add Blend State (2D)")) { AddState(AnimStateKind::Blend2D, at); Commit(); }
        if (ImGui::MenuItem("Add State Machine")) { AddState(AnimStateKind::Machine, at); Commit(); }
        if (ImGui::MenuItem("Delete", "Delete", false, m_Sel == Sel::State || m_Sel == Sel::Transition)) {
            if (m_Sel == Sel::State) RemoveState(m_SelState); else RemoveTransition(m_SelTransition);
            Commit();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        if (ImGui::MenuItem("Frame All", "F")) FrameAll();
        if (ImGui::MenuItem("Reset Zoom")) m_Zoom = 1.0f;
        ImGui::EndMenu();
    }
    const auto issues = m_Graph.Issues(m_Clips.empty() ? nullptr : &m_Clips);
    ImGui::Separator();
    if (issues.empty()) ImGui::TextDisabled("No problems");
    else ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%zu problem%s", issues.size(), issues.size() == 1 ? "" : "s");
    ImGui::Separator();
    if (m_Live) ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.6f, 1.0f), "Live: %s", m_LiveName.c_str());
    else ImGui::TextDisabled(m_Path.empty() ? "Not live (save it, then give an Animator this graph)" : "Not live");
    if (!m_Status.empty()) { ImGui::Separator(); ImGui::TextDisabled("%s", m_Status.c_str()); }
    ImGui::EndMenuBar();
}

// ------------------------------------------------------------------ layers and parameters
void AnimGraphEditor::DrawSidePanel() {
    ImGui::SeparatorText("Layers");
    for (int i = 0; i < (int)m_Graph.Layers.size(); i++) {
        ImGui::PushID(i);
        const AnimGraphLayer& L = m_Graph.Layers[i];
        std::string label = L.Name + (i == 0 ? "  (base)" : L.Additive ? "  (additive)" : "");
        if (m_Live && i < (int)m_Live->GraphLayers.size()) label += "   > " + AnimGraphStatePath(*m_Live, (size_t)i);
        if (ImGui::Selectable(label.c_str(), i == m_Layer)) {
            if (i != m_Layer) { m_Layer = i; m_MachinePath.clear(); m_Sel = Sel::None; m_SelTransition = -1; m_FrameNext = true; }
        }
        ImGui::PopID();
    }
    if (ImGui::SmallButton("+ Layer")) {
        AnimGraphLayer L;
        L.Name = "Layer " + std::to_string(m_Graph.Layers.size() + 1);
        L.Weight = 1.0f;
        m_Graph.Layers.push_back(L);
        m_Layer = (int)m_Graph.Layers.size() - 1;
        m_MachinePath.clear();
        m_Sel = Sel::None;
        AddState(AnimStateKind::Clip, ImVec2(240, 70));
        m_FrameNext = true;
        Commit();
    }
    AnimGraphLayer& L = Layer();
    if (m_Layer > 0) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Up") && m_Layer > 1) { std::swap(m_Graph.Layers[m_Layer], m_Graph.Layers[m_Layer - 1]); m_Layer--; Commit(); return; }
        ImGui::SameLine();
        if (ImGui::SmallButton("Down") && m_Layer + 1 < (int)m_Graph.Layers.size()) { std::swap(m_Graph.Layers[m_Layer], m_Graph.Layers[m_Layer + 1]); m_Layer++; Commit(); return; }
        ImGui::SameLine();
        if (ImGui::SmallButton("Delete##layer")) {
            m_Graph.Layers.erase(m_Graph.Layers.begin() + m_Layer);
            m_Layer--;
            m_MachinePath.clear();
            m_Sel = Sel::None;
            Commit();
            return;
        }
    }
    if (ImGui::Checkbox("Shared machine", &m_Graph.SubGraph)) Commit();
    ImGui::SetItemTooltip("This graph is meant to run inside other graphs: a State machine state can name this file\n"
                          "(its first layer runs there, and may go to Exit)");
    ImGui::PushItemWidth(-90.0f);
    InputString("Name##layer", L.Name);
    if (m_Layer == 0) ImGui::TextDisabled("The base layer: the whole skeleton");
    else {
        const std::string preview = L.Mask.empty() ? std::string("(whole skeleton)") : L.Mask;
        if (m_Bones.empty()) InputString("Mask", L.Mask);
        else if (ImGui::BeginCombo("Mask", preview.c_str())) {
            if (ImGui::Selectable("(whole skeleton)", L.Mask.empty())) L.Mask.clear();
            for (const std::string& b : m_Bones)
                if (ImGui::Selectable(b.c_str(), b == L.Mask)) L.Mask = b;
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("This bone and everything below it (a spine bone: the upper body)");
        ImGui::SliderFloat("Weight", &L.Weight, 0.0f, 1.0f);
        ParamCombo("Weight x", L.WeightParam, true, "(nothing)");
        ImGui::SetItemTooltip("Multiply the weight by a parameter (0..1), so scripts can fade the layer in and out");
        ImGui::Checkbox("Additive", &L.Additive);
        ImGui::SetItemTooltip("Add the states' motion (relative to their first frame) on top of the layers below,\n"
                              "instead of replacing the pose: a head turn or breathing over any walk");
    }
    ImGui::PopItemWidth();

    ImGui::SeparatorText("Parameters");
    std::string removeParam;
    if (ImGui::BeginTable("##params", m_Live ? 5 : 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 52.0f);
        ImGui::TableSetupColumn("Default", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        if (m_Live) ImGui::TableSetupColumn("Live", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 18.0f);
        ImGui::TableHeadersRow();
        static std::string renameFrom;
        for (size_t i = 0; i < m_Graph.Params.size(); i++) {
            AnimParam& p = m_Graph.Params[i];
            ImGui::PushID((int)i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            const std::string before = p.Name;
            InputString("##name", p.Name);
            if (ImGui::IsItemActivated()) renameFrom = before;
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                if (p.Name.empty() || std::count_if(m_Graph.Params.begin(), m_Graph.Params.end(), [&](const AnimParam& q) { return q.Name == p.Name; }) > 1)
                    p.Name = renameFrom;                  // empty or taken: keep the old name
                else RenameParam(renameFrom, p.Name);
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            int type = (int)p.Type;
            if (ImGui::Combo("##type", &type, "float\0int\0bool\0trigger\0")) { p.Type = (AnimParamType)type; if (p.Type == AnimParamType::Trigger) p.Default = 0.0f; }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            switch (p.Type) {
            case AnimParamType::Float: ImGui::DragFloat("##def", &p.Default, 0.01f); break;
            case AnimParamType::Int: { int v = (int)p.Default; if (ImGui::DragInt("##def", &v)) p.Default = (float)v; break; }
            case AnimParamType::Bool: { bool v = p.Default > 0.5f; if (ImGui::Checkbox("##def", &v)) p.Default = v ? 1.0f : 0.0f; break; }
            case AnimParamType::Trigger: ImGui::TextDisabled("-"); break;
            }
            if (m_Live) {
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                float& v = m_Live->Params[p.Name];        // the running game's value: change it to test the graph
                switch (p.Type) {
                case AnimParamType::Float: ImGui::DragFloat("##live", &v, 0.01f); break;
                case AnimParamType::Int: { int iv = (int)std::round(v); if (ImGui::DragInt("##live", &iv)) v = (float)iv; break; }
                case AnimParamType::Bool: { bool b = v > 0.5f; if (ImGui::Checkbox("##live", &b)) v = b ? 1.0f : 0.0f; break; }
                case AnimParamType::Trigger:
                    if (v > 0.5f) ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "set");
                    else if (ImGui::SmallButton("Fire")) v = 1.0f;
                    break;
                }
            }
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) removeParam = p.Name;
            ImGui::SetItemTooltip("Delete this parameter");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!removeParam.empty()) {
        m_Graph.Params.erase(std::remove_if(m_Graph.Params.begin(), m_Graph.Params.end(), [&](const AnimParam& p) { return p.Name == removeParam; }), m_Graph.Params.end());
        Commit();
    }
    const char* kinds[] = { "+ Float", "+ Int", "+ Bool", "+ Trigger" };
    const char* bases[] = { "value", "count", "flag", "trigger" };
    for (int k = 0; k < 4; k++) {
        if (k) ImGui::SameLine();
        if (ImGui::SmallButton(kinds[k])) {
            m_Graph.Params.push_back({ UniqueParamName(bases[k]), (AnimParamType)k, 0.0f });
            Commit();
        }
    }
    if (m_Live) ImGui::TextDisabled("Live: the values in the running game. Change them to try the graph.");
    else ImGui::TextDisabled("Scripts: e.animator:set(\"name\", v), :trigger(\"name\")");
}

// ------------------------------------------------------------------ canvas
void AnimGraphEditor::DrawCanvas() {
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // ---- breadcrumb: the layer, then every machine state opened (click one to go back up to it)
    {
        const AnimGraphLayer& layer = Layer();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6, 2));
        int goTo = -1;
        if (!m_ReturnTo.empty() && m_ReturnTo != m_Path) {
            if (ImGui::SmallButton(("< " + fs::u8path(m_ReturnTo).stem().string() + "##back").c_str())) { const std::string back = m_ReturnTo; m_ReturnTo.clear(); Open(back); }
            else ImGui::SetItemTooltip("Back to %s, where this shared machine was opened from", m_ReturnTo.c_str());
            ImGui::SameLine();
        }
        if (m_Graph.SubGraph) { ImGui::TextColored(ImVec4(0.55f, 0.9f, 0.75f, 1.0f), "shared machine"); ImGui::SameLine(); }
        const std::string root = layer.Name + (m_Layer == 0 ? "  (base layer)" : "");
        if (m_MachinePath.empty()) ImGui::TextDisabled("%s", root.c_str());
        else if (ImGui::SmallButton((root + "##crumb").c_str())) goTo = 0;
        const AnimGraphLayer* m = &layer;
        for (size_t i = 0; i < m_MachinePath.size(); i++) {
            const AnimState* s = m->Find(m_MachinePath[i]);
            if (!s || !s->IsMachine()) break;
            ImGui::SameLine();
            ImGui::TextDisabled(">");
            ImGui::SameLine();
            ImGui::PushID((int)i);
            if (i + 1 == m_MachinePath.size()) ImGui::Text("%s", s->Name.c_str());
            else if (ImGui::SmallButton(s->Name.c_str())) goTo = (int)i + 1;
            ImGui::PopID();
            m = &s->Sub.front();
        }
        if (!m_MachinePath.empty()) { ImGui::SameLine(); ImGui::TextDisabled("   (Backspace: up)"); }
        ImGui::PopStyleVar();
        if (goTo >= 0) { m_MachinePath.resize(goTo); m_Sel = Sel::None; m_SelTransition = -1; m_FrameNext = true; }
    }
    AnimGraphLayer& L = Machine();
    const bool inside = ExitShown();
    int openMachine = 0;
    m_CanvasMin = ImGui::GetCursorScreenPos();
    m_CanvasSize = ImGui::GetContentRegionAvail();
    if (m_CanvasSize.x < 50 || m_CanvasSize.y < 50) return;
    if (m_FrameNext && m_CanvasSize.x == m_LastCanvasSize.x && m_CanvasSize.y == m_LastCanvasSize.y) { FrameAll(); m_FrameNext = false; }
    m_LastCanvasSize = m_CanvasSize;
    const ImVec2 canvasMax = Add(m_CanvasMin, m_CanvasSize);
    ImGui::InvisibleButton("##canvas_input", m_CanvasSize,
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = io.MousePos;

    // ---- view: wheel zooms around the pointer, right / middle drag pans
    if (hovered && io.MouseWheel != 0.0f) {
        const float old = m_Zoom;
        m_Zoom = std::clamp(m_Zoom * (io.MouseWheel > 0 ? 1.12f : 1.0f / 1.12f), 0.25f, 2.0f);
        const ImVec2 rel = Sub(Sub(mouse, m_CanvasMin), m_Pan);
        m_Pan = Sub(Sub(mouse, m_CanvasMin), Mul(rel, m_Zoom / old));
    }
    if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle))) {
        m_Pan = Add(m_Pan, io.MouseDelta);
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Right)) m_RightDragged = true;
    }

    const Geo entry = PillGeo(L.EntryPos), any = PillGeo(L.AnyPos), exitPill = PillGeo(L.ExitPos);
    auto overExit = [&](ImVec2 p) { return inside && Inside(p, exitPill.Min, exitPill.Max); };
    auto nearPin = [&](ImVec2 pin) { return Len(Sub(mouse, pin)) <= (kPinR + 4.0f) * m_Zoom; };

    // ---- left button: a transition from a pin, move a node, select an arrow, or select nothing
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        m_LinkFrom = Sel::None;
        if (nearPin(entry.Out)) m_LinkFrom = Sel::Entry;
        else if (nearPin(any.Out)) m_LinkFrom = Sel::Any;
        else for (const AnimState& s : L.States) if (nearPin(StateGeo(s).Out)) { m_LinkFrom = Sel::State; m_LinkState = s.Id; break; }
        if (m_LinkFrom == Sel::None) {
            if (const int id = StateAt(mouse)) { m_Sel = Sel::State; m_SelState = id; m_Drag = Sel::State; m_DragState = id; m_DragMoved = false; }
            else if (Inside(mouse, entry.Min, entry.Max)) { m_Sel = Sel::Entry; m_Drag = Sel::Entry; m_DragMoved = false; }
            else if (Inside(mouse, any.Min, any.Max)) { m_Sel = Sel::Any; m_Drag = Sel::Any; m_DragMoved = false; }
            else if (overExit(mouse)) { m_Sel = Sel::Exit; m_Drag = Sel::Exit; m_DragMoved = false; }
            else if (const int t = TransitionAt(mouse); t >= 0) { m_Sel = Sel::Transition; m_SelTransition = t; }
            else m_Sel = Sel::None;
        }
    }
    if (m_Drag != Sel::None && ImGui::IsMouseDown(ImGuiMouseButton_Left) && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
        const glm::vec2 d = G(Mul(io.MouseDelta, 1.0f / m_Zoom));
        if (m_Drag == Sel::State) { if (AnimState* s = L.Find(m_DragState)) s->Pos += d; }
        else if (m_Drag == Sel::Entry) L.EntryPos += d;
        else if (m_Drag == Sel::Any) L.AnyPos += d;
        else if (m_Drag == Sel::Exit) L.ExitPos += d;
        m_DragMoved = true;
    }
    if (m_Drag != Sel::None && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) m_Drag = Sel::None;   // committed by Draw
    if (m_LinkFrom != Sel::None && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        const int target = StateAt(mouse);
        const bool toExit = !target && overExit(mouse) && m_LinkFrom != Sel::Entry;
        if (target || toExit) {
            if (m_LinkFrom == Sel::Entry) L.Entry = target;
            else {
                AnimTransition t;
                t.From = m_LinkFrom == Sel::Any ? AnimTransition::AnyState : m_LinkState;
                t.To = toExit ? AnimTransition::Exit : target;
                if (toExit && t.From != AnimTransition::AnyState) { t.HasExitTime = true; t.ExitTime = 1.0f; }   // leave at the end
                L.Transitions.push_back(t);
                m_Sel = Sel::Transition;
                m_SelTransition = (int)L.Transitions.size() - 1;
            }
        }
        m_LinkFrom = Sel::None;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        const int at = StateAt(mouse);
        const AnimState* s = at ? L.Find(at) : nullptr;
        if (s && s->Kind == AnimStateKind::Machine) openMachine = at;           // into it (after drawing this one)
        else if (!at && TransitionAt(mouse) < 0 && !Inside(mouse, entry.Min, entry.Max) && !Inside(mouse, any.Min, any.Max) && !overExit(mouse))
            AddState(AnimStateKind::Clip, ToCanvas(mouse));
    }

    // ---- right click (not a drag): state menu, transition menu, or the add menu
    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !m_RightDragged) {
        if (const int id = StateAt(mouse)) { m_Sel = Sel::State; m_SelState = id; m_ContextState = id; ImGui::OpenPopup("##statemenu"); }
        else if (const int t = TransitionAt(mouse); t >= 0) { m_Sel = Sel::Transition; m_SelTransition = t; m_ContextTransition = t; ImGui::OpenPopup("##transitionmenu"); }
        else { m_PopupPos = ToCanvas(mouse); ImGui::OpenPopup("##addmenu"); }
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) m_RightDragged = false;

    // ---- live state of this layer
    const AnimGraphLayerState* live = LiveLevel();          // null when the animator isn't inside the machine shown
    const bool liveFading = live && live->Fade < 1.0f;

    // ---- draw
    dl->PushClipRect(m_CanvasMin, canvasMax, true);
    dl->AddRectFilled(m_CanvasMin, canvasMax, IM_COL32(24, 26, 31, 255));
    const float grid = 32.0f * m_Zoom;
    for (float x = std::fmod(m_Pan.x, grid); x < m_CanvasSize.x; x += grid)
        dl->AddLine(ImVec2(m_CanvasMin.x + x, m_CanvasMin.y), ImVec2(m_CanvasMin.x + x, canvasMax.y), IM_COL32(255, 255, 255, 10));
    for (float y = std::fmod(m_Pan.y, grid); y < m_CanvasSize.y; y += grid)
        dl->AddLine(ImVec2(m_CanvasMin.x, m_CanvasMin.y + y), ImVec2(canvasMax.x, m_CanvasMin.y + y), IM_COL32(255, 255, 255, 10));

    auto arrow = [&](ImVec2 a, ImVec2 b, ImU32 col, float thick) {
        dl->AddLine(a, b, col, thick * m_Zoom);
        const ImVec2 d = Sub(b, a);
        const float len = Len(d);
        if (len < 1.0f) return;
        const ImVec2 u = Mul(d, 1.0f / len), n(-u.y, u.x);
        const ImVec2 tip = Add(a, Mul(d, 0.5f));
        const float s = 7.0f * m_Zoom;
        const ImVec2 back = Sub(tip, Mul(u, s * 1.6f));
        dl->AddTriangleFilled(Add(tip, Mul(u, s * 0.4f)), Add(back, Mul(n, s)), Sub(back, Mul(n, s)), col);
    };

    // Entry link
    if (const AnimState* e = L.Find(L.Entry)) {
        const Geo g = StateGeo(*e);
        arrow(EdgePoint(entry.Min, entry.Max, ImVec2((g.Min.x + g.Max.x) * 0.5f, (g.Min.y + g.Max.y) * 0.5f)),
              EdgePoint(g.Min, g.Max, ImVec2((entry.Min.x + entry.Max.x) * 0.5f, (entry.Min.y + entry.Max.y) * 0.5f)),
              IM_COL32(240, 160, 60, 220), 2.0f);
    }
    // Transitions
    for (int i = 0; i < (int)L.Transitions.size(); i++) {
        const AnimTransition& t = L.Transitions[i];
        const bool selected = m_Sel == Sel::Transition && m_SelTransition == i;
        const bool active = liveFading && live->Transition == i;
        ImU32 col = t.From == AnimTransition::AnyState ? IM_COL32(110, 200, 210, 200) : IM_COL32(185, 192, 210, 200);
        if (t.Conditions.empty() && !t.HasExitTime) col = IM_COL32(230, 110, 100, 200);   // never taken
        if (active) col = IM_COL32(120, 235, 140, 255);
        if (selected) col = IM_COL32(255, 205, 90, 255);
        ImVec2 a, b;
        if (ArrowEnds(t, a, b)) arrow(a, b, col, selected || active ? 3.0f : 2.0f);
        else if (t.From == t.To) if (const AnimState* s = L.Find(t.To)) {
            const Geo g = StateGeo(*s);
            const ImVec2 c(g.Max.x - 24 * m_Zoom, g.Min.y);
            dl->AddCircle(c, 12 * m_Zoom, col, 0, (selected ? 3.0f : 2.0f) * m_Zoom);
        }
    }

    // Nodes
    ImFont* font = ImGui::GetFont();
    const float fs = ImGui::GetFontSize() * m_Zoom;
    auto pin = [&](ImVec2 p) {
        dl->AddCircleFilled(p, kPinR * m_Zoom, IM_COL32(60, 64, 76, 255));
        dl->AddCircle(p, kPinR * m_Zoom, IM_COL32(220, 225, 235, 255), 0, 1.5f);
    };
    auto pill = [&](const Geo& g, const char* text, ImU32 fill, bool selected) {
        const float r = kPillH * 0.5f * m_Zoom;
        dl->AddRectFilled(Add(g.Min, ImVec2(3, 4)), Add(g.Max, ImVec2(3, 4)), IM_COL32(0, 0, 0, 70), r);
        dl->AddRectFilled(g.Min, g.Max, fill, r);
        const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, text);
        dl->AddText(font, fs, ImVec2((g.Min.x + g.Max.x - ts.x) * 0.5f, (g.Min.y + g.Max.y - ts.y) * 0.5f), IM_COL32(255, 255, 255, 240), text);
        if (selected) dl->AddRect(g.Min, g.Max, IM_COL32(255, 200, 80, 255), r, 0, 2.5f);
        pin(g.Out);
    };
    pill(entry, "Entry", IM_COL32(52, 128, 72, 255), m_Sel == Sel::Entry);
    pill(any, "Any State", IM_COL32(36, 112, 122, 255), m_Sel == Sel::Any);
    if (inside) {                                             // Exit: a target only (no pin)
        const float r = kPillH * 0.5f * m_Zoom;
        const bool exited = live && live->Exited;
        dl->AddRectFilled(Add(exitPill.Min, ImVec2(3, 4)), Add(exitPill.Max, ImVec2(3, 4)), IM_COL32(0, 0, 0, 70), r);
        dl->AddRectFilled(exitPill.Min, exitPill.Max, exited ? IM_COL32(190, 80, 70, 255) : IM_COL32(140, 58, 52, 255), r);
        const char* text = exited ? "Exit (gone)" : "Exit";
        const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, text);
        dl->AddText(font, fs, ImVec2((exitPill.Min.x + exitPill.Max.x - ts.x) * 0.5f, (exitPill.Min.y + exitPill.Max.y - ts.y) * 0.5f), IM_COL32(255, 255, 255, 240), text);
        if (m_Sel == Sel::Exit) dl->AddRect(exitPill.Min, exitPill.Max, IM_COL32(255, 200, 80, 255), r, 0, 2.5f);
        if (m_LinkFrom == Sel::State || m_LinkFrom == Sel::Any)
            if (overExit(mouse)) dl->AddRect(exitPill.Min, exitPill.Max, IM_COL32(255, 210, 100, 255), r, 0, 2.0f);
    }

    const float line = ImGui::GetFontSize() * 1.25f * m_Zoom;
    auto drawState = [&](const AnimState& s) {
        const Geo g = StateGeo(s);
        const float r = 6.0f * m_Zoom;
        const bool blend = s.IsBlend(), blend2 = s.Kind == AnimStateKind::Blend2D, machine = s.Kind == AnimStateKind::Machine;
        dl->AddRectFilled(Add(g.Min, ImVec2(3, 4)), Add(g.Max, ImVec2(3, 4)), IM_COL32(0, 0, 0, 70), r);
        dl->AddRectFilled(g.Min, g.Max, IM_COL32(36, 39, 47, 245), r);
        const float headerBottom = g.Min.y + kHeaderH * m_Zoom;
        dl->AddRectFilled(g.Min, ImVec2(g.Max.x, headerBottom), machine ? IM_COL32(40, 120, 96, 255) : blend2 ? IM_COL32(150, 70, 120, 255) : blend ? IM_COL32(118, 72, 150, 255) : IM_COL32(52, 88, 150, 255), r, ImDrawFlags_RoundCornersTop);
        dl->PushClipRect(g.Min, g.Max, true);
        dl->AddText(font, fs, ImVec2(g.Min.x + 8 * m_Zoom, g.Min.y + (kHeaderH * m_Zoom - fs) * 0.5f), IM_COL32(255, 255, 255, 240), s.Name.c_str());
        if (s.Id == L.Entry) {
            const char* tag = "ENTRY";
            const ImVec2 ts = font->CalcTextSizeA(fs * 0.75f, FLT_MAX, 0, tag);
            const ImVec2 p0(g.Max.x - ts.x - 18 * m_Zoom, g.Min.y + 6 * m_Zoom);
            dl->AddRectFilled(p0, Add(p0, ImVec2(ts.x + 8 * m_Zoom, kHeaderH * m_Zoom - 12 * m_Zoom)), IM_COL32(200, 130, 40, 255), 4 * m_Zoom);
            dl->AddText(font, fs * 0.75f, Add(p0, ImVec2(4 * m_Zoom, 1 * m_Zoom)), IM_COL32(255, 255, 255, 255), tag);
        }
        // body: the clip, or the blend parameter and its clips
        float y = headerBottom + 5 * m_Zoom;
        auto text = [&](const std::string& t, ImU32 col) {
            dl->AddText(font, fs * 0.95f, ImVec2(g.Min.x + 8 * m_Zoom, y), col, t.c_str());
            y += line;
        };
        auto clipCol = [&](const std::string& c) {
            const bool ok = !c.empty() && (m_Clips.empty() || std::find(m_Clips.begin(), m_Clips.end(), c) != m_Clips.end());
            return ok ? IM_COL32(220, 222, 228, 230) : IM_COL32(240, 120, 100, 240);
        };
        if (machine && s.IsShared()) {
            text("shared: " + fs::u8path(s.MachineFile).stem().string(), IM_COL32(170, 230, 205, 230));
            std::string inner = "double-click to open the file";
            if (live && live->State == s.Id && !live->Sub.empty() && m_Live && m_Live->GraphData) {   // the resolved copy
                const AnimGraphLayer* lm = m_Layer < (int)m_Live->GraphData->Layers.size() ? &m_Live->GraphData->Layers[m_Layer] : nullptr;
                for (int id : m_MachinePath) { const AnimState* x = lm ? lm->Find(id) : nullptr; lm = x && x->IsMachine() ? &x->Sub.front() : nullptr; }
                const AnimState* me = lm ? lm->Find(s.Id) : nullptr;
                if (me && me->IsMachine())
                    if (const AnimState* in = me->Sub.front().Find(live->Sub.front().State))
                        inner = "> " + in->Name + (live->Sub.front().Exited ? "  (exited)" : "");
            }
            text(inner, IM_COL32(200, 205, 215, 190));
        }
        else if (machine) {
            const size_t n = s.Sub.empty() ? 0 : s.Sub.front().States.size();
            text("state machine: " + std::to_string(n) + (n == 1 ? " state" : " states"), IM_COL32(170, 230, 205, 230));
            std::string inner = "double-click to open";
            if (live && live->State == s.Id && !live->Sub.empty() && !s.Sub.empty())
                if (const AnimState* in = s.Sub.front().Find(live->Sub.front().State))
                    inner = "> " + in->Name + (live->Sub.front().Exited ? "  (exited)" : "");
            text(inner, IM_COL32(200, 205, 215, 190));
        }
        else if (!blend) text(s.Clip.empty() ? std::string("(no clip)") : "> " + s.Clip + (s.Loop ? "" : "  (once)"), clipCol(s.Clip));
        else {
            auto pname = [](const std::string& p) { return p.empty() ? std::string("?") : p; };
            text("blend by " + pname(s.BlendParam) + (blend2 ? ", " + pname(s.BlendParamY) : std::string()), IM_COL32(210, 190, 240, 230));
            const size_t shown = s.Points.size() > 4 ? 3 : s.Points.size();     // four lines at most (StateGeo)
            for (size_t i = 0; i < shown; i++) {
                char buf[112];
                const AnimBlendPoint& p = s.Points[i];
                const std::string name = PointLabel(p);
                if (blend2) std::snprintf(buf, sizeof(buf), "  %s @ %g, %g", name.c_str(), p.Position.x, p.Position.y);
                else std::snprintf(buf, sizeof(buf), "  %s @ %g", name.c_str(), p.Threshold);
                text(buf, p.IsNested() ? IM_COL32(210, 190, 240, 230) : clipCol(p.Clip));
            }
            if (shown < s.Points.size()) text("  + " + std::to_string(s.Points.size() - shown) + " more", IM_COL32(200, 200, 210, 160));
        }
        // live progress bar along the bottom
        const bool current = live && live->State == s.Id, fadingOut = liveFading && live->From == s.Id;
        const ImVec2 b0(g.Min.x + 6 * m_Zoom, g.Max.y - (kBarH + 2) * m_Zoom), b1(g.Max.x - 6 * m_Zoom, g.Max.y - 4 * m_Zoom);
        if (current || fadingOut) {
            const float phase = current ? live->Phase : live->FromPhase;
            dl->AddRectFilled(b0, b1, IM_COL32(20, 22, 26, 255), 2 * m_Zoom);
            dl->AddRectFilled(b0, ImVec2(b0.x + (b1.x - b0.x) * std::clamp(phase, 0.0f, 1.0f), b1.y),
                              current ? IM_COL32(110, 220, 130, 255) : IM_COL32(230, 160, 80, 200), 2 * m_Zoom);
        }
        dl->PopClipRect();
        pin(g.Out);
        const bool selected = m_Sel == Sel::State && m_SelState == s.Id;
        ImU32 border = IM_COL32(255, 255, 255, 30);
        float thick = 1.5f;
        if (fadingOut) { border = IM_COL32(230, 160, 80, 220); thick = 2.0f; }
        if (current) { border = IM_COL32(110, 230, 130, 255); thick = 3.0f; }
        if (selected) { border = IM_COL32(255, 200, 80, 255); thick = 2.5f; }
        dl->AddRect(g.Min, g.Max, border, r, 0, thick);
        if (current && selected) dl->AddRect(Sub(g.Min, ImVec2(3, 3)), Add(g.Max, ImVec2(3, 3)), IM_COL32(110, 230, 130, 200), r + 3, 0, 2.0f);
    };
    for (const AnimState& s : L.States) if (!(m_Sel == Sel::State && s.Id == m_SelState)) drawState(s);
    if (m_Sel == Sel::State) if (const AnimState* s = L.Find(m_SelState)) drawState(*s);

    // the transition being dragged out
    if (m_LinkFrom != Sel::None) {
        ImVec2 from = m_LinkFrom == Sel::Entry ? entry.Out : any.Out;
        if (m_LinkFrom == Sel::State) if (const AnimState* s = L.Find(m_LinkState)) from = StateGeo(*s).Out;
        arrow(from, mouse, IM_COL32(255, 210, 100, 255), 2.5f);
    }

    dl->AddText(ImVec2(m_CanvasMin.x + 8, canvasMax.y - 22), IM_COL32(255, 255, 255, 80),
        inside ? "Drag a pin onto a state or onto Exit.  Double-click a state machine to open it, Backspace: back up.  Right-click: menus.  F: frame"
           : "Drag a pin onto a state: transition (from Entry: the entry state).  Click an arrow to select it.  Right-click: menus.  Double-click: new state (a state machine: open it).  F: frame");
    dl->PopClipRect();

    // ---- popups (opened above, drawn in this child)
    if (ImGui::BeginPopup("##addmenu")) {
        if (ImGui::MenuItem("State")) { AddState(AnimStateKind::Clip, m_PopupPos); Commit(); }
        if (ImGui::MenuItem("Blend State (1D)")) { AddState(AnimStateKind::Blend1D, m_PopupPos); Commit(); }
        if (ImGui::MenuItem("Blend State (2D)")) { AddState(AnimStateKind::Blend2D, m_PopupPos); Commit(); }
        if (ImGui::MenuItem("State Machine")) { AddState(AnimStateKind::Machine, m_PopupPos); Commit(); }
        ImGui::SetItemTooltip("A state that plays a whole state machine of its own (double-click it to open it)");
        if (!m_Clips.empty() && ImGui::BeginMenu("State for Clip")) {
            for (const std::string& c : m_Clips)
                if (ImGui::MenuItem(c.c_str())) { AddState(AnimStateKind::Clip, m_PopupPos, c); Commit(); }
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##statemenu")) {
        if (AnimState* s = L.Find(m_ContextState)) {
            ImGui::TextDisabled("%s", s->Name.c_str());
            if (ImGui::MenuItem("Set as Entry", nullptr, L.Entry == s->Id)) { L.Entry = s->Id; Commit(); }
            if (ImGui::MenuItem("Transition to Itself")) {
                AnimTransition t; t.From = t.To = s->Id; t.HasExitTime = true; t.ExitTime = 1.0f;
                L.Transitions.push_back(t);
                m_Sel = Sel::Transition; m_SelTransition = (int)L.Transitions.size() - 1;
                Commit();
            }
            if (s->Kind == AnimStateKind::Machine && ImGui::MenuItem("Open")) openMachine = s->Id;
            if (m_Live && ImGui::MenuItem("Play Now (live)")) AnimGraphPlayState(*m_Live, (size_t)m_Layer, LivePath(s->Name), 0.2f);
            if (ImGui::MenuItem("Duplicate", "Ctrl+D")) {
                AnimState copy = *s;
                copy.Id = L.NewId();
                copy.Name = UniqueStateName(copy.Name);
                copy.Pos += glm::vec2(30.0f);
                L.States.push_back(copy);
                m_Sel = Sel::State; m_SelState = copy.Id;
                Commit();
            }
            if (ImGui::MenuItem("Delete", "Delete")) { RemoveState(m_ContextState); Commit(); }
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##transitionmenu")) {
        if (m_ContextTransition >= 0 && m_ContextTransition < (int)L.Transitions.size()) {
            if (ImGui::MenuItem("Delete", "Delete")) { RemoveTransition(m_ContextTransition); Commit(); }
        }
        ImGui::EndPopup();
    }
    if (openMachine) OpenMachine(openMachine);
}

// ------------------------------------------------------------------ properties
void AnimGraphEditor::DrawProperties() {
    AnimGraphLayer& L = Machine();
    if (m_Sel == Sel::State) {
        if (AnimState* s = L.Find(m_SelState)) DrawStateProperties(*s);
        else m_Sel = Sel::None;
    }
    else if (m_Sel == Sel::Transition) {
        if (m_SelTransition >= 0 && m_SelTransition < (int)L.Transitions.size()) DrawTransitionProperties(m_SelTransition);
        else m_Sel = Sel::None;
    }
    else if (m_Sel == Sel::Entry) {
        ImGui::SeparatorText("Entry");
        const AnimState* e = L.Find(L.Entry);
        ImGui::TextWrapped("The layer starts in %s. Drag Entry's pin onto a state to change it.", e ? e->Name.c_str() : "(nothing)");
    }
    else if (m_Sel == Sel::Any) {
        ImGui::SeparatorText("Any State");
        ImGui::TextWrapped("Transitions from Any State are checked whatever the current state is (before the state's own), "
                           "and even during a cross-fade: hits, deaths, jumps. Drag its pin onto a state to add one; "
                           "give it a condition (a trigger, usually).");
    }
    else if (m_Sel == Sel::Exit) {
        ImGui::SeparatorText("Exit");
        ImGui::TextWrapped("A transition onto Exit says this machine is done (scripts get on_anim_event \"exit\"). It keeps "
                           "playing its state; the transition out of the machine state that has an exit time is then "
                           "taken. Transitions without one leave whenever their conditions hold, from any state inside.");
    }
    else {
        ImGui::SeparatorText("Graph");
        ImGui::TextWrapped("Select a state or an arrow to edit it.");
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("States play a clip, or blend clips along a parameter (walk at 1, run at 4). "
                           "Arrows are transitions: taken when their conditions hold (and the exit time has passed), "
                           "cross-fading for their duration. Layers play their own state machines over a part of the "
                           "skeleton. A state machine state plays a whole machine of its own: double-click it to open it. Give an Animator "
                           "this graph in the Inspector.");
        ImGui::PopStyleColor();
    }

    // live summary
    if (m_Live && m_Layer < (int)m_Live->GraphLayers.size()) {
        const AnimGraphLayerState& rt = m_Live->GraphLayers[m_Layer];
        ImGui::SeparatorText("Live");
        ImGui::TextWrapped("%s: %s", m_LiveName.c_str(), AnimGraphStatePath(*m_Live, (size_t)m_Layer).c_str());
        ImGui::ProgressBar(rt.Phase, ImVec2(-FLT_MIN, 0), nullptr);
        ImGui::TextDisabled("%.2f s in the state%s", rt.StateTime, rt.Fade < 1.0f ? ", cross-fading" : "");
    }

    const auto issues = m_Graph.Issues(m_Clips.empty() ? nullptr : &m_Clips);
    ImGui::SeparatorText(issues.empty() ? "No problems" : "Problems");
    for (const std::string& i : issues) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.35f, 1.0f), "%s", i.c_str());
    if (m_Clips.empty()) ImGui::TextDisabled("Select an entity with an animated model to check clip names.");
}

// A new nested blend space: a 1D blend by the first number parameter over the first two clips (or a 2D one's default)
static AnimBlendSpace NewBlendSpace(const AnimGraph& g, const std::vector<std::string>& clips, AnimStateKind kind) {
    AnimBlendSpace b;
    b.Kind = kind;
    for (const AnimParam& p : g.Params) {
        if (p.Type != AnimParamType::Float) continue;
        if (b.BlendParam.empty()) b.BlendParam = p.Name;
        else if (b.BlendParamY.empty()) { b.BlendParamY = p.Name; break; }
    }
    auto clip = [&](size_t i) { return clips.empty() ? std::string() : clips[i % clips.size()]; };
    if (kind == AnimStateKind::Blend2D) {
        const glm::vec2 at[] = { { 0, 0 }, { 0, 1 }, { 1, 0 }, { 0, -1 }, { -1, 0 } };
        for (size_t i = 0; i < 5; i++) { AnimBlendPoint p{ clip(i), 0.0f, 1.0f }; p.Position = at[i]; b.Points.push_back(p); }
    }
    else for (size_t i = 0; i < 2; i++) b.Points.push_back({ clip(i), (float)i, 1.0f });
    return b;
}

// The points of a blend space (a state's, depth 0, or a nested one): a table of clip / place / speed / offset, then a
// section per nested blend. A point's clip cell is right-clickable to nest a blend there or go back to a clip.
// Returns true when a point was removed (so the 2D plot drops its selection).
bool AnimGraphEditor::DrawBlendPoints(std::vector<AnimBlendPoint>& points, bool twoD, int depth) {
    int remove = -1;
    if (ImGui::BeginTable("##points", twoD ? 6 : 5, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Clip", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        if (twoD) {
            ImGui::TableSetupColumn("X", ImGuiTableColumnFlags_WidthStretch, 0.8f);
            ImGui::TableSetupColumn("Y", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        }
        else ImGui::TableSetupColumn("At", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Speed", ImGuiTableColumnFlags_WidthStretch, twoD ? 0.8f : 1.0f);
        ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 18.0f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < points.size(); i++) {
            AnimBlendPoint& p = points[i];
            ImGui::PushID((int)i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (p.IsNested()) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.82f, 0.75f, 0.95f, 1.0f));
                ImGui::Selectable(PointLabel(p).c_str(), false);
                ImGui::PopStyleColor();
                ImGui::SetItemTooltip("A nested blend (edited below). Right-click to make it a clip again.");
            }
            else { ImGui::SetNextItemWidth(-FLT_MIN); ClipCombo("##clip", p.Clip); }
            if (ImGui::BeginPopupContextItem("##point")) {
                if (!p.IsNested()) {
                    const bool deep = depth + 1 > kMaxBlendDepth;
                    if (ImGui::MenuItem("Nest a 1D blend here", nullptr, false, !deep))
                        p.Nested = { NewBlendSpace(m_Graph, m_Clips, AnimStateKind::Blend1D) };
                    if (ImGui::MenuItem("Nest a 2D blend here", nullptr, false, !deep))
                        p.Nested = { NewBlendSpace(m_Graph, m_Clips, AnimStateKind::Blend2D) };
                }
                else if (ImGui::MenuItem("Make it a clip")) {
                    p.Nested.clear();
                    if (p.Clip.empty() && !m_Clips.empty()) p.Clip = m_Clips.front();
                }
                ImGui::EndPopup();
            }
            if (twoD) {
                ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN); ImGui::DragFloat("##x", &p.Position.x, 0.01f);
                ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN); ImGui::DragFloat("##y", &p.Position.y, 0.01f);
            }
            else { ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN); ImGui::DragFloat("##at", &p.Threshold, 0.01f); }
            ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN); ImGui::DragFloat("##speed", &p.Speed, 0.01f, 0.01f, 10.0f);
            if (p.IsNested()) ImGui::SetItemTooltip("Multiplies the speeds inside the nested blend");
            ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN); ImGui::SliderFloat("##offset", &p.Offset, 0.0f, 1.0f, "%.2f");
            ImGui::SetItemTooltip("Cycle offset (0..1 of the clip, looping states): line up clips that start on\nthe other foot, so blending them doesn't shuffle. Match when each clip's same foot lifts.%s",
                                  p.IsNested() ? "\nOn a nested blend: added to its points' offsets." : "");
            ImGui::TableNextColumn(); if (ImGui::SmallButton("x")) remove = (int)i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove >= 0) points.erase(points.begin() + remove);
    auto place = [&](AnimBlendPoint& p) {
        p.Threshold = points.empty() ? 0.0f : points.back().Threshold + 1.0f;
        if (twoD) {
            // somewhere free: beyond the farthest point, straight ahead
            float far = 0.0f;
            for (const AnimBlendPoint& q : points) far = std::max(far, glm::length(q.Position));
            p.Position = { 0.0f, far + 1.0f };
        }
    };
    if (ImGui::SmallButton("+ Clip")) {
        AnimBlendPoint p{ m_Clips.empty() ? std::string() : m_Clips.front(), 0.0f, 1.0f };
        place(p);
        points.push_back(p);
    }
    if (depth + 1 <= kMaxBlendDepth) {
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Blend")) {
            AnimBlendPoint p;
            place(p);
            p.Nested = { NewBlendSpace(m_Graph, m_Clips, AnimStateKind::Blend1D) };
            points.push_back(p);
        }
        ImGui::SetItemTooltip("A point that plays a blend of its own (a blend tree): e.g. walk and run by speed,\n"
                              "each of them a blend of leaning left / straight / right by turn.");
    }
    // The nested blends, one section each
    for (size_t i = 0; i < points.size(); i++) {
        if (!points[i].IsNested()) continue;
        ImGui::PushID((int)i + 1000);
        const std::string title = "Point " + std::to_string(i + 1) + ": " + PointLabel(points[i]) + "###nested";
        if (ImGui::TreeNodeEx(title.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            DrawBlendSpace(points[i].Nested.front(), depth + 1);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    return remove >= 0;
}

// A nested blend space's own settings (kind, parameters, weights) and its points
void AnimGraphEditor::DrawBlendSpace(AnimBlendSpace& b, int depth) {
    int kind = b.Kind == AnimStateKind::Blend2D ? 1 : 0;
    ImGui::RadioButton("1D", &kind, 0);
    ImGui::SameLine();
    ImGui::RadioButton("2D", &kind, 1);
    const AnimStateKind want = kind == 1 ? AnimStateKind::Blend2D : AnimStateKind::Blend1D;
    if (want != b.Kind) {
        b.Kind = want;
        if (want == AnimStateKind::Blend2D) {
            bool placed = false;
            for (const AnimBlendPoint& p : b.Points) placed |= p.Position != glm::vec2(0.0f);
            if (!placed) for (AnimBlendPoint& p : b.Points) p.Position = { 0.0f, p.Threshold };
        }
        else {
            bool placed = false;
            for (const AnimBlendPoint& p : b.Points) placed |= p.Threshold != b.Points.front().Threshold;
            if (!placed) for (AnimBlendPoint& p : b.Points) p.Threshold = glm::length(p.Position);
        }
    }
    if (b.Kind == AnimStateKind::Blend2D) {
        ParamCombo("X", b.BlendParam, true);
        ParamCombo("Y", b.BlendParamY, true);
        int mode = (int)b.Mode;
        if (ImGui::Combo("Weights", &mode, "Directional\0Cartesian\0")) b.Mode = (AnimBlend2DMode)mode;
    }
    else ParamCombo("Blend by", b.BlendParam, true);
    if (m_Live) {
        std::vector<float> w;
        AnimBlendSpaceWeights(b, m_Graph, *m_Live, w);
        std::string line = "Live:";
        for (size_t i = 0; i < w.size() && i < b.Points.size(); i++)
            if (w[i] > 0.001f) line += " " + PointLabel(b.Points[i]) + " " + std::to_string((int)std::lround(w[i] * 100.0f)) + "%";
        ImGui::TextDisabled("%s", line.c_str());
    }
    DrawBlendPoints(b.Points, b.Kind == AnimStateKind::Blend2D, depth);
}

void AnimGraphEditor::DrawStateProperties(AnimState& s) {
    AnimGraphLayer& L = Machine();
    const bool twoD = s.Kind == AnimStateKind::Blend2D;
    ImGui::SeparatorText(s.Kind == AnimStateKind::Blend1D ? "Blend state (1D)" : twoD ? "Blend state (2D)" :
                         s.Kind == AnimStateKind::Machine ? "State machine" : "State");
    ImGui::PushItemWidth(-110.0f);
    InputString("Name", s.Name);
    int kind = (int)s.Kind;
    ImGui::Combo("Kind", &kind, "Clip\0Blend 1D\0Blend 2D\0State machine\0");
    ImGui::SetItemTooltip("Clip: one clip. Blend: clips mixed by parameters. State machine: a whole machine inside\n"
                          "this state (double-click the node to open it)");
    if (kind != (int)s.Kind) {
        const AnimStateKind was = s.Kind;
        s.Kind = (AnimStateKind)kind;
        if (s.Kind == AnimStateKind::Machine && s.Sub.empty() && s.MachineFile.empty())
            s.Sub.push_back(NewMachine(!s.Clip.empty() ? s.Clip : m_Clips.empty() ? std::string() : m_Clips.front()));
        if (s.Kind == AnimStateKind::Blend1D && s.Points.empty()) {
            s.Points.push_back({ s.Clip, 0.0f, 1.0f });
            s.Points.push_back({ m_Clips.size() > 1 ? m_Clips[1] : std::string(), 1.0f, 1.0f });
        }
        else if (s.Kind == AnimStateKind::Blend2D) {
            if (s.Points.empty()) Default2DPoints(s);
            else if (was == AnimStateKind::Blend1D) {
                bool placed = false;
                for (const AnimBlendPoint& p : s.Points) placed |= p.Position != glm::vec2(0.0f);
                if (!placed) for (AnimBlendPoint& p : s.Points) p.Position = { 0.0f, p.Threshold };   // speeds become forward speeds
            }
        }
        else if (s.Kind == AnimStateKind::Blend1D && was == AnimStateKind::Blend2D) {
            bool placed = false;
            for (const AnimBlendPoint& p : s.Points) placed |= p.Threshold != s.Points.front().Threshold;
            if (!placed) for (AnimBlendPoint& p : s.Points) p.Threshold = glm::length(p.Position);
        }
    }
    if (s.Kind == AnimStateKind::Clip) ClipCombo("Clip", s.Clip);
    else if (s.Kind == AnimStateKind::Machine) {
        // Inline (kept in this graph) or a shared machine file (the first layer of a graph marked "shared machine")
        const std::string preview = s.MachineFile.empty() ? std::string("(inline: in this graph)") : s.MachineFile;
        if (ImGui::BeginCombo("Machine", preview.c_str())) {
            if (ImGui::Selectable("(inline: in this graph)", s.MachineFile.empty()) && !s.MachineFile.empty()) {
                s.MachineFile.clear();
                s.Sub.assign(1, NewMachine(m_Clips.empty() ? std::string() : m_Clips.front()));
            }
            for (const std::string& f : ListFiles()) {
                if (f == m_Path) continue;
                auto g = AnimGraph::Load(m_AssetDir + f);
                if (!g || !g->SubGraph) continue;
                if (ImGui::Selectable(f.c_str(), f == s.MachineFile)) { s.MachineFile = f; s.Sub.clear(); }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Inline: the machine is part of this graph. A file: a graph marked \"Shared machine\"\n"
                              "(its first layer), used by every graph that names it: edit it once, all of them change");
        if (s.IsShared()) {
            if (ImGui::Button("Open file")) OpenMachine(s.Id);
            ImGui::SetItemTooltip("Edit the shared machine (a button above the canvas comes back here)");
            ImGui::TextDisabled("Its parameters this graph lacks are added when it is used, so scripts can set\nthem too. Entering it starts at its entry state.");
        }
        else {
            const AnimGraphLayer* m = s.Sub.empty() ? nullptr : &s.Sub.front();
            const AnimState* entry = m ? m->Find(m->Entry) : nullptr;
            ImGui::TextDisabled("%zu state(s) inside, starting in %s", m ? m->States.size() : 0, entry ? entry->Name.c_str() : "(nothing)");
            if (ImGui::Button("Open")) OpenMachine(s.Id);
            ImGui::SetItemTooltip("Edit the machine inside (or double-click the node). Backspace comes back up.");
            ImGui::SameLine();
            if (ImGui::Button("Make shared")) { MakeShared(s); ImGui::PopItemWidth(); return; }
            ImGui::SetItemTooltip("Move this machine into a file of its own (AnimGraphs/<name>.json), so other graphs\n"
                                  "and layers can use the same one");
            ImGui::TextDisabled("Entering it starts at its entry state. A transition out with an exit time waits\n"
                                "for it to reach Exit; one without leaves from any state inside.");
        }
    }
    else {
        auto liveValue = [&](const std::string& param) {
            if (!m_Live || param.empty()) return;
            if (auto it = m_Live->Params.find(param); it != m_Live->Params.end())
                ImGui::TextDisabled("Live value: %.2f", it->second);
        };
        if (!twoD) {
            ParamCombo("Blend by", s.BlendParam, true);
            ImGui::SetItemTooltip("A number parameter: each clip below plays alone at its threshold, the two around\n"
                                  "the value blend (and stay in step), beyond either end the end clip plays");
            liveValue(s.BlendParam);
        }
        else {
            ParamCombo("X", s.BlendParam, true);
            ImGui::SetItemTooltip("The horizontal parameter (sideways speed, for locomotion)");
            ParamCombo("Y", s.BlendParamY, true);
            ImGui::SetItemTooltip("The vertical parameter (forward speed, for locomotion)");
            int mode = (int)s.Mode;
            if (ImGui::Combo("Weights", &mode, "Directional\0Cartesian\0")) s.Mode = (AnimBlend2DMode)mode;
            ImGui::SetItemTooltip("Directional: the points are velocities (idle at 0, walks and runs around it); between\n"
                                  "two directions the speed is kept. Cartesian: plain distances, for anything else.");
            DrawBlend2DPlot(s);
        }
        if (DrawBlendPoints(s.Points, twoD, 0)) m_PlotPoint = -1;
    }
    ImGui::DragFloat("Speed", &s.Speed, 0.01f, -5.0f, 10.0f);
    ParamCombo("Speed x", s.SpeedParam, true, "(nothing)");
    ImGui::SetItemTooltip("Multiply the speed by a parameter (a walk that speeds up with the character)");
    if (s.Kind != AnimStateKind::Machine) {
        ImGui::Checkbox("Loop", &s.Loop);
        ImGui::SetItemTooltip("Off: play once and hold the last frame (fires \"end\"); use an exit time to move on");
    }
    ImGui::PopItemWidth();
    if (L.Entry != s.Id) { if (ImGui::Button("Set as Entry")) L.Entry = s.Id; ImGui::SameLine(); }
    if (m_Live) { if (ImGui::Button("Play now")) AnimGraphPlayState(*m_Live, (size_t)m_Layer, LivePath(s.Name), 0.2f); ImGui::SameLine(); }
    if (ImGui::Button("Delete state")) { RemoveState(s.Id); Commit(); return; }

    ImGui::SeparatorText("Transitions out");
    bool any = false;
    for (int i = 0; i < (int)L.Transitions.size(); i++) {
        const AnimTransition& t = L.Transitions[i];
        if (t.From != s.Id) continue;
        any = true;
        const AnimState* to = L.Find(t.To);
        std::string label = "-> " + (t.To == AnimTransition::Exit ? std::string("Exit") : to ? to->Name : std::string("?"));
        for (size_t c = 0; c < t.Conditions.size(); c++) label += (c ? " and " : "  if ") + ConditionText(t.Conditions[c], m_Graph);
        if (t.HasExitTime) { char b[32]; std::snprintf(b, sizeof(b), "  (after %.0f%%)", t.ExitTime * 100.0f); label += b; }
        ImGui::PushID(i);
        if (ImGui::Selectable(label.c_str())) { m_Sel = Sel::Transition; m_SelTransition = i; }
        ImGui::PopID();
    }
    if (!any) ImGui::TextDisabled("None: drag this state's pin onto another");
}

// The 2D blend's plane: its points (dot size = weight now), the value being blended (the live animator's
// parameters, else a probe), and a shading of the weight of the point under the pointer (else the last one
// dragged). Drag a point to move it (Ctrl: snap to the grid), drag anywhere else to move the value (live: it
// sets the animator's parameters).
void AnimGraphEditor::DrawBlend2DPlot(AnimState& s) {
    if (m_PlotState != s.Id) { m_PlotState = s.Id; m_PlotPoint = -1; m_PlotDrag = -2; }
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = std::clamp(StableAvailWidth() * 0.8f, 160.0f, 320.0f);   // (not from w: a scrollbar coming and going would flicker)
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1 = Add(p0, ImVec2(w, h));
    ImGui::InvisibleButton("##plot2d", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // the value
    glm::vec2 value = m_Probe;
    auto liveParam = [&](const std::string& n) -> float* {
        if (!m_Live || n.empty()) return nullptr;
        auto it = m_Live->Params.find(n);
        return it != m_Live->Params.end() ? &it->second : nullptr;
    };
    float* liveX = liveParam(s.BlendParam);
    float* liveY = liveParam(s.BlendParamY);
    if (liveX) value.x = *liveX;
    if (liveY) value.y = *liveY;

    // the view: centred on the origin, the same scale both ways, kept while dragging (else it would run away)
    if (m_PlotDrag == -2) {
        float extent = 1.0f;
        for (const AnimBlendPoint& p : s.Points) extent = std::max({ extent, std::abs(p.Position.x), std::abs(p.Position.y) });
        extent = std::max({ extent, std::abs(value.x), std::abs(value.y) });
        m_PlotExtent = extent * 1.2f;
    }
    const float scale = std::min(w, h) * 0.5f / m_PlotExtent;
    const ImVec2 mid((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
    auto toScreen = [&](glm::vec2 v) { return ImVec2(mid.x + v.x * scale, mid.y - v.y * scale); };
    auto toPlane = [&](ImVec2 q) { return glm::vec2((q.x - mid.x) / scale, (mid.y - q.y) / scale); };
    const float step = std::pow(10.0f, std::floor(std::log10(m_PlotExtent))) * (m_PlotExtent / std::pow(10.0f, std::floor(std::log10(m_PlotExtent))) < 2.5f ? 0.5f : 1.0f);

    std::vector<glm::vec2> pts;
    for (const AnimBlendPoint& p : s.Points) pts.push_back(p.Position);
    std::vector<float> weights;
    AnimBlend2DWeights(pts, value, s.Mode, weights);

    // the point under the pointer
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    int under = -1;
    float best = 9.0f;
    for (size_t i = 0; i < pts.size(); i++) {
        const float d = Len(Sub(toScreen(pts[i]), mouse));
        if (d < best) { best = d; under = (int)i; }
    }
    if (!hovered && !active) under = -1;

    // interaction
    if (ImGui::IsItemActivated()) m_PlotDrag = under;          // -1: the value
    if (active && m_PlotDrag >= 0 && m_PlotDrag < (int)s.Points.size()) {
        glm::vec2 at = toPlane(mouse);
        if (ImGui::GetIO().KeyCtrl) at = glm::round(at / (step * 0.5f)) * (step * 0.5f);
        s.Points[m_PlotDrag].Position = at;
        pts[m_PlotDrag] = at;
        m_PlotPoint = m_PlotDrag;
        AnimBlend2DWeights(pts, value, s.Mode, weights);
    }
    else if (active && m_PlotDrag == -1) {
        value = toPlane(mouse);
        m_Probe = value;
        if (m_Live) {
            if (!s.BlendParam.empty()) m_Live->Params[s.BlendParam] = value.x;
            if (!s.BlendParamY.empty()) m_Live->Params[s.BlendParamY] = value.y;
        }
        AnimBlend2DWeights(pts, value, s.Mode, weights);
    }
    if (!active) m_PlotDrag = -2;

    // background, the weight field of one point, grid, axes
    dl->PushClipRect(p0, p1, true);
    dl->AddRectFilled(p0, p1, IM_COL32(24, 26, 31, 255), 4.0f);
    const int shade = under >= 0 ? under : m_PlotPoint;
    if (shade >= 0 && shade < (int)pts.size()) {
        constexpr int kCells = 40;
        const float cw = w / kCells, ch = h / kCells;
        std::vector<float> fw;
        for (int y = 0; y < kCells; y++)
            for (int x = 0; x < kCells; x++) {
                const ImVec2 c0(p0.x + x * cw, p0.y + y * ch);
                AnimBlend2DWeights(pts, toPlane(Add(c0, ImVec2(cw * 0.5f, ch * 0.5f))), s.Mode, fw);
                const float v = fw[shade];
                if (v > 0.002f) dl->AddRectFilled(c0, Add(c0, ImVec2(cw + 0.5f, ch + 0.5f)), IM_COL32(90, 170, 255, (int)(v * 110.0f)));
            }
    }
    const float reach = std::max(w, h) * 0.5f / scale;          // plane units from the middle to the far edge
    for (int k = 1; k * step <= reach && k < 200; k++)
        for (float g : { k * step, -k * step }) {
            const ImVec2 vx = toScreen({ g, 0.0f }), hy = toScreen({ 0.0f, g });
            dl->AddLine(ImVec2(vx.x, p0.y), ImVec2(vx.x, p1.y), IM_COL32(255, 255, 255, 14));
            dl->AddLine(ImVec2(p0.x, hy.y), ImVec2(p1.x, hy.y), IM_COL32(255, 255, 255, 14));
        }
    dl->AddLine(ImVec2(p0.x, mid.y), ImVec2(p1.x, mid.y), IM_COL32(230, 90, 90, 90));
    dl->AddLine(ImVec2(mid.x, p0.y), ImVec2(mid.x, p1.y), IM_COL32(110, 200, 110, 90));
    dl->AddText(ImVec2(p1.x - 14.0f - ImGui::CalcTextSize(s.BlendParam.c_str()).x, mid.y - ImGui::GetFontSize() - 2.0f),
                IM_COL32(230, 120, 120, 200), s.BlendParam.c_str());
    dl->AddText(ImVec2(mid.x + 5.0f, p0.y + 3.0f), IM_COL32(130, 210, 130, 200), s.BlendParamY.c_str());
    if (s.Mode == AnimBlend2DMode::Directional) {                // rings at the points' speeds: what Directional blends along
        std::set<int> rings;
        for (const glm::vec2& p : pts) if (glm::length(p) > 1e-3f) rings.insert((int)std::round(glm::length(p) * 100.0f));
        for (int r : rings) dl->AddCircle(mid, r * 0.01f * scale, IM_COL32(255, 255, 255, 22), 64);
    }

    // points
    for (size_t i = 0; i < pts.size(); i++) {
        const ImVec2 c = toScreen(pts[i]);
        const float wt = i < weights.size() ? weights[i] : 0.0f;
        const bool hot = (int)i == under || (int)i == m_PlotDrag;
        dl->AddCircleFilled(c, 4.0f + 7.0f * std::sqrt(wt), wt > 0.001f ? IM_COL32(110, 220, 130, 255) : IM_COL32(150, 155, 170, 255));
        dl->AddCircle(c, 4.0f + 7.0f * std::sqrt(wt) + 1.5f, hot ? IM_COL32(255, 200, 80, 255) : IM_COL32(0, 0, 0, 160), 0, hot ? 2.0f : 1.0f);
        char label[96];
        const std::string name = PointLabel(s.Points[i]);
        if (wt > 0.001f) std::snprintf(label, sizeof(label), "%s %.0f%%", name.c_str(), wt * 100.0f);
        else std::snprintf(label, sizeof(label), "%s", name.c_str());
        const float lw = ImGui::CalcTextSize(label).x, rad = 9.0f + 7.0f * std::sqrt(wt);
        const float lx = c.x + rad + lw > p1.x - 4.0f ? c.x - rad - lw : c.x + rad;    // flip left at the right edge
        dl->AddText(ImVec2(lx, c.y - ImGui::GetFontSize() * 0.5f), wt > 0.001f ? IM_COL32(230, 240, 230, 240) : IM_COL32(170, 175, 185, 200), label);
    }
    // the value
    const ImVec2 v = toScreen(value);
    const ImU32 vc = m_Live ? IM_COL32(255, 170, 60, 255) : IM_COL32(255, 210, 120, 230);
    dl->AddLine(ImVec2(v.x - 7, v.y), ImVec2(v.x + 7, v.y), vc, 2.0f);
    dl->AddLine(ImVec2(v.x, v.y - 7), ImVec2(v.x, v.y + 7), vc, 2.0f);
    dl->AddCircle(v, 4.0f, vc, 0, 1.5f);
    dl->PopClipRect();
    dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 30), 4.0f);

    ImGui::TextDisabled("%s (%.2f, %.2f)%s", m_Live ? "Live" : "Try", value.x, value.y,
                        under >= 0 ? "  -  drag the point (Ctrl snaps)" : "  -  drag to move the cross");
}

void AnimGraphEditor::DrawTransitionProperties(int index) {
    AnimGraphLayer& L = Machine();
    AnimTransition& t = L.Transitions[index];
    const AnimState* from = L.Find(t.From);
    const AnimState* to = L.Find(t.To);
    ImGui::SeparatorText("Transition");
    const char* toName = t.To == AnimTransition::Exit ? "Exit" : to ? to->Name.c_str() : "?";
    ImGui::Text("%s  ->  %s", t.From == AnimTransition::AnyState ? "Any State" : from ? from->Name.c_str() : "?", toName);
    ImGui::PushItemWidth(-110.0f);
    if (ImGui::BeginCombo("To", toName)) {
        for (const AnimState& s : L.States)
            if (ImGui::Selectable(s.Name.c_str(), s.Id == t.To)) t.To = s.Id;
        if (ExitShown() && ImGui::Selectable("Exit (the machine is done)", t.To == AnimTransition::Exit)) t.To = AnimTransition::Exit;
        ImGui::EndCombo();
    }
    if (t.To == AnimTransition::Exit)
        ImGui::TextDisabled("Going to Exit keeps the state playing and lets the machine\nstate's transition with an exit time leave.");
    ImGui::DragFloat("Blend", &t.Duration, 0.005f, 0.0f, 5.0f, "%.2f s");
    ImGui::SetItemTooltip("Cross-fade time");
    ImGui::Checkbox("Exit time", &t.HasExitTime);
    ImGui::SetItemTooltip("Wait until the state has played this far (a share of its length) before moving on.\n"
                          "Alone (no conditions): move on when it gets there, like the end of an attack.");
    if (t.HasExitTime) {
        if (from && from->Kind == AnimStateKind::Machine) ImGui::TextDisabled("Waits for the machine inside to reach Exit");
        else ImGui::SliderFloat("At", &t.ExitTime, 0.0f, 1.0f, "%.2f of the state");
    }

    ImGui::SeparatorText("Conditions (all must hold)");
    int remove = -1;
    for (size_t i = 0; i < t.Conditions.size(); i++) {
        AnimCondition& c = t.Conditions[i];
        ImGui::PushID((int)i);
        const AnimParam* p = m_Graph.FindParam(c.Param);
        // live: does it hold right now?
        if (m_Live) {
            bool holds = false;
            if (p) {
                auto it = m_Live->Params.find(c.Param);
                const float v = it != m_Live->Params.end() ? it->second : p->Default;
                switch (c.Op) {
                case AnimCondOp::Greater: holds = v > c.Value; break;
                case AnimCondOp::Less: holds = v < c.Value; break;
                case AnimCondOp::Equal: holds = std::abs(v - c.Value) < 1e-4f; break;
                case AnimCondOp::NotEqual: holds = std::abs(v - c.Value) >= 1e-4f; break;
                case AnimCondOp::IsTrue: holds = v > 0.5f; break;
                case AnimCondOp::IsFalse: holds = v <= 0.5f; break;
                }
            }
            ImGui::TextColored(holds ? ImVec4(0.45f, 0.9f, 0.5f, 1.0f) : ImVec4(0.9f, 0.4f, 0.35f, 1.0f), holds ? "yes" : "no ");
            ImGui::SameLine();
        }
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.42f);
        if (ParamCombo("##param", c.Param, false)) {
            p = m_Graph.FindParam(c.Param);
            if (p && (p->Type == AnimParamType::Bool || p->Type == AnimParamType::Trigger)) c.Op = AnimCondOp::IsTrue;
            else if (c.Op == AnimCondOp::IsTrue || c.Op == AnimCondOp::IsFalse) c.Op = AnimCondOp::Greater;
        }
        ImGui::SameLine();
        if (p && p->Type == AnimParamType::Trigger) ImGui::TextDisabled("is fired");
        else if (p && p->Type == AnimParamType::Bool) {
            ImGui::SetNextItemWidth(-28.0f);
            int op = c.Op == AnimCondOp::IsFalse ? 1 : 0;
            if (ImGui::Combo("##op", &op, "is true\0is false\0")) c.Op = op ? AnimCondOp::IsFalse : AnimCondOp::IsTrue;
        }
        else {
            ImGui::SetNextItemWidth(48.0f);
            int op = std::min((int)c.Op, 3);
            if (ImGui::Combo("##op", &op, ">\0<\0==\0!=\0")) c.Op = (AnimCondOp)op;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-28.0f);
            if (p && p->Type == AnimParamType::Int) { int v = (int)c.Value; if (ImGui::DragInt("##v", &v)) c.Value = (float)v; }
            else ImGui::DragFloat("##v", &c.Value, 0.01f);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = (int)i;
        ImGui::PopID();
    }
    if (remove >= 0) t.Conditions.erase(t.Conditions.begin() + remove);
    if (ImGui::SmallButton("+ Condition")) {
        AnimCondition c;
        if (!m_Graph.Params.empty()) {
            c.Param = m_Graph.Params.front().Name;
            const AnimParamType type = m_Graph.Params.front().Type;
            if (type == AnimParamType::Bool || type == AnimParamType::Trigger) c.Op = AnimCondOp::IsTrue;
        }
        t.Conditions.push_back(c);
    }
    if (t.Conditions.empty() && !t.HasExitTime) ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "No conditions and no exit time: never taken");
    ImGui::PopItemWidth();

    ImGui::SeparatorText("Order");
    ImGui::TextDisabled("When several could be taken, the first in the list wins");
    if (ImGui::SmallButton("Earlier") && index > 0) { std::swap(L.Transitions[index], L.Transitions[index - 1]); m_SelTransition = index - 1; Commit(); return; }
    ImGui::SameLine();
    if (ImGui::SmallButton("Later") && index + 1 < (int)L.Transitions.size()) { std::swap(L.Transitions[index], L.Transitions[index + 1]); m_SelTransition = index + 1; Commit(); return; }
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete transition")) { RemoveTransition(index); Commit(); }
}

// ------------------------------------------------------------------ dialogs
void AnimGraphEditor::DrawPopups() {
    if (m_AskUnsaved) { ImGui::OpenPopup("Unsaved animation graph"); m_AskUnsaved = false; }
    if (ImGui::BeginPopupModal("Unsaved animation graph", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s has unsaved changes.", m_Path.empty() ? "This graph" : m_Path.c_str());
        auto proceed = [&](bool discarded) {
            // Animators using it were playing the unsaved edits: back to the file
            if (discarded && !m_Path.empty() && OnChanged)
                if (auto g = AnimGraph::Load(m_AssetDir + m_Path)) OnChanged(m_Path, g);
            m_SavedText = m_Graph.ToJson().dump();
            if (m_PendingNew) New(); else Load(m_PendingOpen);
            ImGui::CloseCurrentPopup();
        };
        if (!m_Path.empty() && ImGui::Button("Save", ImVec2(100, 0))) { if (SaveTo(m_Path)) proceed(false); }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(100, 0))) proceed(true);
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (m_AskSaveAs) {
        ImGui::OpenPopup("Save animation graph as");
        m_AskSaveAs = false;
        const std::string stem = m_Path.empty() ? std::string("new_graph") : fs::path(m_Path).stem().string();
        std::snprintf(m_SaveAsName, sizeof(m_SaveAsName), "%s", stem.c_str());
    }
    if (ImGui::BeginPopupModal("Save animation graph as", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Assets/AnimGraphs/");
        ImGui::SameLine(0, 0);
        ImGui::SetNextItemWidth(220);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputText(".json", m_SaveAsName, sizeof(m_SaveAsName), ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::TextDisabled("Then pick it as the Graph of an Animator (Inspector)");
        if ((ImGui::Button("Save", ImVec2(100, 0)) || enter) && m_SaveAsName[0]) {
            SaveTo(std::string("AnimGraphs/") + m_SaveAsName + ".json");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}
