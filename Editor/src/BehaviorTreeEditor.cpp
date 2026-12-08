#include "BehaviorTreeEditor.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;
using json = nlohmann::json;
using namespace Engine;

namespace {
    constexpr float kNodeW = 200.0f, kNodeH = 62.0f, kHeaderH = 22.0f, kPinR = 6.0f;

    ImVec2 Add(ImVec2 a, ImVec2 b) { return ImVec2(a.x + b.x, a.y + b.y); }
    ImVec2 Sub(ImVec2 a, ImVec2 b) { return ImVec2(a.x - b.x, a.y - b.y); }
    ImVec2 Mul(ImVec2 a, float s) { return ImVec2(a.x * s, a.y * s); }
    bool Inside(ImVec2 p, ImVec2 mn, ImVec2 mx) { return p.x >= mn.x && p.y >= mn.y && p.x <= mx.x && p.y <= mx.y; }
    float Dist2(ImVec2 a, ImVec2 b) { const ImVec2 d = Sub(a, b); return d.x * d.x + d.y * d.y; }

    ImU32 HeaderColor(BTKind k) {
        if (BehaviorTree::IsComposite(k)) return IM_COL32(60, 92, 150, 255);
        if (BehaviorTree::IsDecorator(k)) return IM_COL32(118, 72, 150, 255);
        if (k == BTKind::Condition) return IM_COL32(150, 120, 40, 255);
        if (k == BTKind::Subtree) return IM_COL32(40, 120, 140, 255);
        return IM_COL32(52, 128, 88, 255);
    }

    // What a node does, in a line or two
    std::string Summary(const BTNode& n) {
        char buf[64];
        switch (n.Kind) {
        case BTKind::Sequence: return n.Reactive ? "in turn, checks earlier ones again" : "in turn until one fails";
        case BTKind::Selector: return n.Reactive ? "first that works, re-checked" : "first that succeeds";
        case BTKind::Parallel: return n.RequireAll ? "all at once, all must succeed" : "all at once, one success is enough";
        case BTKind::Inverter: return "success <-> failure";
        case BTKind::Succeeder: return "always succeeds";
        case BTKind::Failer: return "always fails";
        case BTKind::Repeat:
            std::snprintf(buf, sizeof(buf), "%s%s", n.Count ? (std::to_string(n.Count) + " times").c_str() : "forever", n.UntilFail ? ", until it fails" : "");
            return buf;
        case BTKind::Cooldown: std::snprintf(buf, sizeof(buf), "then fails for %.2g s", n.Seconds); return buf;
        case BTKind::Timeout: std::snprintf(buf, sizeof(buf), "fails after %.2g s", n.Seconds); return buf;
        case BTKind::If: case BTKind::Condition: return n.Code.empty() ? "(no condition)" : n.Code;
        case BTKind::Action: return !n.Call.empty() ? n.Call + "(self, bb, mem, dt)" : n.Code.empty() ? "(does nothing)" : n.Code;
        case BTKind::Wait:
            if (n.Random > 0.0f) std::snprintf(buf, sizeof(buf), "%.2g to %.2g s", n.Seconds, n.Seconds + n.Random);
            else std::snprintf(buf, sizeof(buf), "%.2g s", n.Seconds);
            return buf;
        case BTKind::MoveTo: std::snprintf(buf, sizeof(buf), " at %.2g m/s", n.Speed); return (n.Target.empty() ? "?" : n.Target) + buf;
        case BTKind::LookAt: return n.Target.empty() ? "?" : n.Target;
        case BTKind::PlayState: return n.Key.empty() ? "?" : n.Key;
        case BTKind::SetParam: case BTKind::Set: return (n.Key.empty() ? "?" : n.Key) + " = " + (n.Code.empty() ? "nil" : n.Code);
        case BTKind::Log: return "\"" + n.Code + "\"";
        case BTKind::Subtree: return n.File.empty() ? "(no tree)" : "runs " + std::filesystem::path(n.File).filename().string();
        default: return "";
        }
    }

    int ResizeCallback(ImGuiInputTextCallbackData* d) {
        if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* s = static_cast<std::string*>(d->UserData);
            s->resize(d->BufTextLen);
            d->Buf = s->data();
        }
        return 0;
    }
}

BehaviorTreeEditor::BehaviorTreeEditor(std::string assetDir) : m_AssetDir(std::move(assetDir)) { New(); }

// ------------------------------------------------------------------ file
bool BehaviorTreeEditor::Load(const std::string& path) {
    std::ifstream in(fs::u8path(m_AssetDir + path), std::ios::binary);
    if (!in) { m_Status = "Can't open " + path; return false; }
    const json j = json::parse(in, nullptr, false);
    BehaviorTree t;
    std::string err = j.is_discarded() ? "not valid JSON" : "";
    if (err.empty()) BehaviorTreeFromJson(j, t, err);
    if (!err.empty()) { m_Status = path + ": " + err; return false; }
    m_Tree = std::move(t);
    m_Path = path;
    m_SavedText = BehaviorTreeToJson(m_Tree).dump();
    m_Published = m_SavedText;
    m_BlackboardText = m_Tree.Blackboard.dump(2);
    m_BlackboardBad = false;
    m_Selected = 0;
    ResetHistory();
    m_FrameNext = true;
    m_Status = "Opened " + path;
    return true;
}

bool BehaviorTreeEditor::SaveTo(const std::string& path) {
    std::error_code ec;
    fs::create_directories(fs::u8path(m_AssetDir + path).parent_path(), ec);
    SortChildren();
    const json j = BehaviorTreeToJson(m_Tree);
    {
        std::ofstream out(fs::u8path(m_AssetDir + path), std::ios::binary);
        if (!out) { m_Status = "Can't write " + path; return false; }
        out << j.dump(2);
        if (!out) { m_Status = "Can't write " + path; return false; }
    }
    const bool renamed = path != m_Path;
    m_Path = path;
    m_SavedText = j.dump();
    m_Status = "Saved " + path;
    if (renamed) m_Published.clear();
    Publish();
    return true;
}

bool BehaviorTreeEditor::SaveIfNamed() { return !m_Path.empty() && SaveTo(m_Path); }
bool BehaviorTreeEditor::IsDirty() const { return BehaviorTreeToJson(m_Tree).dump() != m_SavedText; }

std::vector<std::string> BehaviorTreeEditor::ListFiles() const {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& f : fs::recursive_directory_iterator(fs::u8path(m_AssetDir + "BehaviorTrees"), ec))
        if (f.path().extension() == ".json")
            out.push_back("BehaviorTrees/" + fs::relative(f.path(), fs::u8path(m_AssetDir + "BehaviorTrees"), ec).generic_string());
    std::sort(out.begin(), out.end());
    return out;
}

void BehaviorTreeEditor::New() {
    if (!m_Tree.Nodes.empty() && IsDirty()) { m_PendingNew = true; m_PendingOpen.clear(); m_AskUnsaved = true; return; }
    m_Tree = BehaviorTree();
    m_Path.clear();
    BTNode& root = AddNode(BTKind::Selector, ImVec2(200, 40));
    m_Tree.Root = root.Id;
    m_SavedText = BehaviorTreeToJson(m_Tree).dump();
    m_Published = m_SavedText;
    m_BlackboardText = "{}";
    m_BlackboardBad = false;
    m_Selected = 0;
    ResetHistory();
    m_FrameNext = true;
    m_Status = "New behaviour tree";
}

void BehaviorTreeEditor::Open(const std::string& path) {
    if (!m_Tree.Nodes.empty() && IsDirty() && path != m_Path) { m_PendingOpen = path; m_PendingNew = false; m_AskUnsaved = true; return; }
    Load(path);
}

void BehaviorTreeEditor::SelectNamed(const std::string& name) {
    for (const auto& n : m_Tree.Nodes) if (n.Name == name) { m_Selected = n.Id; return; }
}

void BehaviorTreeEditor::Publish() {
    if (m_Path.empty() || !OnChanged) return;
    const std::string s = BehaviorTreeToJson(m_Tree).dump();
    if (s == m_Published) return;
    m_Published = s;
    auto copy = std::make_shared<BehaviorTree>(m_Tree);
    copy->Reindex();
    OnChanged(m_Path, copy);
}

// ------------------------------------------------------------------ tree
BTNode& BehaviorTreeEditor::AddNode(BTKind kind, ImVec2 pos) {
    BTNode n;
    n.Id = m_Tree.NewId();
    n.Kind = kind;
    n.Pos = { pos.x, pos.y };
    if (kind == BTKind::LookAt) n.Speed = 360.0f;
    m_Tree.Nodes.push_back(n);
    m_Tree.Reindex();
    return *m_Tree.Find(n.Id);
}

void BehaviorTreeEditor::Detach(int id) {
    for (auto& n : m_Tree.Nodes) n.Children.erase(std::remove(n.Children.begin(), n.Children.end(), id), n.Children.end());
}

void BehaviorTreeEditor::Remove(int id) {
    Detach(id);
    m_Tree.Nodes.erase(std::remove_if(m_Tree.Nodes.begin(), m_Tree.Nodes.end(), [&](const BTNode& n) { return n.Id == id; }), m_Tree.Nodes.end());
    m_Tree.Reindex();
    if (m_Tree.Root == id) m_Tree.Root = 0;
    if (m_Selected == id) m_Selected = 0;
}

void BehaviorTreeEditor::SortChildren() {
    for (auto& n : m_Tree.Nodes)
        std::stable_sort(n.Children.begin(), n.Children.end(), [&](int a, int b) {
            const BTNode* na = m_Tree.Find(a); const BTNode* nb = m_Tree.Find(b);
            return na && nb && na->Pos.x < nb->Pos.x;
        });
}

// Lays the tree out: leaves side by side, each parent centred over its children
void BehaviorTreeEditor::Tidy() {
    SortChildren();
    std::unordered_set<int> placed;
    float nextX = 0.0f;
    std::function<float(int, int)> place = [&](int id, int depth) -> float {
        BTNode* n = Find(id);
        if (!n || !placed.insert(id).second) return nextX;
        std::vector<float> xs;
        for (int c : n->Children) if (Find(c) && !placed.count(c)) xs.push_back(place(c, depth + 1));
        float x;
        if (xs.empty()) { x = nextX; nextX += kNodeW + 30.0f; }
        else x = (xs.front() + xs.back()) * 0.5f;
        n->Pos = { x, depth * (kNodeH + 60.0f) };
        return x;
    };
    place(m_Tree.Root, 0);
    float y = 0.0f;
    for (auto& n : m_Tree.Nodes)                     // what isn't under the root goes in a row below
        if (!placed.count(n.Id) && !m_Tree.ParentOf(n.Id)) { nextX = 0.0f; y = 0; for (auto& m : m_Tree.Nodes) if (placed.count(m.Id)) y = std::max(y, m.Pos.y); place(n.Id, (int)(y / (kNodeH + 60.0f)) + 2); }
    FrameAll();
}

BehaviorTreeEditor::Geo BehaviorTreeEditor::Layout(const BTNode& n) const {
    Geo g;
    g.Min = ToScreen(ImVec2(n.Pos.x, n.Pos.y));
    g.Max = Add(g.Min, Mul(ImVec2(kNodeW, kNodeH), m_Zoom));
    g.In = ImVec2((g.Min.x + g.Max.x) * 0.5f, g.Min.y);
    g.Out = ImVec2(g.In.x, g.Max.y);
    return g;
}

int BehaviorTreeEditor::NodeAt(ImVec2 p) const {
    for (auto it = m_Tree.Nodes.rbegin(); it != m_Tree.Nodes.rend(); ++it) {
        const Geo g = Layout(*it);
        if (Inside(p, g.Min, g.Max)) return it->Id;
    }
    return 0;
}

bool BehaviorTreeEditor::OutAt(ImVec2 p, int& node) const {
    const float r = (kPinR + 4.0f) * m_Zoom;
    for (const auto& n : m_Tree.Nodes) {
        if (BehaviorTree::MaxChildren(n.Kind) == 0) continue;
        if (Dist2(p, Layout(n).Out) <= r * r) { node = n.Id; return true; }
    }
    return false;
}

// ------------------------------------------------------------------ undo
void BehaviorTreeEditor::ResetHistory() {
    m_History.assign(1, BehaviorTreeToJson(m_Tree).dump());
    m_HistoryPos = 0;
}

void BehaviorTreeEditor::Commit() {
    SortChildren();
    const std::string s = BehaviorTreeToJson(m_Tree).dump();
    if (m_HistoryPos < 0 || m_History[m_HistoryPos] != s) {
        m_History.resize(m_HistoryPos + 1);
        m_History.push_back(s);
        if (m_History.size() > 200) m_History.erase(m_History.begin());
        m_HistoryPos = (int)m_History.size() - 1;
    }
    Publish();
}

void BehaviorTreeEditor::Undo() {
    Commit();
    if (m_HistoryPos <= 0) return;
    std::string err;
    BehaviorTreeFromJson(json::parse(m_History[--m_HistoryPos]), m_Tree, err);
    m_BlackboardText = m_Tree.Blackboard.dump(2);
    if (!Find(m_Selected)) m_Selected = 0;
    Publish();
}

void BehaviorTreeEditor::Redo() {
    if (m_HistoryPos + 1 >= (int)m_History.size()) return;
    std::string err;
    BehaviorTreeFromJson(json::parse(m_History[++m_HistoryPos]), m_Tree, err);
    m_BlackboardText = m_Tree.Blackboard.dump(2);
    if (!Find(m_Selected)) m_Selected = 0;
    Publish();
}

// ------------------------------------------------------------------ view
ImVec2 BehaviorTreeEditor::ToScreen(ImVec2 c) const { return Add(Add(m_CanvasMin, m_Pan), Mul(c, m_Zoom)); }
ImVec2 BehaviorTreeEditor::ToCanvas(ImVec2 s) const { return Mul(Sub(Sub(s, m_CanvasMin), m_Pan), 1.0f / m_Zoom); }

void BehaviorTreeEditor::FrameAll() {
    if (m_Tree.Nodes.empty() || m_CanvasSize.x <= 0) return;
    ImVec2 mn(FLT_MAX, FLT_MAX), mx(-FLT_MAX, -FLT_MAX);
    for (const auto& n : m_Tree.Nodes) {
        mn = ImVec2(std::min(mn.x, n.Pos.x), std::min(mn.y, n.Pos.y));
        mx = ImVec2(std::max(mx.x, n.Pos.x + kNodeW), std::max(mx.y, n.Pos.y + kNodeH));
    }
    const float zx = (m_CanvasSize.x - 80) / std::max(1.0f, mx.x - mn.x), zy = (m_CanvasSize.y - 80) / std::max(1.0f, mx.y - mn.y);
    m_Zoom = std::clamp(std::min(zx, zy), 0.2f, 1.2f);
    const ImVec2 size = Mul(Sub(mx, mn), m_Zoom);
    m_Pan = Sub(ImVec2((m_CanvasSize.x - size.x) * 0.5f, 40.0f), Mul(mn, m_Zoom));
}

bool BehaviorTreeEditor::InputString(const char* label, std::string& s, bool multiline, float height) {
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_CallbackResize;
    const bool changed = multiline
        ? ImGui::InputTextMultiline(label, s.data(), s.capacity() + 1, ImVec2(-1, height), flags, ResizeCallback, &s)
        : ImGui::InputText(label, s.data(), s.capacity() + 1, flags, ResizeCallback, &s);
    if (ImGui::IsItemDeactivatedAfterEdit()) m_WantCommit = true;
    return changed;
}

// ------------------------------------------------------------------ window
void BehaviorTreeEditor::Draw(bool* open) {
    const std::string name = m_Path.empty() ? std::string("(unsaved)") : fs::path(m_Path).filename().string();
    const std::string title = "Behavior Tree Editor - " + name + (IsDirty() ? " *" : "") + "###BehaviorTreeEditor";
    ImGui::SetNextWindowSize(ImVec2(1150, 720), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(title.c_str(), open, ImGuiWindowFlags_MenuBar)) { m_Focused = false; ImGui::End(); return; }
    m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

    const ImGuiIO& io = ImGui::GetIO();
    if (m_Focused) {
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) { if (m_Path.empty()) m_AskSaveAs = true; else SaveTo(m_Path); }
        if (!io.WantTextInput) {
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (io.KeyShift) Redo(); else Undo(); }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) Redo();
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && Find(m_Selected)) {
                BTNode copy = *Find(m_Selected);
                copy.Id = m_Tree.NewId();
                copy.Children.clear();
                copy.Pos += glm::vec2(30.0f, 30.0f);
                m_Tree.Nodes.push_back(copy);
                m_Tree.Reindex();
                m_Selected = copy.Id;
                Commit();
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && m_Selected) { Remove(m_Selected); Commit(); }
            if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) FrameAll();
        }
    }

    DrawMenuBar();
    const float sideW = 370.0f;
    ImGui::BeginChild("##canvas", ImVec2(ImGui::GetContentRegionAvail().x - sideW - 6.0f, 0), ImGuiChildFlags_Border,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove);
    DrawCanvas();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##side", ImVec2(0, 0), ImGuiChildFlags_Border);
    DrawSide();
    ImGui::EndChild();
    DrawPopups();
    if (m_WantCommit && !ImGui::IsAnyItemActive()) { Commit(); m_WantCommit = false; }
    if (!m_OpenLater.empty()) { const std::string f = std::move(m_OpenLater); m_OpenLater.clear(); Open(f); }
    ImGui::End();
}

void BehaviorTreeEditor::DrawMenuBar() {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New")) New();
        if (ImGui::BeginMenu("Open")) {
            const auto files = ListFiles();
            if (files.empty()) ImGui::TextDisabled("No trees in Assets/BehaviorTrees yet");
            for (const auto& f : files) if (ImGui::MenuItem(f.substr(14).c_str(), nullptr, f == m_Path)) Open(f);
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
        if (ImGui::MenuItem("Tidy")) { Tidy(); Commit(); }
        if (ImGui::MenuItem("Delete Node", "Delete", false, m_Selected != 0)) { Remove(m_Selected); Commit(); }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        if (ImGui::MenuItem("Frame All", "F")) FrameAll();
        if (ImGui::MenuItem("Reset Zoom")) m_Zoom = 1.0f;
        ImGui::EndMenu();
    }
    const auto issues = m_Tree.Issues();
    ImGui::Separator();
    if (issues.empty()) ImGui::TextDisabled("%zu nodes, no problems", m_Tree.Nodes.size());
    else ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%zu nodes, %zu problem%s", m_Tree.Nodes.size(), issues.size(), issues.size() == 1 ? "" : "s");
    if (m_Live.Live) { ImGui::Separator(); ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.6f, 1.0f), "Live: %s (tick %u)", m_Live.Entity.c_str(), m_Live.Ticks); }
    if (!m_Status.empty()) { ImGui::Separator(); ImGui::TextDisabled("%s", m_Status.c_str()); }
    ImGui::EndMenuBar();
}

void BehaviorTreeEditor::DrawCanvas() {
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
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

    if (hovered && io.MouseWheel != 0.0f) {
        const float old = m_Zoom;
        m_Zoom = std::clamp(m_Zoom * (io.MouseWheel > 0 ? 1.12f : 1.0f / 1.12f), 0.2f, 2.0f);
        const ImVec2 rel = Sub(Sub(mouse, m_CanvasMin), m_Pan);
        m_Pan = Sub(Sub(mouse, m_CanvasMin), Mul(rel, m_Zoom / old));
    }
    if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle))) {
        m_Pan = Add(m_Pan, io.MouseDelta);
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Right)) m_RightDragged = true;
    }

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        int node;
        if (OutAt(mouse, node)) m_LinkNode = node;
        else if (int id = NodeAt(mouse)) { m_Selected = id; m_DragNode = id; m_DragMoved = false; }
        else m_Selected = 0;
    }
    if (m_DragNode && ImGui::IsMouseDown(ImGuiMouseButton_Left) && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
        if (BTNode* n = Find(m_DragNode)) {
            // a node moves with its whole subtree (Alt: on its own)
            std::vector<int> ids{ m_DragNode };
            if (!io.KeyAlt)
                for (size_t i = 0; i < ids.size(); i++)
                    if (const BTNode* c = Find(ids[i])) for (int k : c->Children) if (std::find(ids.begin(), ids.end(), k) == ids.end()) ids.push_back(k);
            const glm::vec2 d(io.MouseDelta.x / m_Zoom, io.MouseDelta.y / m_Zoom);
            for (int id : ids) if (BTNode* m = Find(id)) m->Pos += d;
            m_DragMoved = true;
        }
    }
    if (m_DragNode && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (m_DragMoved) Commit();             // sorts the children by their new x
        m_DragNode = 0;
    }
    if (m_LinkNode && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        BTNode* from = Find(m_LinkNode);
        const int target = NodeAt(mouse);
        if (from && target && target != from->Id && target != m_Tree.Root) {
            Detach(target);                    // a node has one parent
            from = Find(m_LinkNode);
            if (BehaviorTree::MaxChildren(from->Kind) == 1) from->Children.clear();
            from->Children.push_back(target);
            Commit();
        }
        else if (from && !target && Inside(mouse, m_CanvasMin, canvasMax)) {
            m_PendingParent = m_LinkNode;
            m_PopupPos = ToCanvas(mouse);
            ImGui::OpenPopup("##newnode");
        }
        m_LinkNode = 0;
    }
    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !m_RightDragged) {
        if (int id = NodeAt(mouse)) { m_Selected = id; m_ContextNode = id; ImGui::OpenPopup("##nodemenu"); }
        else { m_PendingParent = 0; m_PopupPos = ToCanvas(mouse); ImGui::OpenPopup("##newnode"); }
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) m_RightDragged = false;

    // ---- draw
    dl->PushClipRect(m_CanvasMin, canvasMax, true);
    dl->AddRectFilled(m_CanvasMin, canvasMax, IM_COL32(24, 26, 31, 255));
    const float grid = 32.0f * m_Zoom;
    for (float x = std::fmod(m_Pan.x, grid); x < m_CanvasSize.x; x += grid)
        dl->AddLine(ImVec2(m_CanvasMin.x + x, m_CanvasMin.y), ImVec2(m_CanvasMin.x + x, canvasMax.y), IM_COL32(255, 255, 255, 10));
    for (float y = std::fmod(m_Pan.y, grid); y < m_CanvasSize.y; y += grid)
        dl->AddLine(ImVec2(m_CanvasMin.x, m_CanvasMin.y + y), ImVec2(canvasMax.x, m_CanvasMin.y + y), IM_COL32(255, 255, 255, 10));

    // live states, by node id (only if the watched tree is this one as edited)
    std::unordered_map<int, const BTNodeState*> live;
    if (m_Live.Live && m_Live.Tree && m_Live.States.size() == m_Live.Tree->Nodes.size())
        for (size_t i = 0; i < m_Live.Tree->Nodes.size(); i++) live[m_Live.Tree->Nodes[i].Id] = &m_Live.States[i];
    auto statusColor = [&](int id, ImU32 otherwise) -> ImU32 {
        auto it = live.find(id);
        if (it == live.end()) return otherwise;
        const BTNodeState& s = *it->second;
        const bool recent = m_Live.Ticks - s.Ticked <= 1;
        if (s.Open) return IM_COL32(250, 200, 70, 255);
        if (!recent) return otherwise;
        if (s.Status == BTStatus::Success) return IM_COL32(90, 210, 110, 255);
        if (s.Status == BTStatus::Failure) return IM_COL32(230, 90, 80, 255);
        return otherwise;
    };

    std::unordered_map<int, Geo> geo;
    for (const auto& n : m_Tree.Nodes) geo[n.Id] = Layout(n);
    auto curve = [&](ImVec2 a, ImVec2 b, ImU32 col, float thick) {
        const float d = std::max(30.0f * m_Zoom, std::abs(b.y - a.y) * 0.5f);
        dl->AddBezierCubic(a, ImVec2(a.x, a.y + d), ImVec2(b.x, b.y - d), b, col, thick * m_Zoom);
    };
    ImFont* font = ImGui::GetFont();
    const float fs = ImGui::GetFontSize() * m_Zoom;
    for (const auto& n : m_Tree.Nodes) {
        int order = 1;
        for (int c : n.Children) {
            if (!geo.count(c)) continue;
            const bool hot = n.Id == m_Selected || c == m_Selected;
            curve(geo[n.Id].Out, geo[c].In, statusColor(c, hot ? IM_COL32(255, 210, 100, 255) : IM_COL32(170, 190, 220, 180)), hot ? 3.0f : 2.2f);
            if (n.Children.size() > 1) {         // the order children run in
                const std::string s = std::to_string(order++);
                const ImVec2 p = Add(geo[c].In, ImVec2(-14 * m_Zoom, -fs - 4 * m_Zoom));
                dl->AddText(font, fs * 0.85f, p, IM_COL32(200, 205, 215, 180), s.c_str());
            }
        }
    }

    auto drawNode = [&](const BTNode& n) {
        const Geo& g = geo[n.Id];
        const float r = 6.0f * m_Zoom;
        dl->AddRectFilled(Add(g.Min, ImVec2(3, 4)), Add(g.Max, ImVec2(3, 4)), IM_COL32(0, 0, 0, 70), r);
        dl->AddRectFilled(g.Min, g.Max, IM_COL32(36, 39, 47, 245), r);
        const ImVec2 headMax(g.Max.x, g.Min.y + kHeaderH * m_Zoom);
        dl->AddRectFilled(g.Min, headMax, HeaderColor(n.Kind), r, ImDrawFlags_RoundCornersTop);
        dl->PushClipRect(g.Min, g.Max, true);
        std::string head = n.Name.empty() ? std::string(BehaviorTree::KindLabel(n.Kind)) : n.Name;
        if (!n.Name.empty()) head += std::string("  (") + BehaviorTree::KindLabel(n.Kind) + ")";
        dl->AddText(font, fs, ImVec2(g.Min.x + 8 * m_Zoom, g.Min.y + (kHeaderH * m_Zoom - fs) * 0.5f), IM_COL32(255, 255, 255, 240), head.c_str());
        if (n.Id == m_Tree.Root) {
            const char* tag = "ROOT";
            const ImVec2 ts = font->CalcTextSizeA(fs * 0.8f, FLT_MAX, 0, tag);
            const ImVec2 p0(g.Max.x - ts.x - 12 * m_Zoom, g.Min.y + 4 * m_Zoom);
            dl->AddRectFilled(p0, Add(p0, ImVec2(ts.x + 8 * m_Zoom, kHeaderH * m_Zoom - 8 * m_Zoom)), IM_COL32(60, 170, 90, 255), 4 * m_Zoom);
            dl->AddText(font, fs * 0.8f, Add(p0, ImVec2(4 * m_Zoom, 1 * m_Zoom)), IM_COL32(255, 255, 255, 255), tag);
        }
        const std::string body = Summary(n);
        dl->AddText(font, fs * 0.92f, ImVec2(g.Min.x + 8 * m_Zoom, headMax.y + 5 * m_Zoom), IM_COL32(215, 218, 226, 230), body.c_str(), nullptr, (kNodeW - 16) * m_Zoom);
        dl->PopClipRect();
        // pins
        if (n.Id != m_Tree.Root) {
            const bool linked = m_Tree.ParentOf(n.Id) != 0;
            dl->AddCircleFilled(g.In, kPinR * m_Zoom, linked ? IM_COL32(170, 200, 255, 255) : IM_COL32(60, 64, 76, 255));
            dl->AddCircle(g.In, kPinR * m_Zoom, IM_COL32(220, 225, 235, 255), 0, 1.5f);
        }
        if (BehaviorTree::MaxChildren(n.Kind) != 0) {
            dl->AddCircleFilled(g.Out, kPinR * m_Zoom, n.Children.empty() ? IM_COL32(60, 64, 76, 255) : IM_COL32(170, 200, 255, 255));
            dl->AddCircle(g.Out, kPinR * m_Zoom, IM_COL32(220, 225, 235, 255), 0, 1.5f);
        }
        const bool selected = n.Id == m_Selected;
        const ImU32 border = statusColor(n.Id, selected ? IM_COL32(255, 200, 80, 255) : IM_COL32(255, 255, 255, 30));
        const bool lit = live.count(n.Id) && (live[n.Id]->Open || m_Live.Ticks - live[n.Id]->Ticked <= 1) && live[n.Id]->Status != BTStatus::Idle;
        dl->AddRect(g.Min, g.Max, border, r, 0, selected || lit ? 2.5f : 1.5f);
    };
    for (const auto& n : m_Tree.Nodes) if (n.Id != m_Selected) drawNode(n);
    if (const BTNode* s = m_Tree.Find(m_Selected)) drawNode(*s);

    if (m_LinkNode && geo.count(m_LinkNode)) curve(geo[m_LinkNode].Out, mouse, IM_COL32(255, 210, 100, 255), 2.5f);
    dl->AddText(ImVec2(m_CanvasMin.x + 8, canvasMax.y - 22), IM_COL32(255, 255, 255, 80),
        "Drag an output (bottom) onto a node: child.  Children run left to right.  Alt+drag: move one node.  Right-click: add / node menu.  F: frame");
    dl->PopClipRect();

    // ---- popups (opened in this child window)
    if (ImGui::BeginPopup("##newnode")) {
        ImGui::TextDisabled(m_PendingParent ? "New child" : "Add node");
        auto group = [&](const char* label, std::initializer_list<BTKind> kinds) {
            ImGui::SeparatorText(label);
            for (BTKind k : kinds)
                if (ImGui::MenuItem(BehaviorTree::KindLabel(k))) {
                    const int id = AddNode(k, Sub(m_PopupPos, ImVec2(kNodeW * 0.5f, 0))).Id;
                    if (BTNode* p = Find(m_PendingParent)) {
                        if (BehaviorTree::MaxChildren(p->Kind) == 1) p->Children.clear();
                        p->Children.push_back(id);
                    }
                    else if (!Find(m_Tree.Root)) m_Tree.Root = id;
                    m_Selected = id;
                    Commit();
                }
        };
        group("Composites", { BTKind::Sequence, BTKind::Selector, BTKind::Parallel });
        group("Decorators", { BTKind::Inverter, BTKind::Succeeder, BTKind::Failer, BTKind::Repeat, BTKind::Cooldown, BTKind::Timeout, BTKind::If });
        group("Leaves", { BTKind::Condition, BTKind::Action, BTKind::Wait, BTKind::MoveTo, BTKind::LookAt, BTKind::PlayState, BTKind::SetParam, BTKind::Set, BTKind::Log, BTKind::Subtree });
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##nodemenu")) {
        if (BTNode* n = Find(m_ContextNode)) {
            ImGui::TextDisabled("%s #%d", BehaviorTree::KindLabel(n->Kind), n->Id);
            if (ImGui::MenuItem("Make root", nullptr, false, n->Id != m_Tree.Root)) { Detach(n->Id); m_Tree.Root = m_ContextNode; Commit(); }
            if (ImGui::MenuItem("Disconnect from parent", nullptr, false, m_Tree.ParentOf(n->Id) != 0)) { Detach(m_ContextNode); Commit(); }
            if (ImGui::MenuItem("Remove children links", nullptr, false, !n->Children.empty())) { n->Children.clear(); Commit(); }
            if (ImGui::MenuItem("Delete", "Delete")) { Remove(m_ContextNode); Commit(); }
        }
        ImGui::EndPopup();
    }
}

void BehaviorTreeEditor::DrawSide() {
    if (ImGui::BeginTabBar("##bttabs")) {
        if (ImGui::BeginTabItem("Node")) {
            BTNode* n = Find(m_Selected);
            if (!n) ImGui::TextDisabled("Select a node.");
            else {
                ImGui::Text("#%d", n->Id);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-1);
                if (ImGui::BeginCombo("##kind", BehaviorTree::KindLabel(n->Kind))) {
                    for (int k = 0; k < (int)BTKind::Count; k++)
                        if (ImGui::Selectable(BehaviorTree::KindLabel((BTKind)k), (int)n->Kind == k)) {
                            n->Kind = (BTKind)k;
                            if (BehaviorTree::MaxChildren(n->Kind) == 0) n->Children.clear();
                            if (BehaviorTree::MaxChildren(n->Kind) == 1 && n->Children.size() > 1) n->Children.resize(1);
                            Commit();
                        }
                    ImGui::EndCombo();
                }
                InputString("Name", n->Name);
                ImGui::Separator();
                auto checkbox = [&](const char* l, bool& v) { if (ImGui::Checkbox(l, &v)) Commit(); };
                auto drag = [&](const char* l, float& v, float speed, float mn, float mx, const char* fmt) {
                    ImGui::DragFloat(l, &v, speed, mn, mx, fmt);
                    if (ImGui::IsItemDeactivatedAfterEdit()) m_WantCommit = true;
                };
                switch (n->Kind) {
                case BTKind::Sequence: case BTKind::Selector:
                    checkbox("Reactive", n->Reactive);
                    ImGui::TextDisabled("Reactive: earlier children are checked again every tick\nand stop a later running one when they take over.");
                    break;
                case BTKind::Parallel: checkbox("All must succeed", n->RequireAll); break;
                case BTKind::Repeat:
                    ImGui::InputInt("Times (0 = forever)", &n->Count); n->Count = std::max(0, n->Count);
                    if (ImGui::IsItemDeactivatedAfterEdit()) m_WantCommit = true;
                    checkbox("Until it fails", n->UntilFail);
                    break;
                case BTKind::Cooldown: case BTKind::Timeout: drag("Seconds", n->Seconds, 0.05f, 0.0f, 600.0f, "%.2f s"); break;
                case BTKind::Wait:
                    drag("Seconds", n->Seconds, 0.05f, 0.0f, 600.0f, "%.2f s");
                    drag("Random extra", n->Random, 0.05f, 0.0f, 600.0f, "%.2f s");
                    break;
                case BTKind::If: case BTKind::Condition:
                    ImGui::TextUnformatted("Condition (Lua expression)");
                    InputString("##code", n->Code, true, 60);
                    break;
                case BTKind::Action:
                    InputString("Call", n->Call);
                    ImGui::TextDisabled("A function of the entity's script:\nfn(self, bb, mem, dt) -> \"running\" / \"success\" / \"failure\"");
                    ImGui::TextUnformatted("Or code (Lua statements)");
                    InputString("##code", n->Code, true, 90);
                    break;
                case BTKind::MoveTo:
                    InputString("Target", n->Target);
                    drag("Speed", n->Speed, 0.05f, 0.0f, 50.0f, "%.2f m/s");
                    drag("Radius", n->Radius, 0.01f, 0.0f, 20.0f, "%.2f m");
                    InputString("Anim parameter", n->AnimParam);
                    drag("Avoid units", n->AvoidUnits, 0.1f, 0.0f, 50.0f, n->AvoidUnits > 0.0f ? "%.1f extra steps" : "off");
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Path round the cells other units stand on (characters, NPCs, nav.add_unit ones):\nthey cost this much more to enter. Re-pathed twice a second.");
                    drag("Wait at doors", n->Wait, 0.1f, 0.0f, 600.0f, n->Wait > 0.0f ? "%.1f s" : "never through closed doors");
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How long it waits at a closed door link for it to open (auto-open doors open for it)\nbefore the move fails; 0 = paths leave closed doors out");
                    ImGui::Checkbox("Navigation mesh", &n->UseNavMesh);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Paths over the navigation mesh (navmesh.*) instead of the nav grid:\nlarge or many-storied levels. Avoid units works on the grid only.");
                    ImGui::TextDisabled("Target: a blackboard key (vec3 or entity),\n@<entity name>, or x, y, z");
                    break;
                case BTKind::LookAt:
                    InputString("Target", n->Target);
                    drag("Turn speed", n->Speed, 1.0f, 0.0f, 3600.0f, "%.0f deg/s");
                    break;
                case BTKind::PlayState:
                    InputString("State", n->Key);
                    ImGui::InputInt("Layer", &n->Layer); n->Layer = std::max(0, n->Layer);
                    if (ImGui::IsItemDeactivatedAfterEdit()) m_WantCommit = true;
                    drag("Blend", n->Blend, 0.01f, 0.0f, 5.0f, "%.2f s");
                    break;
                case BTKind::SetParam: case BTKind::Set:
                    InputString(n->Kind == BTKind::Set ? "Blackboard key" : "Parameter", n->Key);
                    ImGui::TextUnformatted("Value (Lua expression)");
                    InputString("##code", n->Code, true, 50);
                    break;
                case BTKind::Log: InputString("Text", n->Code); break;
                case BTKind::Subtree: {
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::BeginCombo("##tree", n->File.empty() ? "(choose a tree)" : n->File.c_str())) {
                        for (const auto& f : ListFiles())
                            if (f != m_Path && ImGui::Selectable(f.c_str(), f == n->File)) { n->File = f; Commit(); }
                        ImGui::EndCombo();
                    }
                    InputString("Tree file", n->File);
                    if (!n->File.empty() && ImGui::Button("Open the tree")) m_OpenLater = n->File;
                    ImGui::TextDisabled("Runs that file's root here. Its nodes share this\ntree's blackboard; its defaults fill missing keys.\nIts script functions are the entity's script's.");
                    break;
                }
                default: break;
                }
                if (m_Live.Live && m_Live.Tree) {
                    const int i = m_Live.Tree->IndexOf(n->Id);
                    if (i >= 0 && i < (int)m_Live.States.size()) {
                        const auto& s = m_Live.States[i];
                        ImGui::SeparatorText("Live");
                        ImGui::Text("%s%s, last run tick %u", BTStatusName(s.Status), s.Open ? " (open)" : "", s.Ticked);
                    }
                }
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Blackboard")) {
            ImGui::TextDisabled("Defaults (JSON): numbers, booleans, strings, [x, y, z] = a vector");
            if (InputString("##bb", m_BlackboardText, true, 160)) {
                const json j = json::parse(m_BlackboardText, nullptr, false);
                m_BlackboardBad = j.is_discarded() || !j.is_object();
                if (!m_BlackboardBad) m_Tree.Blackboard = j;
            }
            if (m_BlackboardBad) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "Not a JSON object: not applied");
            if (m_Live.Live) {
                ImGui::SeparatorText(("Live: " + m_Live.Entity).c_str());
                if (ImGui::BeginTable("##livebb", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
                    for (auto& [k, v] : m_Live.Blackboard.items()) {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn(); ImGui::TextUnformatted(k.c_str());
                        ImGui::TableNextColumn(); ImGui::TextUnformatted(v.is_string() ? v.get<std::string>().c_str() : v.dump().c_str());
                    }
                    ImGui::EndTable();
                }
            }
            ImGui::EndTabItem();
        }
        std::vector<int> where;
        const auto issues = m_Tree.Issues(&where);
        const std::string label = "Problems (" + std::to_string(issues.size()) + ")###problems";
        if (ImGui::BeginTabItem(label.c_str())) {
            if (issues.empty()) ImGui::TextDisabled("None.");
            for (size_t i = 0; i < issues.size(); i++)
                if (ImGui::Selectable((issues[i] + "##" + std::to_string(i)).c_str()) && where[i]) m_Selected = where[i];
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

void BehaviorTreeEditor::DrawPopups() {
    if (m_AskUnsaved) { ImGui::OpenPopup("Unsaved behaviour tree"); m_AskUnsaved = false; }
    if (ImGui::BeginPopupModal("Unsaved behaviour tree", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s has unsaved changes.", m_Path.empty() ? "This tree" : m_Path.c_str());
        auto proceed = [&]() {
            m_SavedText = BehaviorTreeToJson(m_Tree).dump();
            if (m_PendingNew) New(); else Load(m_PendingOpen);
            ImGui::CloseCurrentPopup();
        };
        if (!m_Path.empty() && ImGui::Button("Save", ImVec2(100, 0))) { if (SaveTo(m_Path)) proceed(); }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(100, 0))) proceed();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (m_AskSaveAs) {
        ImGui::OpenPopup("Save behaviour tree as");
        m_AskSaveAs = false;
        const std::string stem = m_Path.empty() ? std::string("new_tree") : fs::path(m_Path).stem().string();
        std::snprintf(m_SaveName, sizeof(m_SaveName), "%s", stem.c_str());
    }
    if (ImGui::BeginPopupModal("Save behaviour tree as", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Assets/BehaviorTrees/");
        ImGui::SameLine(0, 0);
        ImGui::SetNextItemWidth(220);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputText(".json", m_SaveName, sizeof(m_SaveName), ImGuiInputTextFlags_EnterReturnsTrue);
        if ((ImGui::Button("Save", ImVec2(100, 0)) || enter) && m_SaveName[0]) {
            SaveTo(std::string("BehaviorTrees/") + m_SaveName + ".json");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}
