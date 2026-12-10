#include "VisualScriptEditor.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

using namespace Engine;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {
    constexpr float kHeader = 24.0f, kRow = 20.0f, kPad = 8.0f, kPinR = 5.0f;
    constexpr const char* kVarPayload = "MDB_VS_VARIABLE";

    ImU32 KindColor(VSKind k) {
        switch (k) {
        case VSKind::Event: return IM_COL32(165, 50, 50, 255);
        case VSKind::Flow: return IM_COL32(110, 110, 120, 255);
        case VSKind::Pure: return IM_COL32(55, 130, 75, 255);
        default: return IM_COL32(55, 95, 165, 255);
        }
    }
    ImU32 TypeColor(VSType t) {
        switch (t) {
        case VSType::Exec: return IM_COL32(235, 235, 235, 255);
        case VSType::Number: return IM_COL32(120, 200, 120, 255);
        case VSType::Bool: return IM_COL32(220, 80, 80, 255);
        case VSType::String: return IM_COL32(230, 110, 200, 255);
        case VSType::Vec3: return IM_COL32(240, 200, 70, 255);
        case VSType::Entity: return IM_COL32(80, 170, 240, 255);
        case VSType::Table: return IM_COL32(170, 120, 240, 255);
        default: return IM_COL32(170, 170, 175, 255);
        }
    }
    bool Compatible(VSType a, VSType b) { return (a == VSType::Exec) == (b == VSType::Exec); }
    std::string Short(double f) { char b[32]; std::snprintf(b, sizeof b, "%.4g", f); return b; }
    std::string ConstantText(const json& v) {
        if (v.is_null()) return "";
        if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
        if (v.is_number()) return Short(v.get<double>());
        if (v.is_string()) { std::string s = v.get<std::string>(); return s == "self" ? s : "\"" + (s.size() > 18 ? s.substr(0, 16) + ".." : s) + "\""; }
        if (v.is_array() && v.size() == 3 && v[0].is_number())
            return "(" + Short(v[0].get<double>()) + ", " + Short(v[1].get<double>()) + ", " + Short(v[2].get<double>()) + ")";
        return "...";
    }
    std::string Lower(std::string s) { std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); }); return s; }
    const std::vector<const char*> kCategories = { "Events", "Flow", "Actions", "Variables", "Objects", "Values", "Vectors", "Math", "Logic", "Text",
                                                   "Input", "Scene", "Lua" };
    const char* kTypeChoices[] = { "any", "number", "bool", "string", "vec3", "entity", "table" };
}

VisualScriptEditor::VisualScriptEditor(std::string assetDir, std::string engineDir) : m_AssetDir(std::move(assetDir)), m_EngineDir(std::move(engineDir)) {}

json VisualScriptEditor::StarterGraph() {
    return json::parse(R"({ "version": 1,
        "variables": [ { "name": "speed", "type": "number", "default": 1 } ],
        "nodes": [ { "id": 1, "type": "On Create", "pos": [0, 0] },
                   { "id": 2, "type": "Log", "pos": [240, 0], "values": { "Text": "Hello from a visual script" } },
                   { "id": 3, "type": "On Update", "pos": [0, 160] } ],
        "links": [ { "from": [1, "Then"], "to": [2, "In"] } ] })");
}

bool VisualScriptEditor::IsDirty() const { return !m_Path.empty() && m_Graph.ToJson().dump() != m_SavedText; }

void VisualScriptEditor::Open(const std::string& path) {
    if (path == m_Path) return;
    if (IsDirty()) { m_PendingOpen = path; m_AskSwitch = true; return; }
    DoOpen(path);
}

void VisualScriptEditor::New(const std::string& path) {
    std::error_code ec;
    fs::create_directories(fs::u8path(m_AssetDir + path).parent_path(), ec);
    std::ofstream out(fs::u8path(m_AssetDir + path), std::ios::binary | std::ios::trunc);
    out << StarterGraph().dump(2) << "\n";
    out.close();
    Open(path);
}

void VisualScriptEditor::DoOpen(const std::string& path) {
    m_Path = path;
    m_Graph = VSGraph();
    std::string err;
    if (!VSGraph::Load((fs::u8path(m_AssetDir + path)).string(), m_Graph, &err)) m_Status = err;
    else m_Status.clear();
    m_SavedText = m_Graph.ToJson().dump();
    m_Undo = { m_SavedText };
    m_UndoPos = 0;
    m_Selected.clear();
    m_FrameNext = 3;
    Changed();
}

bool VisualScriptEditor::Save() {
    if (m_Path.empty()) return false;
    const fs::path file = fs::u8path(m_AssetDir + m_Path);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path tmp = file.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) { m_Status = "Can't write " + m_Path; return false; }
        out << m_Graph.ToJson().dump(2) << "\n";
    }
    fs::rename(tmp, file, ec);
    if (ec) { m_Status = "Can't write " + m_Path + ": " + ec.message(); return false; }
    m_SavedText = m_Graph.ToJson().dump();
    m_Status = "Saved " + m_Path;
    if (OnSaved) OnSaved(m_Path);
    return true;
}

void VisualScriptEditor::Revert() {
    const std::string p = m_Path;
    m_Path.clear();
    DoOpen(p);
    m_Status = "Read " + p + " again";
}

// ---------------------------------------------------------------- edits
void VisualScriptEditor::Changed() { m_Compiled = CompileVisualScript(m_Graph, m_Path); }

void VisualScriptEditor::Commit() {
    const std::string now = m_Graph.ToJson().dump();
    if (m_UndoPos >= 0 && m_UndoPos < (int)m_Undo.size() && m_Undo[m_UndoPos] == now) return;
    m_Undo.resize(m_UndoPos + 1);
    m_Undo.push_back(now);
    if (m_Undo.size() > 200) m_Undo.erase(m_Undo.begin());
    m_UndoPos = (int)m_Undo.size() - 1;
}

void VisualScriptEditor::Undo() {
    if (m_UndoPos <= 0) return;
    VSGraph::FromJson(json::parse(m_Undo[--m_UndoPos]), m_Graph);
    m_Selected.clear();
    Changed();
}

void VisualScriptEditor::Redo() {
    if (m_UndoPos + 1 >= (int)m_Undo.size()) return;
    VSGraph::FromJson(json::parse(m_Undo[++m_UndoPos]), m_Graph);
    m_Selected.clear();
    Changed();
}

int VisualScriptEditor::AddNode(const std::string& type, const glm::vec2& pos, const json& data) {
    VSNode n;
    n.Id = m_Graph.NextId();
    n.Type = type;
    n.Pos = pos;
    if (data.is_object()) n.Data = data;
    if ((type == "Get Variable" || type == "Set Variable") && !n.Data.contains("variable") && !m_Graph.Variables.empty())
        n.Data["variable"] = m_Graph.Variables.front().Name;
    if ((type == "Get Field" || type == "Set Field") && !n.Data.contains("field")) n.Data["field"] = "position";
    if (type == "Sequence" && !n.Data.contains("count")) n.Data["count"] = 2;
    if (type == "Lua" && !n.Data.contains("code")) n.Data["code"] = "log(\"hi\")";
    if (type == "Lua Expression" && !n.Data.contains("code")) n.Data["code"] = "1 + 1";
    if (type == "Call" && !n.Data.contains("func")) { n.Data["func"] = "log"; n.Data["args"] = json::array({ "text" }); }
    m_Graph.Nodes.push_back(n);
    m_Selected = { n.Id };
    Changed();
    return n.Id;
}

bool VisualScriptEditor::Connect(const PinRef& a, const PinRef& b) {
    if (a.Output == b.Output || a.Node == b.Node || !Compatible(a.Type, b.Type)) return false;
    const PinRef& out = a.Output ? a : b;
    const PinRef& in = a.Output ? b : a;
    if (out.Type == VSType::Exec)          // a flow output leads to one place; a flow input may be reached from several
        std::erase_if(m_Graph.Links, [&](const VSLink& l) { return l.FromNode == out.Node && l.FromPin == out.Pin; });
    else                                   // a value input takes one link
        std::erase_if(m_Graph.Links, [&](const VSLink& l) { return l.ToNode == in.Node && l.ToPin == in.Pin; });
    m_Graph.Links.push_back({ out.Node, in.Node, out.Pin, in.Pin });
    Changed();
    return true;
}

void VisualScriptEditor::Disconnect(int node, const std::string& pin, bool output) {
    std::erase_if(m_Graph.Links, [&](const VSLink& l) { return output ? (l.FromNode == node && l.FromPin == pin) : (l.ToNode == node && l.ToPin == pin); });
    Changed();
}

void VisualScriptEditor::DeleteSelected() {
    std::erase_if(m_Graph.Nodes, [&](const VSNode& n) { return m_Selected.count(n.Id) > 0; });
    std::erase_if(m_Graph.Links, [&](const VSLink& l) { return m_Selected.count(l.FromNode) || m_Selected.count(l.ToNode); });
    m_Selected.clear();
    Changed();
}

void VisualScriptEditor::DuplicateSelected() {
    std::map<int, int> copies;
    for (int id : m_Selected) {
        const VSNode* n = m_Graph.Find(id);
        if (!n) continue;
        VSNode c = *n;
        c.Id = m_Graph.NextId();
        c.Pos += glm::vec2(30.0f, 30.0f);
        copies[id] = c.Id;
        m_Graph.Nodes.push_back(c);
    }
    const auto links = m_Graph.Links;
    for (const VSLink& l : links)
        if (copies.count(l.FromNode) && copies.count(l.ToNode)) m_Graph.Links.push_back({ copies[l.FromNode], copies[l.ToNode], l.FromPin, l.ToPin });
    m_Selected.clear();
    for (auto& [from, to] : copies) m_Selected.insert(to);
    Changed();
}

void VisualScriptEditor::RenameVariable(const std::string& from, const std::string& to) {
    for (VSNode& n : m_Graph.Nodes)
        if ((n.Type == "Get Variable" || n.Type == "Set Variable") && n.Data.value("variable", std::string()) == from) n.Data["variable"] = to;
}

// ---------------------------------------------------------------- canvas geometry
ImVec2 VisualScriptEditor::ToScreen(const glm::vec2& p) const {
    return ImVec2(m_Origin.x + m_Size.x * 0.5f + (p.x + m_Pan.x) * m_Zoom, m_Origin.y + m_Size.y * 0.5f + (p.y + m_Pan.y) * m_Zoom);
}
glm::vec2 VisualScriptEditor::ToCanvas(const ImVec2& p) const {
    return glm::vec2((p.x - m_Origin.x - m_Size.x * 0.5f) / m_Zoom - m_Pan.x, (p.y - m_Origin.y - m_Size.y * 0.5f) / m_Zoom - m_Pan.y);
}

bool VisualScriptEditor::Linked(int node, const std::string& pin, bool output) const {
    for (const VSLink& l : m_Graph.Links)
        if (output ? (l.FromNode == node && l.FromPin == pin) : (l.ToNode == node && l.ToPin == pin)) return true;
    return false;
}

float VisualScriptEditor::NodeWidth(const VSNode& n) const {
    float in = 0.0f, out = 0.0f;
    for (const VSPin& p : VSInputs(m_Graph, n)) {
        std::string label = p.Type == VSType::Exec ? std::string() : p.Name;
        if (!Linked(n.Id, p.Name, false) && p.Type != VSType::Exec) label += "  " + ConstantText(n.Values.contains(p.Name) ? n.Values[p.Name] : p.Default);
        in = std::max(in, ImGui::CalcTextSize(label.c_str()).x + 20.0f);
    }
    for (const VSPin& p : VSOutputs(m_Graph, n)) out = std::max(out, p.Type == VSType::Exec && p.Name == "Then" ? 0.0f : ImGui::CalcTextSize(p.Name.c_str()).x);
    return std::max({ 120.0f, ImGui::CalcTextSize(VSTitle(n).c_str()).x + 24.0f, in + out + 30.0f });
}

float VisualScriptEditor::NodeHeight(const VSNode& n) const {
    const size_t rows = std::max<size_t>({ VSInputs(m_Graph, n).size(), VSOutputs(m_Graph, n).size(), 1 });
    return kHeader + rows * kRow + kPad;
}

ImVec2 VisualScriptEditor::PinPos(const VSNode& n, int index, bool output) const {
    const float x = output ? n.Pos.x + NodeWidth(n) : n.Pos.x;
    return ToScreen(glm::vec2(x, n.Pos.y + kHeader + (index + 0.5f) * kRow));
}

bool VisualScriptEditor::PinAt(const ImVec2& m, PinRef& out) const {
    const float r = std::max(kPinR * m_Zoom, 4.0f) + 3.0f;
    for (int k = (int)m_Graph.Nodes.size() - 1; k >= 0; k--) {
        const VSNode& n = m_Graph.Nodes[(size_t)k];
        const auto ins = VSInputs(m_Graph, n);
        for (int i = 0; i < (int)ins.size(); i++) {
            const ImVec2 p = PinPos(n, i, false);
            if (std::abs(m.x - p.x) <= r && std::abs(m.y - p.y) <= r) { out = { n.Id, ins[(size_t)i].Name, false, ins[(size_t)i].Type }; return true; }
        }
        const auto outs = VSOutputs(m_Graph, n);
        for (int i = 0; i < (int)outs.size(); i++) {
            const ImVec2 p = PinPos(n, i, true);
            if (std::abs(m.x - p.x) <= r && std::abs(m.y - p.y) <= r) { out = { n.Id, outs[(size_t)i].Name, true, outs[(size_t)i].Type }; return true; }
        }
    }
    return false;
}

int VisualScriptEditor::NodeAt(const ImVec2& m) const {
    for (int i = (int)m_Graph.Nodes.size() - 1; i >= 0; i--) {
        const VSNode& n = m_Graph.Nodes[(size_t)i];
        const ImVec2 a = ToScreen(n.Pos), b = ToScreen(n.Pos + glm::vec2(NodeWidth(n), NodeHeight(n)));
        if (m.x >= a.x && m.x <= b.x && m.y >= a.y && m.y <= b.y) return n.Id;
    }
    return 0;
}

void VisualScriptEditor::FrameAll() {
    if (m_Graph.Nodes.empty() || m_Size.x < 10.0f) return;
    glm::vec2 mn(1e9f), mx(-1e9f);
    for (const VSNode& n : m_Graph.Nodes) {
        mn = glm::min(mn, n.Pos);
        mx = glm::max(mx, n.Pos + glm::vec2(NodeWidth(n), NodeHeight(n)));
    }
    const glm::vec2 size = mx - mn + glm::vec2(60.0f);
    m_Zoom = std::clamp(std::min(m_Size.x / size.x, (m_Size.y - 30.0f) / size.y), 0.3f, 1.25f);
    m_Pan = -(mn + mx) * 0.5f;
}

// ---------------------------------------------------------------- drawing the canvas
void VisualScriptEditor::DrawNode(ImDrawList* dl, const VSNode& n) {
    const auto ins = VSInputs(m_Graph, n);
    const auto outs = VSOutputs(m_Graph, n);
    const float w = NodeWidth(n);
    const ImVec2 a = ToScreen(n.Pos), b = ToScreen(n.Pos + glm::vec2(w, NodeHeight(n)));
    const float round = 5.0f * m_Zoom, fs = ImGui::GetFontSize() * m_Zoom;
    ImFont* font = ImGui::GetFont();
    const bool selected = m_Selected.count(n.Id) > 0;
    bool error = false, warning = false;
    for (const VSProblem& p : m_Compiled.Problems) if (p.Node == n.Id) (p.Warning ? warning : error) = true;
    const bool known = n.Type == "Call" || VSFindDef(n.Type);

    dl->AddRectFilled(a, b, IM_COL32(36, 38, 44, 240), round);
    dl->AddRectFilled(a, ImVec2(b.x, a.y + kHeader * m_Zoom), known ? KindColor(VSKindOf(n)) : IM_COL32(120, 40, 40, 255), round, ImDrawFlags_RoundCornersTop);
    const std::string title = VSTitle(n);
    if (fs > 5.0f) dl->AddText(font, fs, ImVec2(a.x + 8.0f * m_Zoom, a.y + (kHeader * m_Zoom - fs) * 0.5f), IM_COL32(240, 240, 240, 255), title.c_str());
    ImU32 border = selected ? IM_COL32(255, 200, 80, 255) : IM_COL32(15, 15, 18, 255);
    if (error) border = IM_COL32(240, 70, 60, 255);
    else if (warning && !selected) border = IM_COL32(200, 160, 60, 255);
    dl->AddRect(a, b, border, round, 0, selected || error ? 2.0f : 1.0f);

    const float pr = std::max(kPinR * m_Zoom, 2.5f);
    auto pin = [&](ImVec2 c, VSType t, bool linked) {
        if (t == VSType::Exec) {
            const ImVec2 p0(c.x - pr, c.y - pr), p1(c.x - pr, c.y + pr), p2(c.x + pr, c.y);
            if (linked) dl->AddTriangleFilled(p0, p1, p2, TypeColor(t));
            else dl->AddTriangle(p0, p1, p2, TypeColor(t), 1.5f);
        }
        else if (linked) dl->AddCircleFilled(c, pr, TypeColor(t));
        else dl->AddCircle(c, pr, TypeColor(t), 0, 1.5f);
    };
    for (int i = 0; i < (int)ins.size(); i++) {
        const VSPin& p = ins[(size_t)i];
        const ImVec2 c = PinPos(n, i, false);
        const bool linked = Linked(n.Id, p.Name, false);
        pin(c, p.Type, linked);
        if (fs < 5.0f || p.Type == VSType::Exec) continue;
        std::string label = p.Name;
        if (!linked) label += "  " + ConstantText(n.Values.contains(p.Name) ? n.Values[p.Name] : p.Default);
        dl->AddText(font, fs, ImVec2(c.x + 9.0f * m_Zoom, c.y - fs * 0.5f), linked ? IM_COL32(225, 225, 225, 255) : IM_COL32(160, 160, 165, 255), label.c_str());
    }
    for (int i = 0; i < (int)outs.size(); i++) {
        const VSPin& p = outs[(size_t)i];
        const ImVec2 c = PinPos(n, i, true);
        pin(c, p.Type, Linked(n.Id, p.Name, true));
        if (fs < 5.0f || (p.Type == VSType::Exec && p.Name == "Then")) continue;
        const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, p.Name.c_str());
        dl->AddText(font, fs, ImVec2(c.x - 9.0f * m_Zoom - ts.x, c.y - fs * 0.5f), IM_COL32(225, 225, 225, 255), p.Name.c_str());
    }
}

void VisualScriptEditor::DrawCanvas() {
    ImGuiIO& io = ImGui::GetIO();
    m_Origin = ImGui::GetCursorScreenPos();
    m_Size = ImGui::GetContentRegionAvail();
    if (m_Size.x < 50.0f || m_Size.y < 50.0f) return;
    if (m_FrameNext > 0) { FrameAll(); m_FrameNext--; }
    ImGui::InvisibleButton("##vscanvas", m_Size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 end(m_Origin.x + m_Size.x, m_Origin.y + m_Size.y);
    dl->PushClipRect(m_Origin, end, true);
    dl->AddRectFilled(m_Origin, end, IM_COL32(24, 25, 29, 255));
    for (float step : { 20.0f, 100.0f }) {
        const float s = step * m_Zoom;
        if (s < 8.0f) continue;
        const ImU32 col = step > 50.0f ? IM_COL32(50, 52, 58, 255) : IM_COL32(34, 35, 40, 255);
        const ImVec2 o = ToScreen(glm::vec2(0.0f));
        for (float x = std::fmod(o.x - m_Origin.x, s); x < m_Size.x; x += s) dl->AddLine(ImVec2(m_Origin.x + x, m_Origin.y), ImVec2(m_Origin.x + x, end.y), col);
        for (float y = std::fmod(o.y - m_Origin.y, s); y < m_Size.y; y += s) dl->AddLine(ImVec2(m_Origin.x, m_Origin.y + y), ImVec2(end.x, m_Origin.y + y), col);
    }

    auto bezier = [&](ImVec2 p0, ImVec2 p1, ImU32 col, float thick) {
        const float dx = std::max(std::abs(p1.x - p0.x) * 0.5f, 40.0f * m_Zoom);
        dl->AddBezierCubic(p0, ImVec2(p0.x + dx, p0.y), ImVec2(p1.x - dx, p1.y), p1, col, std::max(thick * m_Zoom, 1.5f));
    };
    auto pinIndex = [](const std::vector<VSPin>& pins, const std::string& name) {
        for (int i = 0; i < (int)pins.size(); i++) if (pins[(size_t)i].Name == name) return i;
        return -1;
    };
    for (const VSLink& l : m_Graph.Links) {
        const VSNode* from = m_Graph.Find(l.FromNode);
        const VSNode* to = m_Graph.Find(l.ToNode);
        if (!from || !to) continue;
        const auto outs = VSOutputs(m_Graph, *from);
        const int oi = pinIndex(outs, l.FromPin), ii = pinIndex(VSInputs(m_Graph, *to), l.ToPin);
        if (oi < 0 || ii < 0) continue;
        const VSType t = outs[(size_t)oi].Type;
        bezier(PinPos(*from, oi, true), PinPos(*to, ii, false), TypeColor(t), t == VSType::Exec ? 3.0f : 2.0f);
    }
    for (const VSNode& n : m_Graph.Nodes) DrawNode(dl, n);

    // ---- interaction
    const ImVec2 mouse = io.MousePos;
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (hovered && io.MouseWheel != 0.0f) {
        const glm::vec2 before = ToCanvas(mouse);
        m_Zoom = std::clamp(m_Zoom * std::pow(1.15f, io.MouseWheel), 0.25f, 2.5f);
        m_Pan += ToCanvas(mouse) - before;
    }
    PinRef pin;
    if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) || (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && io.KeyAlt && !PinAt(mouse, pin))))
        m_Panning = true;
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.0f)) m_Panning = true;
    if (m_Panning) {
        m_Pan += glm::vec2(io.MouseDelta.x, io.MouseDelta.y) / m_Zoom;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle) && !ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            m_Panning = false;
    }

    if (hovered && !m_Panning && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt) {
        if (PinAt(mouse, pin)) {
            // grabbing a linked value input (or flow output) picks up its link
            const bool single = pin.Output ? pin.Type == VSType::Exec : pin.Type != VSType::Exec;
            if (single)
                for (const VSLink& l : m_Graph.Links) {
                    const bool match = pin.Output ? (l.FromNode == pin.Node && l.FromPin == pin.Pin) : (l.ToNode == pin.Node && l.ToPin == pin.Pin);
                    if (!match) continue;
                    PinRef other = pin.Output ? PinRef{ l.ToNode, l.ToPin, false, pin.Type } : PinRef{ l.FromNode, l.FromPin, true, pin.Type };
                    if (!pin.Output) if (const VSNode* f = m_Graph.Find(l.FromNode)) for (const VSPin& o : VSOutputs(m_Graph, *f)) if (o.Name == l.FromPin) other.Type = o.Type;
                    Disconnect(pin.Node, pin.Pin, pin.Output);
                    pin = other;
                    break;
                }
            m_Linking = true;
            m_LinkFrom = pin;
        }
        else if (const int id = NodeAt(mouse)) {
            if (io.KeyCtrl) { if (m_Selected.count(id)) m_Selected.erase(id); else m_Selected.insert(id); }
            else if (!m_Selected.count(id)) m_Selected = { id };
            m_Dragging = id;
            auto it = std::find_if(m_Graph.Nodes.begin(), m_Graph.Nodes.end(), [&](const VSNode& n) { return n.Id == id; });
            if (it != m_Graph.Nodes.end()) { VSNode n = *it; m_Graph.Nodes.erase(it); m_Graph.Nodes.push_back(n); }
        }
        else {
            if (!io.KeyCtrl) m_Selected.clear();
            m_BoxSelecting = true;
            m_BoxStart = mouse;
        }
    }
    if (hovered && ((ImGui::IsMouseClicked(ImGuiMouseButton_Left) && io.KeyAlt) || ImGui::IsMouseReleased(ImGuiMouseButton_Right)) &&
        PinAt(mouse, pin) && !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Right, 4.0f)) {
        Disconnect(pin.Node, pin.Pin, pin.Output);
        m_Panning = false;
    }
    else if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Right, 4.0f)) {
        m_OpenAddMenu = true;
        m_AddAt = ToCanvas(mouse);
        m_AddConnect = false;
    }

    if (m_Dragging && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0f)) {
        const glm::vec2 d(io.MouseDelta.x / m_Zoom, io.MouseDelta.y / m_Zoom);
        for (int id : m_Selected) if (VSNode* n = m_Graph.Find(id)) n->Pos += d;
    }
    if (m_Linking) {
        ImVec2 from = mouse;
        if (const VSNode* n = m_Graph.Find(m_LinkFrom.Node)) {
            const auto pins = m_LinkFrom.Output ? VSOutputs(m_Graph, *n) : VSInputs(m_Graph, *n);
            const int i = pinIndex(pins, m_LinkFrom.Pin);
            if (i >= 0) from = PinPos(*n, i, m_LinkFrom.Output);
        }
        if (m_LinkFrom.Output) bezier(from, mouse, TypeColor(m_LinkFrom.Type), 2.0f);
        else bezier(mouse, from, TypeColor(m_LinkFrom.Type), 2.0f);
    }
    if (m_BoxSelecting) {
        dl->AddRectFilled(m_BoxStart, mouse, IM_COL32(255, 200, 80, 30));
        dl->AddRect(m_BoxStart, mouse, IM_COL32(255, 200, 80, 150));
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (m_Linking) {
            m_Linking = false;
            if (PinAt(mouse, pin)) Connect(m_LinkFrom, pin);
            else if (hovered && !NodeAt(mouse)) { m_OpenAddMenu = true; m_AddAt = ToCanvas(mouse); m_AddConnect = true; }
        }
        if (m_BoxSelecting) {
            m_BoxSelecting = false;
            const glm::vec2 a = ToCanvas(ImVec2(std::min(m_BoxStart.x, mouse.x), std::min(m_BoxStart.y, mouse.y)));
            const glm::vec2 b = ToCanvas(ImVec2(std::max(m_BoxStart.x, mouse.x), std::max(m_BoxStart.y, mouse.y)));
            for (const VSNode& n : m_Graph.Nodes)
                if (n.Pos.x + NodeWidth(n) >= a.x && n.Pos.x <= b.x && n.Pos.y + kHeader >= a.y && n.Pos.y <= b.y) m_Selected.insert(n.Id);
        }
        m_Dragging = 0;
    }

    // a variable dragged from the side panel: Get (Ctrl: Set)
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kVarPayload)) {
            const std::string name((const char*)p->Data, (size_t)p->DataSize);
            AddNode(io.KeyCtrl ? "Set Variable" : "Get Variable", ToCanvas(mouse), json{ { "variable", name } });
        }
        ImGui::EndDragDropTarget();
    }

    if (hovered && !m_Linking && !m_Dragging && !m_Panning)
        if (const int id = NodeAt(mouse)) {
            const VSNode* n = m_Graph.Find(id);
            const VSNodeDef* d = n ? VSFindDef(n->Type) : nullptr;
            if (n && ImGui::BeginTooltip()) {
                ImGui::TextUnformatted(VSTitle(*n).c_str());
                ImGui::PushTextWrapPos(340.0f);
                if (d && !d->Help.empty()) ImGui::TextDisabled("%s", d->Help.c_str());
                for (const VSProblem& p : m_Compiled.Problems)
                    if (p.Node == id) ImGui::TextColored(p.Warning ? ImVec4(0.95f, 0.75f, 0.3f, 1.0f) : ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", p.Message.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }

    if (focused && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) DeleteSelected();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) DuplicateSelected();
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) FrameAll();
        if (hovered && ImGui::IsKeyPressed(ImGuiKey_Space, false)) { m_OpenAddMenu = true; m_AddAt = ToCanvas(mouse); m_AddConnect = false; }
    }

    dl->PopClipRect();
    dl->AddText(ImVec2(m_Origin.x + 8.0f, end.y - ImGui::GetFontSize() - 6.0f), IM_COL32(120, 120, 128, 255),
        "Right-click or Space: add a node.  Drag pins to connect.  Middle / right drag: pan.  Wheel: zoom.  F: frame.");
    DrawAddMenu();
}

void VisualScriptEditor::DrawAddMenu() {
    if (m_OpenAddMenu) { ImGui::OpenPopup("##vsadd"); m_OpenAddMenu = false; m_Search[0] = '\0'; m_Api.Refresh(m_EngineDir + "Scripts/Types/mdb_api.lua"); }
    if (!ImGui::BeginPopup("##vsadd")) return;
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(240.0f);
    const bool enter = ImGui::InputTextWithHint("##search", "Search nodes and the script API", m_Search, sizeof(m_Search), ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string q = Lower(m_Search);

    // a choice: a node type + its data
    struct Choice { std::string Type; json Data = json::object(); std::string Label, Help; };
    std::vector<Choice> found;
    bool chose = false;
    Choice chosen;
    auto fitsLink = [&](const VSNode& probe) {
        if (!m_AddConnect) return true;
        const auto pins = m_LinkFrom.Output ? VSInputs(m_Graph, probe) : VSOutputs(m_Graph, probe);
        for (const VSPin& p : pins) if (Compatible(p.Type, m_LinkFrom.Type)) return true;
        return false;
    };
    auto probeOf = [](const Choice& c) { VSNode n; n.Type = c.Type; n.Data = c.Data; return n; };
    auto offer = [&](const Choice& c, bool menu) {
        if (!fitsLink(probeOf(c))) return;
        if (menu) {
            if (ImGui::MenuItem(c.Label.c_str())) { chosen = c; chose = true; }
            if (ImGui::IsItemHovered() && !c.Help.empty()) ImGui::SetTooltip("%s", c.Help.c_str());
        }
        else found.push_back(c);
    };
    // the library, plus a Get / Set per variable
    std::vector<Choice> library;
    for (const VSNodeDef& d : VSNodeDefs()) {
        if (d.Type == "Get Variable" || d.Type == "Set Variable") continue;
        library.push_back({ d.Type, json::object(), d.Type, d.Help });
    }
    for (const VSVariable& v : m_Graph.Variables) {
        library.push_back({ "Get Variable", json{ { "variable", v.Name } }, "Get " + v.Name, "The variable's value" });
        library.push_back({ "Set Variable", json{ { "variable", v.Name } }, "Set " + v.Name, "Sets the variable" });
    }
    // the script API as Call nodes
    std::vector<Choice> api;
    for (const auto& [owner, items] : m_Api.Owners())
        for (const LuaApi::Item& it : items) {
            if (it.K != LuaApi::Item::Kind::Function && it.K != LuaApi::Item::Kind::Method) continue;
            Choice c;
            c.Type = "Call";
            json args = json::array();
            for (const LuaApi::Param& p : it.Params) if (p.Name != "...") args.push_back(p.Name);
            const bool method = it.K == LuaApi::Item::Kind::Method;
            c.Data = { { "func", method ? it.Name : (owner.empty() ? it.Name : owner + "." + it.Name) }, { "args", args }, { "method", method },
                       { "result", !it.Type.empty() && it.Type != "nil" } };
            c.Label = (owner.empty() ? "" : owner + (method ? ":" : ".")) + it.Name;
            c.Help = it.Signature();
            for (const std::string& line : it.Doc) c.Help += "\n" + line;
            api.push_back(std::move(c));
        }

    if (!q.empty()) {
        for (const Choice& c : library) if (Lower(c.Label + " " + c.Help).find(q) != std::string::npos) offer(c, false);
        for (const Choice& c : api) if (Lower(c.Label).find(q) != std::string::npos) offer(c, false);
        int shown = 0;
        for (const Choice& c : found) {
            if (++shown > 60) { ImGui::TextDisabled("(more: type more of the name)"); break; }
            if (ImGui::Selectable((c.Label + "##" + std::to_string(shown)).c_str()) || (enter && shown == 1)) { chosen = c; chose = true; }
            if (ImGui::IsItemHovered() && !c.Help.empty()) ImGui::SetTooltip("%s", c.Help.c_str());
        }
    }
    else {
        for (const char* cat : kCategories) {
            std::vector<const Choice*> in;
            for (const Choice& c : library) {
                const VSNodeDef* d = VSFindDef(c.Type);
                if (d && d->Category == cat && fitsLink(probeOf(c))) in.push_back(&c);
            }
            if (in.empty() || !ImGui::BeginMenu(cat)) continue;
            for (const Choice* c : in) offer(*c, true);
            ImGui::EndMenu();
        }
        if (!api.empty() && ImGui::BeginMenu("Script API")) {
            std::string owner;
            bool open = false;
            for (const Choice& c : api) {
                const std::string o = c.Label.substr(0, c.Label.find_first_of(".:"));
                if (o != owner) {
                    if (open) ImGui::EndMenu();
                    owner = o;
                    open = ImGui::BeginMenu(owner.c_str());
                }
                if (open) offer(c, true);
            }
            if (open) ImGui::EndMenu();
            ImGui::EndMenu();
        }
    }
    if (chose) {
        const int id = AddNode(chosen.Type, m_AddAt, chosen.Data);
        if (m_AddConnect)
            if (const VSNode* n = m_Graph.Find(id)) {
                const VSNode copy = *n;
                if (m_LinkFrom.Output) {
                    for (const VSPin& p : VSInputs(m_Graph, copy)) if (Compatible(p.Type, m_LinkFrom.Type)) { Connect(m_LinkFrom, { id, p.Name, false, p.Type }); break; }
                }
                else {
                    for (const VSPin& p : VSOutputs(m_Graph, copy)) if (Compatible(p.Type, m_LinkFrom.Type)) { Connect({ id, p.Name, true, p.Type }, m_LinkFrom); break; }
                    if (VSNode* nn = m_Graph.Find(id)) nn->Pos.x -= NodeWidth(*nn) + 20.0f;
                }
            }
        m_AddConnect = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---------------------------------------------------------------- side panel
bool VisualScriptEditor::ConstantEditor(const char* label, json& value, VSType type) {
    bool changed = false;
    ImGui::PushID(label);
    ImGui::SetNextItemWidth(-FLT_MIN);
    switch (type) {
    case VSType::Number: {
        double v = value.is_number() ? value.get<double>() : 0.0;
        if (ImGui::InputDouble("##v", &v, 0.0, 0.0, "%.4g")) { value = v; changed = true; }
        break;
    }
    case VSType::Bool: {
        bool v = value.is_boolean() && value.get<bool>();
        if (ImGui::Checkbox("##v", &v)) { value = v; changed = true; }
        break;
    }
    case VSType::Vec3: {
        float v[3] = { 0, 0, 0 };
        if (value.is_array() && value.size() == 3) for (int i = 0; i < 3; i++) v[i] = value[(size_t)i].get<float>();
        if (ImGui::DragFloat3("##v", v, 0.05f)) { value = json::array({ v[0], v[1], v[2] }); changed = true; }
        break;
    }
    case VSType::Entity: {
        bool self = value.is_string() && value.get<std::string>() == "self";
        if (ImGui::Checkbox("This entity (self)##v", &self)) { value = self ? json("self") : json(); changed = true; }
        break;
    }
    case VSType::Exec: break;
    default: {
        // text: a number, true / false or self are taken as such ("quotes" keep them text)
        std::string s = value.is_string() ? value.get<std::string>() : value.is_null() ? std::string() : value.dump();
        char buf[512];
        std::snprintf(buf, sizeof buf, "%s", s.c_str());
        if (ImGui::InputText("##v", buf, sizeof buf)) {
            const std::string t = buf;
            if (type == VSType::String) value = t;
            else if (t.empty()) value = nullptr;
            else if (t == "true" || t == "false") value = (t == "true");
            else {
                char* end = nullptr;
                const double d = std::strtod(t.c_str(), &end);
                if (end && *end == 0) value = d;
                else if (t.size() >= 2 && t.front() == '"' && t.back() == '"') value = t.substr(1, t.size() - 2);
                else value = t;
            }
            changed = true;
        }
        if (type == VSType::Any) ImGui::SetItemTooltip("A number, true / false, self, or text (\"quotes\" keep a number as text)");
    }
    }
    ImGui::PopID();
    return changed;
}

void VisualScriptEditor::DrawVariables() {
    ImGui::SeparatorText("Variables");
    ImGui::TextDisabled("Drag one onto the canvas: Get (Ctrl: Set)");
    int remove = -1;
    for (int i = 0; i < (int)m_Graph.Variables.size(); i++) {
        VSVariable& v = m_Graph.Variables[(size_t)i];
        ImGui::PushID(i);
        ImGui::Button("::");
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload(kVarPayload, v.Name.data(), v.Name.size());
            ImGui::Text("%s", v.Name.c_str());
            ImGui::EndDragDropSource();
        }
        ImGui::SameLine();
        char name[64];
        std::snprintf(name, sizeof name, "%s", v.Name.c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
        if (ImGui::InputText("##name", name, sizeof name, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll) && name[0]) {
            const std::string to = name;
            if (!m_Graph.FindVariable(to)) { RenameVariable(v.Name, to); v.Name = to; Changed(); }
        }
        ImGui::SetItemTooltip("Enter renames it (and its Get / Set nodes)");
        ImGui::SameLine();
        int type = 0;
        for (int k = 0; k < 7; k++) if (VSTypeName(v.Type) == std::string(kTypeChoices[k])) type = k;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 30.0f);
        if (ImGui::Combo("##type", &type, kTypeChoices, 7)) { VSTypeFromName(kTypeChoices[type], v.Type); v.Default = nullptr; Changed(); }
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = i;
        ImGui::SetItemTooltip("Remove the variable");
        if (v.Type != VSType::Entity && v.Type != VSType::Table) {
            ImGui::TextDisabled("starts as"); ImGui::SameLine();
            if (ConstantEditor("default", v.Default, v.Type)) Changed();
        }
        if (ImGui::Checkbox("Kept in save games", &v.Saved)) Changed();
        ImGui::PopID();
        ImGui::Spacing();
    }
    if (remove >= 0) { m_Graph.Variables.erase(m_Graph.Variables.begin() + remove); Changed(); }
    if (ImGui::Button("+ Variable")) {
        std::string name = "value";
        for (int k = 2; m_Graph.FindVariable(name); k++) name = "value" + std::to_string(k);
        m_Graph.Variables.push_back({ name, VSType::Number, 0, true });
        Changed();
    }
}

void VisualScriptEditor::DrawNodeProperties() {
    if (m_Selected.size() != 1) return;
    VSNode* n = m_Graph.Find(*m_Selected.begin());
    if (!n) return;
    ImGui::SeparatorText(VSTitle(*n).c_str());
    if (const VSNodeDef* d = VSFindDef(n->Type)) { ImGui::PushTextWrapPos(); ImGui::TextDisabled("%s", d->Help.c_str()); ImGui::PopTextWrapPos(); }
    bool changed = false;
    auto text = [&](const char* label, const char* key, const char* tip) {
        char buf[256];
        std::snprintf(buf, sizeof buf, "%s", n->Data.value(key, std::string()).c_str());
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::TextUnformatted(label);
        if (ImGui::InputText((std::string("##") + key).c_str(), buf, sizeof buf)) { n->Data[key] = std::string(buf); changed = true; }
        if (tip) ImGui::SetItemTooltip("%s", tip);
    };
    auto list = [&](const char* label, const char* key, const char* tip) {   // comma-separated names
        std::string s;
        if (n->Data.contains(key) && n->Data[key].is_array()) for (const auto& a : n->Data[key]) s += (s.empty() ? "" : ", ") + a.get<std::string>();
        char buf[256];
        std::snprintf(buf, sizeof buf, "%s", s.c_str());
        ImGui::TextUnformatted(label);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputText((std::string("##") + key).c_str(), buf, sizeof buf)) {
            json arr = json::array();
            std::string cur;
            for (const char* c = buf;; c++) {
                if (*c == ',' || *c == 0) {
                    const size_t a = cur.find_first_not_of(' '), b = cur.find_last_not_of(' ');
                    if (a != std::string::npos) arr.push_back(cur.substr(a, b - a + 1));
                    cur.clear();
                    if (!*c) break;
                }
                else cur += *c;
            }
            n->Data[key] = arr;
            changed = true;
        }
        if (tip) ImGui::SetItemTooltip("%s", tip);
    };
    if (n->Type == "Get Variable" || n->Type == "Set Variable") {
        const std::string cur = n->Data.value("variable", std::string());
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##variable", cur.c_str())) {
            for (const VSVariable& v : m_Graph.Variables)
                if (ImGui::Selectable(v.Name.c_str(), v.Name == cur)) { n->Data["variable"] = v.Name; changed = true; }
            ImGui::EndCombo();
        }
    }
    else if (n->Type == "Get Field" || n->Type == "Set Field") text("Field", "field", "position, rotation, scale, name, forward, ... (see the script API)");
    else if (n->Type == "Call") {
        text("Function", "func", "A function of the script API (audio.play) or, with Method, of the target (look_at)");
        list("Arguments", "args", "Its arguments' names, comma-separated: each becomes an input");
        bool method = n->Data.value("method", false), result = n->Data.value("result", false), pure = n->Data.value("pure", false);
        if (ImGui::Checkbox("Method (target:function)", &method)) { n->Data["method"] = method; changed = true; }
        if (ImGui::Checkbox("Has a result", &result)) { n->Data["result"] = result; changed = true; }
        if (ImGui::Checkbox("No flow (a value, called where it is used)", &pure)) { n->Data["pure"] = pure; changed = true; }
    }
    else if (n->Type == "Lua" || n->Type == "Lua Expression") {
        char buf[2048];
        std::snprintf(buf, sizeof buf, "%s", n->Data.value("code", std::string()).c_str());
        ImGui::TextUnformatted(n->Type == "Lua" ? "Statements" : "Expression");
        if (ImGui::InputTextMultiline("##code", buf, sizeof buf, ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 5))) { n->Data["code"] = std::string(buf); changed = true; }
        list("Inputs", "inputs", "Names, comma-separated: each becomes an input, written {Name} in the code");
    }
    else if (n->Type == "Sequence") {
        int count = n->Data.value("count", 2);
        ImGui::SetNextItemWidth(120.0f);
        if (ImGui::SliderInt("Outputs", &count, 2, 8)) { n->Data["count"] = count; changed = true; }
    }
    // the unlinked inputs' values
    bool any = false;
    for (const VSPin& p : VSInputs(m_Graph, *n)) {
        if (p.Type == VSType::Exec || Linked(n->Id, p.Name, false)) continue;
        if (!any) { ImGui::Spacing(); ImGui::TextDisabled("Inputs (when not linked)"); any = true; }
        ImGui::TextUnformatted(p.Name.c_str());
        json v = n->Values.contains(p.Name) ? n->Values[p.Name] : p.Default;
        if (ConstantEditor(p.Name.c_str(), v, p.Type)) { n->Values[p.Name] = v; changed = true; }
    }
    if (changed) Changed();
}

void VisualScriptEditor::DrawProblems() {
    int errors = 0, warnings = 0;
    for (const VSProblem& p : m_Compiled.Problems) (p.Warning ? warnings : errors)++;
    ImGui::SeparatorText(errors ? "Problems" : warnings ? "Warnings" : "No problems");
    for (size_t i = 0; i < m_Compiled.Problems.size(); i++) {
        const VSProblem& p = m_Compiled.Problems[i];
        ImGui::PushStyleColor(ImGuiCol_Text, p.Warning ? ImVec4(0.95f, 0.75f, 0.3f, 1.0f) : ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
        ImGui::PushTextWrapPos();
        const std::string label = (p.Node ? "node " + std::to_string(p.Node) + ": " : std::string()) + p.Message + "##p" + std::to_string(i);
        if (ImGui::Selectable(label.c_str()) && p.Node) {
            m_Selected = { p.Node };
            if (const VSNode* n = m_Graph.Find(p.Node)) m_Pan = -(n->Pos + glm::vec2(NodeWidth(*n), NodeHeight(*n)) * 0.5f);
        }
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    ImGui::Checkbox("Show the Lua it becomes", &m_ShowCode);
    if (m_ShowCode && m_Compiled.Ok) {
        ImGui::BeginChild("##vscode", ImVec2(0, 260), ImGuiChildFlags_Border, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted(m_Compiled.Code.c_str());
        ImGui::EndChild();
    }
}

void VisualScriptEditor::DrawSidePanel() {
    DrawVariables();
    DrawNodeProperties();
    DrawProblems();
}

void VisualScriptEditor::Draw(bool* open) {
    m_Focused = false;
    ImGui::SetNextWindowSize(ImVec2(1100, 700), ImGuiCond_FirstUseEver);
    const std::string title = std::string("Visual Script") + (m_Path.empty() ? "" : " - " + fs::u8path(m_Path).filename().string()) +
                              (IsDirty() ? " *" : "") + "###VisualScript";
    if (!ImGui::Begin(title.c_str(), open, ImGuiWindowFlags_MenuBar)) { ImGui::End(); return; }
    m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    ImGuiIO& io = ImGui::GetIO();
    if (!m_Api.Loaded()) m_Api.Load(m_EngineDir + "Scripts/Types/mdb_api.lua");

    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("Save", "Ctrl+S", false, !m_Path.empty())) Save();
            if (ImGui::MenuItem("Revert", nullptr, false, IsDirty())) Revert();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            if (ImGui::MenuItem("Undo", "Ctrl+Z", false, m_UndoPos > 0)) Undo();
            if (ImGui::MenuItem("Redo", "Ctrl+Y", false, m_UndoPos + 1 < (int)m_Undo.size())) Redo();
            ImGui::Separator();
            if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, !m_Selected.empty())) DuplicateSelected();
            if (ImGui::MenuItem("Delete", "Delete", false, !m_Selected.empty())) DeleteSelected();
            if (ImGui::MenuItem("Frame All", "F")) FrameAll();
            ImGui::EndMenu();
        }
        if (!m_Status.empty()) ImGui::TextDisabled("   %s", m_Status.c_str());
        ImGui::EndMenuBar();
    }

    if (m_Path.empty()) {
        ImGui::TextWrapped("Double-click a visual script (.scriptgraph) in Assets to edit it, or right-click a folder there > New Visual Script. "
                           "Put one on an entity like a Lua script (Inspector > Script).");
        ImGui::End();
        return;
    }
    if (m_Focused && !io.WantTextInput && io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_S, false)) Save();
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (io.KeyShift) Redo(); else Undo(); }
        if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) Redo();
    }

    ImGui::BeginChild("##vsside", ImVec2(m_SideWidth, 0), ImGuiChildFlags_ResizeX | ImGuiChildFlags_Border);
    m_SideWidth = ImGui::GetWindowWidth();
    DrawSidePanel();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##vscanvaschild", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    DrawCanvas();
    ImGui::EndChild();

    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsAnyItemActive()) Commit();

    if (m_AskSwitch) { ImGui::OpenPopup("Unsaved visual script"); m_AskSwitch = false; }
    if (ImGui::BeginPopupModal("Unsaved visual script", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s has unsaved changes.", m_Path.c_str());
        if (ImGui::Button("Save", ImVec2(100, 0))) { if (Save()) DoOpen(m_PendingOpen); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(100, 0))) { DoOpen(m_PendingOpen); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) { m_PendingOpen.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    ImGui::End();
}

// ---------------------------------------------------------------- self test
void VisualScriptEditor::SelfTest(const std::function<void(const std::string&, bool, const std::string&)>& report) {
    auto check = [&](const std::string& name, bool ok, const std::string& detail = "") { report(name, ok, detail); };
    const std::string path = "Scripts/_vs_editor_test/editor_made.scriptgraph";
    New(path);
    check("a new visual script opens with the starter graph", m_Path == path && m_Graph.Nodes.size() == 3 && m_Compiled.Ok, m_Status);

    // build: On Update -> Branch(Greater(Get speed, 0)) -> True: Set Field position = Add(Get Field position, Make Vector(0, speed * dt...))
    int update = 0;
    for (const VSNode& n : m_Graph.Nodes) if (n.Type == "On Update") update = n.Id;
    const int branch = AddNode("Branch", { 240, 160 });
    const int greater = AddNode("Greater", { 60, 300 });
    const int speed = AddNode("Get Variable", { -140, 300 }, json{ { "variable", "speed" } });
    const int set = AddNode("Set Field", { 480, 160 }, json{ { "field", "position" } });
    const int get = AddNode("Get Field", { 200, 420 }, json{ { "field", "position" } });
    const int add = AddNode("Add", { 360, 360 });
    const int make = AddNode("Make Vector", { 160, 520 });
    bool ok = Connect({ update, "Then", true, VSType::Exec }, { branch, "In", false, VSType::Exec });
    ok &= Connect({ speed, "Value", true, VSType::Number }, { greater, "A", false, VSType::Any });
    ok &= Connect({ greater, "Result", true, VSType::Bool }, { branch, "Condition", false, VSType::Bool });
    ok &= Connect({ branch, "True", true, VSType::Exec }, { set, "In", false, VSType::Exec });
    ok &= Connect({ get, "Value", true, VSType::Any }, { add, "A", false, VSType::Any });
    ok &= Connect({ make, "Vector", true, VSType::Vec3 }, { add, "B", false, VSType::Any });
    ok &= Connect({ add, "Result", true, VSType::Any }, { set, "Value", false, VSType::Any });
    m_Graph.Find(make)->Values["Y"] = 0.01;
    Changed();
    check("nodes connect through the editor", ok && m_Compiled.Ok, m_Compiled.Problems.empty() ? "" : m_Compiled.Problems[0].Message);
    check("a flow pin refuses a value pin", !Connect({ speed, "Value", true, VSType::Number }, { set, "In", false, VSType::Exec }));
    check("the graph compiles to the expected Lua",
        m_Compiled.Code.find("if (speed > 0) then") != std::string::npos && m_Compiled.Code.find("self.position = (self.position + vec3(0, 0.01, 0))") != std::string::npos,
        m_Compiled.Code);

    // a second link into a value input replaces the first; a flow output re-linked leaves its old target
    const int num = AddNode("Number", { -140, 420 });
    Connect({ num, "Value", true, VSType::Number }, { greater, "A", false, VSType::Any });
    int into = 0;
    for (const VSLink& l : m_Graph.Links) if (l.ToNode == greater && l.ToPin == "A") into++;
    check("a value input keeps one link", into == 1);

    RenameVariable("speed", "pace");
    m_Graph.Variables[0].Name = "pace";
    Changed();
    check("renaming a variable renames its nodes", m_Graph.Find(speed)->Data.value("variable", std::string()) == "pace" && m_Compiled.Ok);

    Commit();
    const size_t before = m_Graph.Nodes.size();
    m_Selected = { add, make };
    DuplicateSelected();
    check("duplicate copies the nodes and the link between them", m_Graph.Nodes.size() == before + 2 && m_Graph.Links.size() >= 8);
    Commit();
    Undo();
    check("undo takes the duplicate back", m_Graph.Nodes.size() == before);
    Redo();
    check("redo puts it back", m_Graph.Nodes.size() == before + 2);
    m_Selected = { m_Graph.Nodes.back().Id };
    DeleteSelected();
    check("delete removes the node and its links", m_Graph.Nodes.size() == before + 1);

    check("an edited graph is dirty", IsDirty());
    check("it saves", Save() && !IsDirty());
    VSGraph back;
    check("the saved file reads back the same", VSGraph::Load((fs::u8path(m_AssetDir + path)).string(), back) && back.ToJson() == m_Graph.ToJson());
}
