#pragma once
#include <imgui.h>
#include <nlohmann/json.hpp>
#include "AI/BehaviorTree.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

// The Behavior Tree Editor window: Assets/BehaviorTrees/<name>.json (format in Engine/src/AI/BehaviorTree.h) as a
// top-down tree. Each node has an input at its top and, for composites and decorators, an output at its bottom; drag
// from an output onto a node to make it a child (onto empty space: pick a new node). Children run left to right, so
// moving a node sideways reorders it. Right-click a node: Make root / Disconnect / Duplicate / Delete; right-click empty
// space: add a node. Wheel zooms, right or middle drag pans, F frames everything, Edit > Tidy lays the tree out.
// Ctrl+S saves, Ctrl+Z / Ctrl+Y undo and redo, Delete removes the selected node, Ctrl+D duplicates it.
// While playing, the nodes of the watched entity's tree show their state (running yellow, success green, failure red).
class BehaviorTreeEditor {
public:
    explicit BehaviorTreeEditor(std::string assetDir);

    void Draw(bool* open);
    void Open(const std::string& path);        // asks first if there are unsaved changes
    void Reopen(const std::string& path) { Load(path); }
    void New();
    bool IsFocused() const { return m_Focused; }
    bool IsDirty() const;
    bool SaveIfNamed();
    const std::string& Path() const { return m_Path; }
    void SelectNamed(const std::string& name);

    // every change (JSON differs from the last published one): the path and a copy of the tree
    std::function<void(const std::string& path, std::shared_ptr<const Engine::BehaviorTree>)> OnChanged;

    // what an entity running this file is doing (the app sets it each frame; Live = false: nobody)
    struct LiveView {
        bool Live = false;
        std::string Entity;
        std::shared_ptr<const Engine::BehaviorTree> Tree;   // the tree the states belong to
        std::vector<Engine::BTNodeState> States;
        uint32_t Ticks = 0;
        nlohmann::json Blackboard;
    };
    void SetLive(LiveView v) { m_Live = std::move(v); }

private:
    struct Geo { ImVec2 Min, Max, In, Out; };

    bool Load(const std::string& path);
    bool SaveTo(const std::string& path);
    std::vector<std::string> ListFiles() const;
    void Publish();

    Engine::BTNode* Find(int id) { return m_Tree.Find(id); }
    Engine::BTNode& AddNode(Engine::BTKind kind, ImVec2 pos);
    void Remove(int id);
    void Detach(int id);                       // from its parent
    void SortChildren();                       // by x, left to right
    void Tidy();
    Geo Layout(const Engine::BTNode& n) const;
    int NodeAt(ImVec2 screen) const;
    bool OutAt(ImVec2 screen, int& node) const;

    void Commit();
    void Undo();
    void Redo();
    void ResetHistory();

    void DrawMenuBar();
    void DrawCanvas();
    void DrawSide();
    void DrawPopups();
    void FrameAll();
    bool InputString(const char* label, std::string& s, bool multiline = false, float height = 60.0f);
    ImVec2 ToScreen(ImVec2 c) const;
    ImVec2 ToCanvas(ImVec2 s) const;

    std::string m_AssetDir, m_Path, m_SavedText, m_Published, m_Status;
    std::string m_OpenLater;                    // a sub-tree's "Open the tree", done after drawing
    Engine::BehaviorTree m_Tree;
    std::string m_BlackboardText;              // the blackboard as JSON text being edited
    bool m_BlackboardBad = false;
    int m_Selected = 0;
    LiveView m_Live;

    std::vector<std::string> m_History;
    int m_HistoryPos = -1;
    bool m_WantCommit = false;

    ImVec2 m_CanvasMin{ 0, 0 }, m_CanvasSize{ 0, 0 }, m_LastCanvasSize{ 0, 0 }, m_Pan{ 40, 40 };
    float m_Zoom = 1.0f;
    bool m_FrameNext = false, m_Focused = false, m_RightDragged = false;
    int m_DragNode = 0;
    bool m_DragMoved = false;
    int m_LinkNode = 0;                        // dragging a link out of this node's output
    int m_PendingParent = 0;                   // the new node menu: becomes this node's child
    ImVec2 m_PopupPos{ 0, 0 };
    int m_ContextNode = 0;

    bool m_AskSaveAs = false, m_AskUnsaved = false, m_PendingNew = false;
    std::string m_PendingOpen;
    char m_SaveName[128] = "";
};
