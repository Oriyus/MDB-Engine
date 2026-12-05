#include "ScriptDebuggerWindow.h"

#include <imgui.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace Engine;
namespace fs = std::filesystem;

std::string ScriptDebuggerWindow::PathOf(const std::string& source) const {
    if (source.rfind("Engine/", 0) == 0) return EngineDir + source.substr(7);
    return AssetDir + source;
}

void ScriptDebuggerWindow::ListScripts() {
    m_Scripts.clear();
    std::error_code ec;
    auto scan = [&](const std::string& root, const std::string& prefix) {
        const fs::path dir = fs::u8path(root) / "Scripts";
        if (!fs::is_directory(dir, ec)) return;
        for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (it->path().extension() != ".lua") continue;
            std::string rel = fs::relative(it->path(), fs::u8path(root), ec).generic_string();
            m_Scripts.push_back(prefix + rel);
        }
    };
    scan(AssetDir, "");
    scan(EngineDir, "Engine/");
    std::sort(m_Scripts.begin(), m_Scripts.end());
}

void ScriptDebuggerWindow::OpenFile(const std::string& source, int line) {
    if (source.empty()) return;
    if (source != m_File) {
        m_File = source;
        m_Lines.clear();
        std::ifstream in(fs::u8path(PathOf(source)), std::ios::binary);
        std::string l;
        while (std::getline(in, l)) {
            if (!l.empty() && l.back() == '\r') l.pop_back();
            for (char& c : l) if (c == '\t') c = ' ';
            m_Lines.push_back(l);
        }
    }
    if (line > 0) m_ScrollTo = line;
}

void ScriptDebuggerWindow::OnBreak(DebugBreak& b) {
    m_Frame = 0;
    m_Children.clear();
    if (!b.Frames.empty()) {
        // the innermost frame with a file (a pause inside a library function shows that file)
        for (size_t i = 0; i < b.Frames.size(); i++) if (!b.Frames[i].Source.empty()) { m_Frame = (int)i; break; }
        OpenFile(b.Frames[m_Frame].Source, b.Frames[m_Frame].Line);
    }
    Refresh(b);
}

void ScriptDebuggerWindow::Refresh(DebugBreak& b) {
    m_Children.clear();
    m_Locals = b.Locals ? b.Locals(m_Frame) : std::vector<DebugVar>{};
    m_Upvalues = b.Upvalues ? b.Upvalues(m_Frame) : std::vector<DebugVar>{};
    m_WatchValues.clear();
    for (const auto& w : m_Watches) {
        bool ok = false;
        std::string v = b.Evaluate ? b.Evaluate(m_Frame, w, ok) : "";
        m_WatchValues.push_back({ ok, v });
    }
}

void ScriptDebuggerWindow::Draw(bool* open, DebugBreak* paused) {
    ImGui::SetNextWindowSize(ImVec2(900, 600), ImGuiCond_FirstUseEver);
    std::string title = paused ? "Script Debugger (paused)###ScriptDebugger" : "Script Debugger###ScriptDebugger";
    if (!ImGui::Begin(title.c_str(), open)) { ImGui::End(); return; }
    DrawToolbar(paused);
    ImGui::Separator();
    const float sideW = paused ? std::max(ImGui::GetContentRegionAvail().x * 0.4f, 260.0f) : 0.0f;
    ImGui::BeginChild("##source", ImVec2(paused ? -sideW : 0.0f, 0.0f), ImGuiChildFlags_None);
    DrawSource(paused);
    ImGui::EndChild();
    if (paused) {
        ImGui::SameLine();
        ImGui::BeginChild("##paused", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
        DrawPausedPanels(*paused);
        ImGui::EndChild();
    }
    ImGui::End();
}

void ScriptDebuggerWindow::DrawToolbar(DebugBreak* paused) {
    ScriptDebugger& d = ScriptDebugger::Get();
    if (paused) {
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::Button("Continue (F5)") || ImGui::IsKeyPressed(ImGuiKey_F5, false)) Act(DebugAction::Continue);
        ImGui::SameLine();
        if (ImGui::Button("Step Over (F10)") || ImGui::IsKeyPressed(ImGuiKey_F10, false)) Act(DebugAction::StepOver);
        ImGui::SameLine();
        if (ImGui::Button("Step Into (F11)") || (ImGui::IsKeyPressed(ImGuiKey_F11, false) && !io.KeyShift)) Act(DebugAction::StepInto);
        ImGui::SameLine();
        if (ImGui::Button("Step Out (Shift+F11)") || (ImGui::IsKeyPressed(ImGuiKey_F11, false) && io.KeyShift)) Act(DebugAction::StepOut);
        ImGui::SameLine();
        if (ImGui::Button("Stop Play")) Act(DebugAction::Stop);
        ImGui::SetItemTooltip("Stops playing (no more breaks until the next Play)");
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "%s", paused->Reason == "error" ? "Error" : "Paused");
    }
    else {
        ImGui::BeginDisabled(!d.Attached());
        if (ImGui::Button("Pause")) d.Pause();
        ImGui::SetItemTooltip("Breaks at the next line any script runs (Play only)");
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    bool onError = d.BreakOnError();
    if (ImGui::Checkbox("Break on errors", &onError)) d.SetBreakOnError(onError);
    ImGui::SetItemTooltip("A script error pauses where it happened, with its locals, before the script is turned off");
    ImGui::SameLine();
    ImGui::BeginDisabled(d.Breakpoints().empty());
    if (ImGui::Button("Clear breakpoints")) d.ClearBreakpoints();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x, 120.0f));
    if (ImGui::BeginCombo("##file", m_File.empty() ? "Open a script..." : m_File.c_str(), ImGuiComboFlags_HeightLarge)) {
        if (ImGui::IsWindowAppearing()) { ListScripts(); m_Filter[0] = 0; ImGui::SetKeyboardFocusHere(); }
        ImGui::InputTextWithHint("##filter", "filter", m_Filter, sizeof m_Filter);
        std::string f = m_Filter;
        std::transform(f.begin(), f.end(), f.begin(), ::tolower);
        for (const auto& s : m_Scripts) {
            std::string low = s;
            std::transform(low.begin(), low.end(), low.begin(), ::tolower);
            if (!f.empty() && low.find(f) == std::string::npos) continue;
            int count = 0;
            for (const auto& bp : d.Breakpoints()) if (bp.first == s) count++;
            std::string label = count ? s + "  (" + std::to_string(count) + ")" : s;
            if (ImGui::Selectable(label.c_str(), s == m_File)) OpenFile(s);
        }
        ImGui::EndCombo();
    }
    // breakpoints anywhere: a list to jump to them
    if (!d.Breakpoints().empty() && ImGui::TreeNode("Breakpoints", "Breakpoints (%d)", (int)d.Breakpoints().size())) {
        std::pair<std::string, int> drop{ "", 0 };
        for (const auto& [src, line] : d.Breakpoints()) {
            ImGui::PushID((src + std::to_string(line)).c_str());
            if (ImGui::SmallButton("x")) drop = { src, line };
            ImGui::SameLine();
            if (ImGui::Selectable((src + ":" + std::to_string(line)).c_str())) OpenFile(src, line);
            ImGui::PopID();
        }
        if (drop.second) d.SetBreakpoint(drop.first, drop.second, false);
        ImGui::TreePop();
    }
}

void ScriptDebuggerWindow::DrawSource(DebugBreak* paused) {
    ScriptDebugger& d = ScriptDebugger::Get();
    if (m_File.empty()) {
        ImGui::TextDisabled("Open a script (the list above) and click left of a line to set a breakpoint.");
        ImGui::TextDisabled("Scripts stop there during Play; the editor waits until you continue.");
        return;
    }
    if (m_Lines.empty()) { ImGui::TextDisabled("%s: empty or not found", m_File.c_str()); return; }
    // where the paused frame is in this file
    int current = 0;
    if (paused && m_Frame < (int)paused->Frames.size() && paused->Frames[m_Frame].Source == m_File) current = paused->Frames[m_Frame].Line;

    ImFont* mono = Mono;
    if (mono) ImGui::PushFont(mono);
    const float lineH = ImGui::GetTextLineHeightWithSpacing();
    const float gutter = ImGui::CalcTextSize("00000").x + lineH;
    if (m_ScrollTo > 0) {
        ImGui::SetScrollY(std::max(0.0f, (m_ScrollTo - 1) * lineH - ImGui::GetWindowHeight() * 0.4f));
        m_ScrollTo = 0;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    m_HoverLine = 0;
    ImGuiListClipper clip;
    clip.Begin((int)m_Lines.size(), lineH);
    while (clip.Step()) {
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
            const int line = i + 1;
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            ImGui::PushID(line);
            ImGui::InvisibleButton("##row", ImVec2(std::max(w, 1.0f), lineH));
            const bool hovered = ImGui::IsItemHovered();
            if (hovered) m_HoverLine = line;
            const bool inGutter = ImGui::GetIO().MousePos.x < p.x + gutter;
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && inGutter) d.ToggleBreakpoint(m_File, line);
            ImGui::PopID();
            if (line == current) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + lineH), IM_COL32(110, 90, 20, 160));
            else if (hovered) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + lineH), IM_COL32(255, 255, 255, 14));
            const bool bp = d.HasBreakpoint(m_File, line);
            const ImVec2 c(p.x + lineH * 0.5f, p.y + lineH * 0.5f);
            if (bp) dl->AddCircleFilled(c, lineH * 0.32f, IM_COL32(220, 50, 50, 255));
            else if (hovered && inGutter) dl->AddCircle(c, lineH * 0.32f, IM_COL32(220, 50, 50, 140));
            if (line == current) {                   // an arrow at the paused line
                const float x = p.x + lineH * 0.15f, y = c.y;
                dl->AddTriangleFilled(ImVec2(x, y - lineH * 0.25f), ImVec2(x + lineH * 0.55f, y), ImVec2(x, y + lineH * 0.25f), IM_COL32(255, 210, 60, 255));
            }
            char num[16];
            std::snprintf(num, sizeof num, "%4d", line);
            dl->AddText(ImVec2(p.x + lineH, p.y), IM_COL32(120, 125, 135, 255), num);
            const std::string& text = m_Lines[i];
            const size_t comment = text.find("--");
            const ImVec2 tp(p.x + gutter, p.y);
            if (comment == std::string::npos) dl->AddText(tp, IM_COL32(220, 222, 228, 255), text.c_str());
            else {
                dl->AddText(tp, IM_COL32(220, 222, 228, 255), text.c_str(), text.c_str() + comment);
                const float cx = ImGui::CalcTextSize(text.c_str(), text.c_str() + comment).x;
                dl->AddText(ImVec2(tp.x + cx, tp.y), IM_COL32(110, 160, 110, 255), text.c_str() + comment);
            }
        }
    }
    clip.End();
    // F9 toggles a breakpoint on the hovered line
    if (m_HoverLine && ImGui::IsWindowHovered() && ImGui::IsKeyPressed(ImGuiKey_F9, false)) d.ToggleBreakpoint(m_File, m_HoverLine);
    // while paused, the value of the word under the pointer
    if (paused && m_HoverLine && ImGui::IsWindowHovered() && paused->Evaluate) {
        const std::string& text = m_Lines[m_HoverLine - 1];
        const float x = ImGui::GetIO().MousePos.x - (ImGui::GetWindowPos().x + ImGui::GetStyle().WindowPadding.x + gutter - ImGui::GetScrollX());
        if (x > 0.0f) {
            // the character under the pointer, then the name round it (letters, digits, _ and . for fields)
            size_t at = 0;
            while (at < text.size() && ImGui::CalcTextSize(text.c_str(), text.c_str() + at + 1).x < x) at++;
            auto word = [](char c) { return std::isalnum((unsigned char)c) || c == '_' || c == '.'; };
            if (at < text.size() && word(text[at]) && !std::isdigit((unsigned char)text[at])) {
                size_t a = at, b = at;
                while (a > 0 && word(text[a - 1])) a--;
                while (b < text.size() && word(text[b])) b++;
                std::string name = text.substr(a, b - a);
                while (!name.empty() && name.back() == '.') name.pop_back();
                static const char* kKeywords[] = { "local", "function", "end", "if", "then", "else", "elseif", "for", "in", "do",
                    "while", "repeat", "until", "return", "and", "or", "not", "nil", "true", "false", "break", "goto" };
                const bool keyword = std::any_of(std::begin(kKeywords), std::end(kKeywords), [&](const char* k) { return name == k; });
                if (!name.empty() && !keyword && !std::isdigit((unsigned char)name[0])) {
                    static std::string lastName, lastValue;
                    static int lastFrame = -1;
                    static const void* lastBreak = nullptr;
                    if (name != lastName || lastFrame != m_Frame || lastBreak != paused) {
                        bool ok = false;
                        lastValue = paused->Evaluate(m_Frame, name, ok);
                        if (!ok) lastValue.clear();
                        lastName = name; lastFrame = m_Frame; lastBreak = paused;
                    }
                    if (!lastValue.empty()) ImGui::SetTooltip("%s = %s", name.c_str(), lastValue.c_str());
                }
            }
        }
    }
    if (mono) ImGui::PopFont();
}

void ScriptDebuggerWindow::DrawVars(DebugBreak& b, const std::vector<DebugVar>& vars, int depth) {
    for (size_t i = 0; i < vars.size(); i++) {
        const DebugVar& v = vars[i];
        ImGui::PushID((int)i);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        bool openNode = false;
        if (v.Ref > 0 && depth < 8) {
            openNode = ImGui::TreeNodeEx(v.Name.c_str(), ImGuiTreeNodeFlags_SpanFullWidth);
        }
        else ImGui::TreeNodeEx(v.Name.c_str(), ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanFullWidth);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(v.Value.c_str());
        if (ImGui::IsItemHovered() && v.Value.size() > 40) ImGui::SetTooltip("%s", v.Value.c_str());
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", v.Type.c_str());
        if (openNode) {
            auto it = m_Children.find(v.Ref);
            if (it == m_Children.end()) it = m_Children.emplace(v.Ref, b.Children ? b.Children(v.Ref) : std::vector<DebugVar>{}).first;
            const std::vector<DebugVar> kids = it->second;     // a copy: drawing may add to the map
            DrawVars(b, kids, depth + 1);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
}

void ScriptDebuggerWindow::DrawPausedPanels(DebugBreak& b) {
    if (b.Reason == "error") ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", b.Error.c_str());
    else if (!b.Label.empty()) ImGui::Text("debugger.break_here(\"%s\")", b.Label.c_str());
    if (ImGui::CollapsingHeader("Call stack", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (size_t i = 0; i < b.Frames.size(); i++) {
            const DebugFrame& f = b.Frames[i];
            std::string label = f.What == "C" ? "[C] " + f.Function : f.Function + "   " + f.Source + ":" + std::to_string(f.Line);
            ImGui::PushID((int)i);
            if (ImGui::Selectable(label.c_str(), (int)i == m_Frame) && f.What != "C") {
                m_Frame = (int)i;
                OpenFile(f.Source, f.Line);
                Refresh(b);
            }
            ImGui::PopID();
        }
    }
    const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;
    auto table = [&](const char* id, const std::vector<DebugVar>& vars) {
        if (vars.empty()) { ImGui::TextDisabled("(none)"); return; }
        if (ImGui::BeginTable(id, 3, tf)) {
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.35f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.5f);
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 0.15f);
            DrawVars(b, vars, 0);
            ImGui::EndTable();
        }
    };
    if (ImGui::CollapsingHeader("Locals", ImGuiTreeNodeFlags_DefaultOpen)) table("##locals", m_Locals);
    if (ImGui::CollapsingHeader("Upvalues")) table("##upvalues", m_Upvalues);
    if (ImGui::CollapsingHeader("Watch", ImGuiTreeNodeFlags_DefaultOpen)) {
        int drop = -1;
        for (size_t i = 0; i < m_Watches.size(); i++) {
            ImGui::PushID((int)i);
            if (ImGui::SmallButton("x")) drop = (int)i;
            ImGui::SameLine();
            const bool ok = i < m_WatchValues.size() && m_WatchValues[i].first;
            const std::string val = i < m_WatchValues.size() ? m_WatchValues[i].second : "";
            ImGui::TextUnformatted(m_Watches[i].c_str());
            ImGui::SameLine();
            if (ok) ImGui::TextUnformatted(("= " + val).c_str());
            else ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", val.c_str());
            ImGui::PopID();
        }
        if (drop >= 0) { m_Watches.erase(m_Watches.begin() + drop); Refresh(b); }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##watch", "add a watch (an expression)", m_WatchInput, sizeof m_WatchInput, ImGuiInputTextFlags_EnterReturnsTrue)
            && m_WatchInput[0]) {
            m_Watches.push_back(m_WatchInput);
            m_WatchInput[0] = 0;
            Refresh(b);
        }
    }
    if (ImGui::CollapsingHeader("Evaluate", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (const auto& [code, result] : m_EvalLog) {
            ImGui::TextDisabled("> %s", code.c_str());
            ImGui::TextWrapped("%s", result.c_str());
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (m_FocusEval) { ImGui::SetKeyboardFocusHere(); m_FocusEval = false; }
        if (ImGui::InputTextWithHint("##eval", "an expression, or a statement (x = 5 changes x)", m_Eval, sizeof m_Eval,
            ImGuiInputTextFlags_EnterReturnsTrue) && m_Eval[0] && b.Evaluate) {
            bool ok = false;
            std::string r = b.Evaluate(m_Frame, m_Eval, ok);
            m_EvalLog.push_back({ m_Eval, ok ? r : "error: " + r });
            if (m_EvalLog.size() > 30) m_EvalLog.erase(m_EvalLog.begin());
            m_Eval[0] = 0;
            m_FocusEval = true;
            Refresh(b);                                  // it may have changed something
        }
    }
}
