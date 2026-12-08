#pragma once
#include "Runtime/Quests.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

// The Quests window: Assets/Data/quests.json (Engine::QuestBook) as a list of quests and a form per quest (title,
// description, giver, rewards, the objectives with their kinds, next quests, Lua run on start / completion / failure),
// its problems, JSON-snapshot undo, Ctrl+S / Ctrl+D / Delete while focused. Every change goes live at once (OnChanged):
// a running game reads the new definitions. While playing it shows each quest's state from the game's log and can
// start / complete / fail / reset one (OnCommand).
class QuestEditor {
public:
    explicit QuestEditor(std::string assetDir);

    void Draw(bool* open);
    bool IsFocused() const { return m_Focused; }
    bool IsDirty() const;
    bool Save();
    void Reload();
    void Select(const std::string& id);
    const Engine::QuestBook& Data() { EnsureLoaded(); return m_Book; }

    std::function<void(std::shared_ptr<const Engine::QuestBook>)> OnChanged;      // every edit, and when loaded
    std::function<void(const std::string& command, const std::string& id)> OnCommand;   // start / complete / fail / reset
    const Engine::QuestLog* Live = nullptr;          // the running game's log (null while editing)
    std::vector<std::string> NpcIds;                 // the database's NPCs (giver and kill pickers, problems)

private:
    void EnsureLoaded();
    void Commit();
    void Undo();
    void Redo();
    void Publish();
    void DrawMenuBar();
    void DrawList();
    void DrawQuest(Engine::QuestDef& q);
    void DrawObjectives(Engine::QuestDef& q);
    void DrawProblems();
    void DrawNextList(std::vector<std::string>& next, const std::string& self, const char* addLabel);
    bool IdField(std::string& id);
    std::string UniqueId(const std::string& base) const;
    void NewQuest();
    void DuplicateQuest(int i);
    void DeleteQuest(int i);

    std::string m_AssetDir;
    Engine::QuestBook m_Book;
    bool m_Loaded = false;
    std::string m_SavedText, m_PublishedText;
    std::vector<std::string> m_History;
    int m_HistoryPos = -1;
    int m_Sel = -1;
    char m_Search[64] = {};
    std::string m_IdEdit;
    const void* m_IdEditOwner = nullptr;
    bool m_Focused = false;
    std::string m_Status;
    std::vector<std::string> m_Problems;
    int m_ProblemsFrame = 0;
};
