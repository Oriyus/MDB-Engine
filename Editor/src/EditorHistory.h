#pragma once
#include "Scene/Scene.h"
#include "Scene/SceneSerializer.h"   // ResourceRegistry

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

// Undo / redo for the editor, as a list of whole-scene states.
//
// The editor doesn't record each kind of edit. When an interaction ends (mouse released, a
// field loses focus, a key pressed) it calls Track(): if the scene now differs from the current
// state, that becomes a new state, i.e. one undo step. A gizmo drag, a slider drag or typing a name
// is therefore one step, and anything the editor can do to the scene is undoable.
//
// A scene is compared through a text key (every entity's name, transform, prefab link and
// components as JSON), so a state is only recorded when something really changed.
class EditorHistory {
public:
    explicit EditorHistory(size_t limit = 100) : m_Limit(limit) {}

    struct State {
        Engine::SceneSnapshot Snapshot;
        int Selected = -1;          // index of the selected entity in Snapshot (-1: none)
        std::string Key;            // the scene as text, for comparing
        std::string Label;          // what produced this state ("Move Coin", "Delete Lava", ...)
        // WriteFile's text of every entity (id, EntityState), made once per state
        mutable std::shared_ptr<const std::vector<std::pair<uint64_t, std::string>>> Texts;
        mutable uint64_t SelectedId = 0;
        std::string Settings;       // the scene settings as text (SettingsKey), "" = not tracked
    };

    // Scene settings are part of each state when these are set: SettingsKey gives them as text (the scene file's
    // settings block without the editor camera), ApplySettings puts a state's back (Undo / Redo)
    std::function<std::string()> SettingsKey;
    std::function<void(const std::string&)> ApplySettings;

    // Forget everything; `scene` becomes the only state. Counts as saved.
    void Reset(Engine::Scene& scene, entt::entity selected, const Engine::ResourceRegistry& res);

    // Record a new state if the scene changed since the current one. Returns true if it did.
    // `label` names the step (otherwise it is worked out from what changed).
    bool Track(Engine::Scene& scene, entt::entity selected, const Engine::ResourceRegistry& res,
        const std::string& label = "");

    bool CanUndo() const { return m_Index > 0; }
    bool CanRedo() const { return m_Index + 1 < m_States.size(); }
    const std::string& UndoLabel() const;   // the step Undo would take back
    const std::string& RedoLabel() const;

    // Move to the previous / next state and put it in the scene. Returns the entity to select.
    entt::entity Undo(Engine::Scene& scene, const Engine::ResourceRegistry* res = nullptr);
    entt::entity Redo(Engine::Scene& scene, const Engine::ResourceRegistry* res = nullptr);

    void MarkSaved() { m_Saved = (long)m_Index; }
    bool IsDirty() const { return m_Saved != (long)m_Index; }
    size_t Size() const { return m_States.size(); }

    // Assets were renamed or moved: every state follows. patch changes one entity of a snapshot (its paths),
    // rewriteKey a state's text the same way, so the scene (patched by the caller too) still matches its state.
    void RewritePaths(const std::function<void(Engine::EntitySnapshot&)>& patch,
        const std::function<std::string(const std::string&)>& rewriteKey);

    // Undo across restarts. WriteFile stores every state (the first whole, each next one as the entities that changed
    // and the ids removed, as LevelState's EntityState JSON) with the scene file's hash at the time; ReadFile rebuilds them
    // if `fileHash` still matches (the scene as loaded = the saved state; the steps after it are redo) and returns false
    // otherwise (why says it). Format: { version, scene, fileHash, index, saved, states: [{ label, selected (id),
    // entities: [...], removed: [...] }] } (index / saved < 0: the file was never saved from this history).
    bool WriteFile(const std::string& path, const std::string& sceneName, const std::string& fileHash,
        const Engine::ResourceRegistry& res, std::string* why = nullptr) const;
    bool ReadFile(const std::string& path, const std::string& fileHash, Engine::Scene& scene, entt::entity selected,
        const Engine::ResourceRegistry& res, std::string* why = nullptr);
    long SavedIndex() const { return m_Saved; }
    size_t Index() const { return m_Index; }

    // The scene as text (exposed for tests)
    static std::string MakeKey(Engine::Scene& scene, const Engine::ResourceRegistry& res);

private:
    void PutSettings(size_t from, size_t to);       // Undo / Redo: state `to`'s settings, if they differ from `from`'s
    std::vector<State> m_States;
    size_t m_Index = 0;              // the state the scene is in
    long   m_Saved = 0;              // index of the saved state, -1 if it was dropped from the list
    size_t m_Limit;
};
