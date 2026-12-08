#include "QuestEditor.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>

using namespace Engine;
using json = nlohmann::json;

namespace {
    int ResizeCallback(ImGuiInputTextCallbackData* d) {
        if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* s = static_cast<std::string*>(d->UserData);
            s->resize(d->BufTextLen);
            d->Buf = s->data();
        }
        return 0;
    }

    bool Text(const char* label, std::string& s, float lines = 0.0f) {
        if (lines > 0.0f)
            return ImGui::InputTextMultiline(label, s.data(), s.capacity() + 1, ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * lines),
                                             ImGuiInputTextFlags_CallbackResize, ResizeCallback, &s);
        return ImGui::InputText(label, s.data(), s.capacity() + 1, ImGuiInputTextFlags_CallbackResize, ResizeCallback, &s);
    }

    bool Contains(const std::string& text, const char* search) {
        if (!search[0]) return true;
        std::string a = text, b = search;
        for (auto& c : a) c = (char)std::tolower((unsigned char)c);
        for (auto& c : b) c = (char)std::tolower((unsigned char)c);
        return a.find(b) != std::string::npos;
    }

    std::string Slug(const std::string& name) {
        std::string s;
        for (char c : name) {
            if (std::isalnum((unsigned char)c)) s += (char)std::tolower((unsigned char)c);
            else if ((c == ' ' || c == '_' || c == '-') && !s.empty() && s.back() != '_') s += '_';
        }
        while (!s.empty() && s.back() == '_') s.pop_back();
        return s;
    }

    ImVec4 StatusColor(QuestStatus s) {
        switch (s) {
        case QuestStatus::Active: return ImVec4(0.45f, 0.75f, 1.0f, 1.0f);
        case QuestStatus::Completed: return ImVec4(0.55f, 0.85f, 0.5f, 1.0f);
        case QuestStatus::Failed: return ImVec4(1.0f, 0.45f, 0.4f, 1.0f);
        default: return ImVec4(0.55f, 0.55f, 0.55f, 1.0f);
        }
    }

    const char* kKindHelp[] = {
        "count: scripts add progress (quest.progress(quest, objective [, n]))",
        "event: each events.emit of the named event adds 1",
        "kill: each death of an NPC of this database id adds 1",
        "check: done once the Lua expression is true (tested 4 times a second)" };
}

QuestEditor::QuestEditor(std::string assetDir) : m_AssetDir(std::move(assetDir)) {}

void QuestEditor::EnsureLoaded() {
    if (m_Loaded) return;
    m_Loaded = true;
    const std::string file = m_AssetDir + QuestBook::kPath;
    std::error_code ec;
    m_Book = QuestBook();
    m_SavedText.clear();
    if (std::filesystem::exists(std::filesystem::u8path(file), ec)) {
        std::string error;
        if (auto b = QuestBook::Load(file, &error)) m_Book = *b;
        else m_Status = "Can't read " + std::string(QuestBook::kPath) + ": " + error;
        m_SavedText = m_Book.ToJson().dump();
    }
    m_History.clear();
    m_HistoryPos = -1;
    Commit();
    m_PublishedText.clear();
    Publish();
}

bool QuestEditor::IsDirty() const {
    if (!m_Loaded) return false;
    return m_Book.ToJson().dump() != m_SavedText && !(m_SavedText.empty() && m_HistoryPos <= 0);
}

bool QuestEditor::Save() {
    EnsureLoaded();
    namespace fs = std::filesystem;
    const fs::path file = fs::u8path(m_AssetDir + QuestBook::kPath);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    fs::path temp = file;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << m_Book.Dump();
        if (!out) { m_Status = "Can't write " + std::string(QuestBook::kPath); return false; }
    }
    fs::rename(temp, file, ec);
    if (ec) { fs::remove(temp, ec); m_Status = "Can't replace " + std::string(QuestBook::kPath); return false; }
    m_SavedText = m_Book.ToJson().dump();
    m_Status = "Saved " + std::string(QuestBook::kPath);
    return true;
}

void QuestEditor::Reload() {
    m_Loaded = false;
    EnsureLoaded();
    m_Status = "Reloaded from the file";
}

void QuestEditor::Select(const std::string& id) {
    EnsureLoaded();
    for (int i = 0; i < (int)m_Book.Quests.size(); i++) if (m_Book.Quests[i].Id == id) m_Sel = i;
    m_IdEditOwner = nullptr;
}

void QuestEditor::Commit() {
    const std::string s = m_Book.ToJson().dump();
    if (m_HistoryPos >= 0 && m_History[m_HistoryPos] == s) return;
    m_History.resize(m_HistoryPos + 1);
    m_History.push_back(s);
    if (m_History.size() > 200) m_History.erase(m_History.begin());
    m_HistoryPos = (int)m_History.size() - 1;
}

void QuestEditor::Undo() {
    Commit();
    if (m_HistoryPos <= 0) return;
    QuestBook::FromJson(json::parse(m_History[--m_HistoryPos]), m_Book);
    m_IdEditOwner = nullptr;
}

void QuestEditor::Redo() {
    if (m_HistoryPos + 1 >= (int)m_History.size()) return;
    QuestBook::FromJson(json::parse(m_History[++m_HistoryPos]), m_Book);
    m_IdEditOwner = nullptr;
}

void QuestEditor::Publish() {
    const std::string s = m_Book.ToJson().dump();
    if (s == m_PublishedText) return;
    m_PublishedText = s;
    if (OnChanged) OnChanged(std::make_shared<const QuestBook>(m_Book));
}

std::string QuestEditor::UniqueId(const std::string& base) const {
    const std::string b = base.empty() ? "quest" : base;
    for (int n = 1; ; n++) {
        const std::string id = n == 1 ? b : b + "_" + std::to_string(n);
        if (!m_Book.Quest(id)) return id;
    }
}

void QuestEditor::NewQuest() {
    QuestDef q;
    q.Id = UniqueId("quest");
    q.Title = "New quest";
    QuestObjective o;
    o.Id = "goal";
    o.Text = "Do the thing";
    q.Objectives.push_back(o);
    m_Book.Quests.push_back(q);
    m_Sel = (int)m_Book.Quests.size() - 1;
    m_IdEditOwner = nullptr;
}

void QuestEditor::DuplicateQuest(int i) {
    if (i < 0 || i >= (int)m_Book.Quests.size()) return;
    QuestDef q = m_Book.Quests[i];
    q.Id = UniqueId(q.Id);
    q.Title += " (copy)";
    m_Book.Quests.insert(m_Book.Quests.begin() + i + 1, q);
    m_Sel = i + 1;
    m_IdEditOwner = nullptr;
}

void QuestEditor::DeleteQuest(int i) {
    if (i < 0 || i >= (int)m_Book.Quests.size()) return;
    m_Book.Quests.erase(m_Book.Quests.begin() + i);
    m_Sel = std::min(i, (int)m_Book.Quests.size() - 1);
    m_IdEditOwner = nullptr;
}

bool QuestEditor::IdField(std::string& id) {
    if (m_IdEditOwner != &id) { m_IdEdit = id; m_IdEditOwner = &id; }
    Text("Id", m_IdEdit);
    ImGui::SetItemTooltip("What scripts use (quest.start(\"%s\")) and next quests name. Letters, digits and _.\n"
                          "Renaming updates the next lists of this file; scripts and dialogues keep the old id.", id.c_str());
    if (!ImGui::IsItemDeactivatedAfterEdit()) return false;
    const std::string to = Slug(m_IdEdit);
    if (to.empty() || to == id) { m_IdEdit = id; return false; }
    if (m_Book.Quest(to)) { m_Status = "The id \"" + to + "\" is taken"; m_IdEdit = id; return false; }
    const std::string from = id;
    id = to;
    for (auto& q : m_Book.Quests) {
        for (auto& n : q.Next) if (n == from) n = to;
        for (auto& o : q.Objectives) for (auto& n : o.Next) if (n == from) n = to;
    }
    m_IdEdit = to;
    m_Status = "Renamed " + from + " to " + to;
    return true;
}

void QuestEditor::Draw(bool* open) {
    EnsureLoaded();
    const std::string title = std::string("Quests") + (IsDirty() ? " *" : "") + "###QuestEditor";
    ImGui::SetNextWindowSize(ImVec2(980, 660), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(title.c_str(), open, ImGuiWindowFlags_MenuBar)) { m_Focused = false; ImGui::End(); return; }
    m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    const ImGuiIO& io = ImGui::GetIO();
    if (m_Focused) {
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) Save();
        if (!io.WantTextInput) {
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (io.KeyShift) Redo(); else Undo(); }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) Redo();
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) DuplicateQuest(m_Sel);
            if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) DeleteQuest(m_Sel);
        }
    }
    DrawMenuBar();

    const float footer = ImGui::GetFrameHeightWithSpacing();
    const float listW = std::clamp(ImGui::GetContentRegionAvail().x * 0.28f, 220.0f, 320.0f);
    ImGui::BeginChild("##list", ImVec2(listW, -footer), ImGuiChildFlags_Border);
    DrawList();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##props", ImVec2(0, -footer), ImGuiChildFlags_Border);
    if (m_Sel < 0 && !m_Book.Quests.empty()) m_Sel = 0;
    if (m_Sel >= (int)m_Book.Quests.size()) m_Sel = (int)m_Book.Quests.size() - 1;
    ImGui::PushItemWidth(-160.0f);
    if (m_Sel >= 0) DrawQuest(m_Book.Quests[m_Sel]);
    else ImGui::TextDisabled("No quests yet. + New adds one.");
    ImGui::PopItemWidth();
    ImGui::EndChild();
    DrawProblems();

    if (!ImGui::IsAnyItemActive()) Commit();
    Publish();
    ImGui::End();
}

void QuestEditor::DrawMenuBar() {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("Save", "Ctrl+S")) Save();
        if (ImGui::MenuItem("Reload from file", nullptr, false, IsDirty())) Reload();
        ImGui::SetItemTooltip("Throw away the unsaved changes");
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, m_HistoryPos > 0)) Undo();
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, m_HistoryPos + 1 < (int)m_History.size())) Redo();
        ImGui::Separator();
        if (ImGui::MenuItem("New quest")) NewQuest();
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, m_Sel >= 0)) DuplicateQuest(m_Sel);
        if (ImGui::MenuItem("Delete", "Delete", false, m_Sel >= 0)) DeleteQuest(m_Sel);
        ImGui::EndMenu();
    }
    if (!m_Status.empty()) { ImGui::Separator(); ImGui::TextDisabled("%s", m_Status.c_str()); }
    ImGui::EndMenuBar();
}

void QuestEditor::DrawList() {
    if (ImGui::Button("+ New")) NewQuest();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##search", "Search", m_Search, sizeof(m_Search));
    ImGui::Separator();
    for (int i = 0; i < (int)m_Book.Quests.size(); i++) {
        const QuestDef& q = m_Book.Quests[i];
        if (!Contains(q.Id + " " + q.Title, m_Search)) continue;
        ImGui::PushID(i);
        if (Live) {
            const QuestStatus s = Live->Status(q.Id);
            ImGui::TextColored(StatusColor(s), "%s", s == QuestStatus::Active ? "o" : s == QuestStatus::Completed ? "v" : s == QuestStatus::Failed ? "x" : "-");
            ImGui::SetItemTooltip("%s", QuestStatusName(s));
            ImGui::SameLine();
        }
        const std::string label = (q.Title.empty() ? q.Id : q.Title) + (q.Category == "main" ? "  [main]" : "");
        if (ImGui::Selectable(label.c_str(), m_Sel == i)) { m_Sel = i; m_IdEditOwner = nullptr; }
        ImGui::SetItemTooltip("%s", q.Id.c_str());
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem("Duplicate")) DuplicateQuest(i);
            if (ImGui::MenuItem("Delete")) DeleteQuest(i);
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
}

void QuestEditor::DrawQuest(QuestDef& q) {
    if (Live) {
        const QuestStatus s = Live->Status(q.Id);
        ImGui::TextColored(StatusColor(s), "In the game: %s", QuestStatusName(s));
        for (const char* cmd : { "start", "complete", "fail", "reset" }) {
            ImGui::SameLine();
            std::string label = std::string(1, (char)std::toupper(cmd[0])) + (cmd + 1);
            if (ImGui::SmallButton(label.c_str()) && OnCommand) OnCommand(cmd, q.Id);
        }
        if (const float left = Live->TimeLeft(q); left >= 0.0f) ImGui::Text("Time left: %.1f s", left);
        if (const QuestState* st = Live->State(q.Id); st && s == QuestStatus::Failed && !st->Reason.empty())
            ImGui::TextDisabled("Failed: %s", st->Reason == "time" ? "ran out of time" : st->Reason == "objective" ? "an objective was missed" : st->Reason.c_str());
        ImGui::Separator();
    }
    IdField(q.Id);
    Text("Title", q.Title);
    ImGui::SetItemTooltip("Markup and {@key} string table keys work");
    if (ImGui::BeginCombo("Category", q.Category.c_str())) {
        for (const char* c : { "main", "side" }) if (ImGui::Selectable(c, q.Category == c)) q.Category = c;
        ImGui::EndCombo();
    }
    if (ImGui::BeginCombo("Giver", q.Giver.empty() ? "(none)" : q.Giver.c_str())) {
        if (ImGui::Selectable("(none)", q.Giver.empty())) q.Giver.clear();
        for (const auto& id : NpcIds) if (ImGui::Selectable(id.c_str(), q.Giver == id)) q.Giver = id;
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("The NPC who gives it (the journal names them)");
    Text("Description", q.Description, 4.0f);
    Text("Rewards", q.Rewards);
    ImGui::SetItemTooltip("Shown in the journal; give them in On complete");
    ImGui::Checkbox("Completes by itself", &q.AutoComplete);
    ImGui::SetItemTooltip("Done when every required objective is; off = only quest.complete finishes it");
    if (ImGui::InputFloat("Time limit", &q.TimeLimit, 10.0f, 60.0f, "%.0f s")) q.TimeLimit = std::max(0.0f, q.TimeLimit);
    ImGui::SetItemTooltip("Seconds of play from the start; 0 = no limit");
    if (q.TimeLimit > 0.0f) {
        int timeout = q.TimeoutCompletes ? 1 : 0;
        if (ImGui::Combo("When time runs out", &timeout, "the quest fails\0the quest completes\0")) q.TimeoutCompletes = timeout == 1;
        ImGui::SetItemTooltip("Completes = a 'hold out until...' quest");
    }

    ImGui::SeparatorText("Objectives");
    DrawObjectives(q);

    ImGui::SeparatorText("Next quests");
    ImGui::TextDisabled("Started when this one completes");
    DrawNextList(q.Next, q.Id, "Add next");

    ImGui::SeparatorText("Lua");
    ImGui::TextDisabled("Statements run in the scripts' globals (game, shared, quest, ...)");
    Text("On start", q.OnStart, 2.5f);
    Text("On complete", q.OnComplete, 2.5f);
    Text("On fail", q.OnFail, 2.5f);
}

void QuestEditor::DrawObjectives(QuestDef& q) {
    int remove = -1, up = -1;
    for (int i = 0; i < (int)q.Objectives.size(); i++) {
        QuestObjective& o = q.Objectives[i];
        ImGui::PushID(i);
        std::string head = (o.Text.empty() ? o.Id : o.Text);
        if (Live && Live->Status(q.Id) != QuestStatus::Inactive) {
            const int c = Live->Count(q.Id, o.Id);
            if (Live->ObjectiveDone(q.Id, o.Id)) head += "   [done]";
            else if (Live->ObjectiveMissed(q.Id, o.Id)) head += "   [missed]";
            else if (Live->ObjectiveClosed(q, o.Id)) head += "   [other branch taken]";
            else head += "   [" + std::to_string(c) + " / " + std::to_string(o.Target) + "]";
            if (const float left = Live->TimeLeft(q, o.Id); left >= 0.0f) {
                char buf[32];
                snprintf(buf, sizeof(buf), "  %.1f s left", left);
                head += buf;
            }
        }
        else if (!o.Group.empty()) head += "   (or: " + o.Group + ")";
        head += "###obj";
        const bool openNode = ImGui::TreeNodeEx(head.c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem("Move up", nullptr, false, i > 0)) up = i;
            if (ImGui::MenuItem("Move down", nullptr, false, i + 1 < (int)q.Objectives.size())) up = i + 1;
            if (ImGui::MenuItem("Delete")) remove = i;
            ImGui::EndPopup();
        }
        if (openNode) {
            Text("Id##o", o.Id);
            Text("Text", o.Text);
            ImGui::SetItemTooltip("{count} and {target} are filled in; markup and {@key} work");
            int kind = (int)o.Kind;
            if (ImGui::Combo("Kind", &kind, "count\0event\0kill\0check\0")) o.Kind = (ObjectiveKind)kind;
            ImGui::SetItemTooltip("%s", kKindHelp[(int)o.Kind]);
            if (o.Kind != ObjectiveKind::Check) {
                if (ImGui::InputInt("Target", &o.Target)) o.Target = std::max(1, o.Target);
            }
            if (o.Kind == ObjectiveKind::Event) Text("Event", o.Event);
            if (o.Kind == ObjectiveKind::Kill) {
                if (ImGui::BeginCombo("NPC", o.Npc.empty() ? "(choose)" : o.Npc.c_str())) {
                    for (const auto& id : NpcIds) if (ImGui::Selectable(id.c_str(), o.Npc == id)) o.Npc = id;
                    ImGui::EndCombo();
                }
            }
            if (o.Kind == ObjectiveKind::Check) {
                Text("Condition", o.Check);
                ImGui::SetItemTooltip("A Lua expression, e.g. (game.gold or 0) >= 50");
            }
            Text("Marker", o.Marker);
            ImGui::SetItemTooltip("Where the quest marker points while this objective is open: an entity's name in the level,\nor x, y, z. Empty: a kill objective marks the living NPCs to kill; others show none.");
            ImGui::Checkbox("Optional", &o.Optional);
            ImGui::SameLine();
            ImGui::Checkbox("Hidden until progress", &o.Hidden);
            if (ImGui::InputFloat("Time limit##o", &o.TimeLimit, 10.0f, 60.0f, "%.0f s")) o.TimeLimit = std::max(0.0f, o.TimeLimit);
            ImGui::SetItemTooltip("Seconds from the quest's start to do it; then it is missed (a required one fails the quest). 0 = no limit");
            Text("Group", o.Group);
            ImGui::SetItemTooltip("Objectives with the same group are alternatives: doing one closes the others,\nand the group counts as done");
            if (!o.Group.empty() || !o.Next.empty()) {
                ImGui::TextDisabled("Started when the quest completes with this objective done:");
                DrawNextList(o.Next, q.Id, "Add branch quest");
            }
            else if (ImGui::SmallButton("+ Quest for this branch")) ImGui::OpenPopup("branchnext");
            if (ImGui::BeginPopup("branchnext")) {
                for (const auto& other : m_Book.Quests)
                    if (other.Id != q.Id && ImGui::Selectable(other.Id.c_str())) o.Next.push_back(other.Id);
                ImGui::EndPopup();
            }
            if (ImGui::SmallButton("Delete objective")) remove = i;
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (remove >= 0) q.Objectives.erase(q.Objectives.begin() + remove);
    else if (up > 0) std::swap(q.Objectives[up], q.Objectives[up - 1]);
    if (ImGui::Button("+ Objective")) {
        QuestObjective o;
        for (int n = 1; ; n++) {
            o.Id = "goal" + (n == 1 ? std::string() : std::to_string(n));
            if (!q.Objective(o.Id)) break;
        }
        o.Text = "New objective";
        q.Objectives.push_back(o);
    }
}

void QuestEditor::DrawNextList(std::vector<std::string>& next, const std::string& self, const char* addLabel) {
    for (size_t i = 0; i < next.size(); i++) {
        ImGui::PushID((int)i + 1000);
        ImGui::BulletText("%s%s", next[i].c_str(), m_Book.Quest(next[i]) ? "" : "  (missing)");
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) { next.erase(next.begin() + (long)i); ImGui::PopID(); break; }
        ImGui::PopID();
    }
    if (ImGui::BeginCombo(addLabel, "(choose)")) {
        for (const auto& other : m_Book.Quests)
            if (other.Id != self && std::find(next.begin(), next.end(), other.Id) == next.end() && ImGui::Selectable(other.Id.c_str()))
                next.push_back(other.Id);
        ImGui::EndCombo();
    }
}

void QuestEditor::DrawProblems() {
    if (--m_ProblemsFrame <= 0) {
        m_ProblemsFrame = 20;
        m_Problems = m_Book.Issues(NpcIds.empty() ? nullptr : &NpcIds);
    }
    if (m_Problems.empty()) { ImGui::TextDisabled("No problems"); return; }
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%d problem(s): %s", (int)m_Problems.size(), m_Problems[0].c_str());
    if (m_Problems.size() > 1 && ImGui::IsItemHovered()) {
        std::string all;
        for (const auto& p : m_Problems) all += p + "\n";
        ImGui::SetTooltip("%s", all.c_str());
    }
}
