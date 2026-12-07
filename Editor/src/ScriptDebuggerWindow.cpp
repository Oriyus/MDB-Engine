#include "ScriptDebuggerWindow.h"
#include "Platform.h"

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

long long ScriptDebuggerWindow::DiskStamp() const {
    std::error_code ec;
    const auto t = fs::last_write_time(fs::u8path(PathOf(m_File)), ec);
    return ec ? 0 : (long long)t.time_since_epoch().count();
}

void ScriptDebuggerWindow::Load(const std::string& source) {
    m_File = source;
    std::ifstream in(fs::u8path(PathOf(source)), std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    m_Editor.SetText(ss.str());
    m_Stamp = DiskStamp();
    m_DiskChanged = false;
    m_Status.clear();
}

void ScriptDebuggerWindow::OpenFile(const std::string& source, int line) {
    if (source.empty()) return;
    if (source != m_File) {
        if (IsDirty()) { m_AskFile = source; m_AskLine = line; m_Ask = true; return; }   // asked first (DrawAskModal)
        m_Ask = false; m_AskFile.clear();   // (a question about an earlier file is moot now)
        Load(source);
    }
    if (line > 0) m_Editor.GoToLine(line);
}

bool ScriptDebuggerWindow::Save() {
    if (m_File.empty()) return false;
    const fs::path path = fs::u8path(PathOf(m_File)), temp = fs::u8path(PathOf(m_File) + ".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        const std::string text = m_Editor.Text();
        if (!out || !out.write(text.data(), (std::streamsize)text.size())) { m_Status = "Couldn't write " + m_File; return false; }
    }
    std::error_code ec;
    fs::rename(temp, path, ec);                  // whole or not at all
    if (ec) { fs::remove(temp, ec); m_Status = "Couldn't replace " + m_File; return false; }
    m_Editor.MarkSaved();
    m_Stamp = DiskStamp();
    m_DiskChanged = false;
    m_Status = "Saved " + m_File;
    if (OnSaved) OnSaved(m_File);
    return true;
}

void ScriptDebuggerWindow::Discard() {
    if (m_File.empty()) return;
    const CodeEditor::Pos caret = m_Editor.Caret();
    Load(m_File);
    m_Editor.GoToLine(caret.Line + 1);
}

// Twice a second: a file changed by another program reloads (or, with unsaved edits here, asks)
void ScriptDebuggerWindow::CheckDisk() {
    if (m_File.empty() || ImGui::GetTime() - m_LastCheck < 0.5) return;
    m_LastCheck = ImGui::GetTime();
    const long long now = DiskStamp();
    if (now == 0 || now == m_Stamp) return;
    if (!m_Editor.Dirty()) { Discard(); m_Status = m_File + " changed on disk: reloaded"; }
    else m_DiskChanged = true;
    m_Stamp = now;
}

void ScriptDebuggerWindow::DrawAskModal() {
    if (m_Ask && !ImGui::IsPopupOpen("Unsaved script")) ImGui::OpenPopup("Unsaved script");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Unsaved script", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::Text("%s has unsaved changes.", m_File.c_str());
    ImGui::Spacing();
    auto go = [&]() {
        m_Ask = false;
        ImGui::CloseCurrentPopup();
        const std::string file = m_AskFile;
        m_AskFile.clear();
        Load(file);
        if (m_AskLine > 0) m_Editor.GoToLine(m_AskLine);
    };
    if (ImGui::Button("Save", ImVec2(110, 0)) && Save()) go();
    ImGui::SameLine();
    if (ImGui::Button("Discard", ImVec2(110, 0))) go();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(110, 0))) { m_Ask = false; m_AskFile.clear(); ImGui::CloseCurrentPopup(); }
    ImGui::EndPopup();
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


void ScriptDebuggerWindow::HookApi() {
    const std::string file = EngineDir + "Scripts/Types/mdb_api.lua";
    if (!m_ApiHooked) {
        m_ApiHooked = true;
        m_Api.Load(file);   // without it, completion still offers keywords and the script's own names
        m_Editor.Completer = [this](const std::string& line, int col, bool ask, const std::vector<std::string>& lines) { return m_Api.Complete(line, col, ask, lines); };
        m_Editor.SignatureHelp = [this](const std::string& line, int col) { return m_Api.SignatureAt(line, col); };
    }
    m_Api.Refresh(file);
}

void ScriptDebuggerWindow::Draw(bool* open, DebugBreak* paused) {
    ImGui::SetNextWindowSize(ImVec2(900, 600), ImGuiCond_FirstUseEver);
    std::string title = std::string(paused ? "Script Editor (paused)" : "Script Editor") + (IsDirty() ? " *" : "") + "###ScriptDebugger";
    m_Focused = false;
    if (!ImGui::Begin(title.c_str(), open)) { ImGui::End(); return; }
    HookApi();
    CheckDisk();
    DrawToolbar(paused);
    DrawBreakpointPopup();
    if (m_DiskChanged) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s changed on disk.", m_File.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Reload it")) Discard();
        ImGui::SameLine();
        if (ImGui::SmallButton("Keep my changes")) m_DiskChanged = false;
    }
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
    DrawAskModal();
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
    ImGui::BeginDisabled(!IsDirty());
    if (ImGui::Button("Save")) Save();
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Ctrl+S");
    ImGui::SameLine();
    ImGui::Checkbox("Reload on save", &ReloadOnSave);
    ImGui::SetItemTooltip("While playing, saving a script reloads the scripts (as F5 does)");
    ImGui::SameLine();
    ImGui::BeginDisabled(m_File.empty());
    if (ImGui::Button("External")) Platform::OpenWithSystem(PathOf(m_File));
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Open the script with the program Windows uses for .lua files");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x, 120.0f));
    const std::string shown = m_File.empty() ? std::string("Open a script...") : m_File + (IsDirty() ? " *" : "");
    if (ImGui::BeginCombo("##file", shown.c_str(), ImGuiComboFlags_HeightLarge)) {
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
            const BreakpointSettings* s = d.Settings(src, line);
            if (s) {
                bool on = s->Enabled;
                if (ImGui::Checkbox("##on", &on)) { BreakpointSettings c = *s; c.Enabled = on; d.SetBreakpointSettings(src, line, c); }
                ImGui::SetItemTooltip("Enabled (off: kept, ignored)");
                ImGui::SameLine();
            }
            if (ImGui::Selectable((src + ":" + std::to_string(line) + "  " + Describe(src, line)).c_str())) OpenFile(src, line);
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem("Edit...")) BeginEditBreakpoint(src, line);
                if (ImGui::MenuItem("Remove")) drop = { src, line };
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        if (drop.second) d.SetBreakpoint(drop.first, drop.second, false);
        ImGui::TreePop();
    }
}


void ScriptDebuggerWindow::DrawSource(DebugBreak* paused) {
    ScriptDebugger& d = ScriptDebugger::Get();
    if (m_File.empty()) {
        ImGui::TextDisabled("Open a script (the list above, or double-click one in Assets).");
        ImGui::TextDisabled("Click left of a line to set a breakpoint: scripts stop there during Play.");
        return;
    }
    // where the paused frame is in this file
    int current = 0;
    if (paused && m_Frame < (int)paused->Frames.size() && paused->Frames[m_Frame].Source == m_File) current = paused->Frames[m_Frame].Line;

    CodeEditor::Gutter gutter;
    gutter.Current = current;
    gutter.HasBreakpoint = [&](int line) { return d.HasBreakpoint(m_File, line); };
    gutter.ToggleBreakpoint = [&](int line) { d.ToggleBreakpoint(m_File, line); };
    gutter.BreakpointKind = [&](int line) {
        const BreakpointSettings* s = d.Settings(m_File, line);
        if (!s) return 0;
        if (!s->Enabled) return 4;
        if (!s->Log.empty()) return 3;
        return (!s->Condition.empty() || s->Mode != HitMode::Off) ? 2 : 1;
    };
    gutter.EditBreakpoint = [&](int line) { BeginEditBreakpoint(m_File, line); };
    m_Focused = m_Editor.Draw("##code", ImVec2(0.0f, 0.0f), gutter, Mono);

    const bool hovered = ImGui::IsItemHovered() || m_Editor.HoverLine() > 0;
    if (m_Focused && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) Save();
    // F9 toggles a breakpoint on the hovered line, else the caret's
    if ((m_Focused || hovered) && ImGui::IsKeyPressed(ImGuiKey_F9, false))
        d.ToggleBreakpoint(m_File, m_Editor.HoverLine() > 0 ? m_Editor.HoverLine() : m_Editor.Caret().Line + 1);
    // while paused, the value of the name under the pointer
    const std::string& name = m_Editor.HoverWord();
    if (paused && paused->Evaluate && !name.empty()) {
        static const char* kKeywords[] = { "local", "function", "end", "if", "then", "else", "elseif", "for", "in", "do",
            "while", "repeat", "until", "return", "and", "or", "not", "nil", "true", "false", "break", "goto" };
        const bool keyword = std::any_of(std::begin(kKeywords), std::end(kKeywords), [&](const char* k) { return name == k; });
        if (!keyword) {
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
    // otherwise what the engine's API says about it (scene.spawn, self.position ...)
    else if (!name.empty() && !m_Editor.CompletionOpen()) {
        const std::string text = m_Api.HoverText(name);
        if (!text.empty()) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40.0f);
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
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

// ---------------------------------------------------------------- breakpoint settings

std::string ScriptDebuggerWindow::Describe(const std::string& source, int line) {
    const BreakpointSettings* s = ScriptDebugger::Get().Settings(source, line);
    if (!s) return std::string();
    std::string t;
    if (!s->Condition.empty()) t += "if " + s->Condition;
    if (s->Mode != HitMode::Off) {
        if (!t.empty()) t += ", ";
        t += (s->Mode == HitMode::Equal ? "hit " : s->Mode == HitMode::AtLeast ? "hit >= " : "every ") + std::to_string(s->HitCount)
           + (s->Mode == HitMode::Every ? "th hit" : "");
    }
    if (!s->Log.empty()) { if (!t.empty()) t += ", "; t += "log \"" + s->Log + "\""; }
    if (!s->Enabled) t += t.empty() ? "(off)" : " (off)";
    const int hits = ScriptDebugger::Get().BreakpointHits(source, line);
    if (hits > 0) t += "  [" + std::to_string(hits) + (hits == 1 ? " hit]" : " hits]");
    return t;
}

void ScriptDebuggerWindow::BeginEditBreakpoint(const std::string& source, int line) {
    ScriptDebugger& d = ScriptDebugger::Get();
    const BreakpointSettings* s = d.Settings(source, line);
    const BreakpointSettings plain;
    if (!s) s = &plain;
    m_BpSource = source;
    m_BpLine = line;
    std::snprintf(m_BpCondition, sizeof m_BpCondition, "%s", s->Condition.c_str());
    std::snprintf(m_BpLog, sizeof m_BpLog, "%s", s->Log.c_str());
    m_BpMode = (int)s->Mode;
    m_BpCount = std::max(1, s->HitCount);
    m_BpEnabled = s->Enabled;
    m_BpOpen = true;
}

void ScriptDebuggerWindow::DrawBreakpointPopup() {
    if (m_BpOpen) { ImGui::OpenPopup("Breakpoint##settings"); m_BpOpen = false; m_BpFocus = true; }
    if (!ImGui::BeginPopup("Breakpoint##settings")) return;
    ScriptDebugger& d = ScriptDebugger::Get();
    const bool exists = d.Settings(m_BpSource, m_BpLine) != nullptr;
    ImGui::Text("Breakpoint at %s:%d", m_BpSource.c_str(), m_BpLine);
    ImGui::TextDisabled("hit %d time(s) this Play", d.BreakpointHits(m_BpSource, m_BpLine));
    ImGui::Separator();
    ImGui::Checkbox("Enabled", &m_BpEnabled);
    ImGui::SetNextItemWidth(380.0f);
    if (m_BpFocus) { ImGui::SetKeyboardFocusHere(); m_BpFocus = false; }
    bool apply = ImGui::InputTextWithHint("Condition", "a Lua expression: self.hp < 10", m_BpCondition, sizeof m_BpCondition, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SetItemTooltip("Breaks only when this is true, worked out in the function's scope (locals, upvalues, self, globals).\n"
                          "An expression that fails breaks, with its error shown.");
    const char* modes[] = { "Every time", "On hit N only", "From hit N on", "Every Nth hit" };
    ImGui::SetNextItemWidth(180.0f);
    ImGui::Combo("##mode", &m_BpMode, modes, 4);
    if (m_BpMode != 0) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110.0f);
        ImGui::InputInt("N", &m_BpCount);
        m_BpCount = std::max(1, m_BpCount);
    }
    ImGui::SetNextItemWidth(380.0f);
    apply |= ImGui::InputTextWithHint("Log message", "a logpoint: hp = {self.hp} (doesn't stop)", m_BpLog, sizeof m_BpLog, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SetItemTooltip("Writes this to the Console instead of stopping: {expr} parts are worked out in the\n"
                          "function's scope ({{ and }} for braces). Empty: it breaks.");
    ImGui::Separator();
    apply |= ImGui::Button(exists ? "Apply" : "Add", ImVec2(90, 0));
    if (apply) {
        BreakpointSettings s;
        s.Condition = m_BpCondition;
        s.Log = m_BpLog;
        s.Mode = (HitMode)m_BpMode;
        s.HitCount = m_BpMode != 0 ? m_BpCount : 0;
        s.Enabled = m_BpEnabled;
        d.SetBreakpointSettings(m_BpSource, m_BpLine, s);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!exists);
    if (ImGui::Button("Remove", ImVec2(90, 0))) { d.SetBreakpoint(m_BpSource, m_BpLine, false); ImGui::CloseCurrentPopup(); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(90, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
