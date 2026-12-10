#pragma once
#include "LuaApi.h"
#include "Scripting/VisualScript.h"

#include <nlohmann/json.hpp>
#include <imgui.h>
#include <functional>
#include <set>
#include <string>
#include <vector>

// The Visual Script Editor (Window > Visual Script, or double-click a .scriptgraph in Assets): game logic as a node
// graph (Scripting/VisualScript.h), like Unreal's Blueprints or Unity's Visual Scripting. A graph goes on an entity like
// a .lua script (Inspector > Script) and is compiled to Lua when Play starts, so it can do what scripts do.
//
// Canvas: events (red) start flows; white triangle pins carry the flow from node to node, round pins carry values.
// Right-click (or Space) adds a node from a searchable list (the whole script API under Script API, as Call nodes);
// dragging from a pin and letting go on empty space adds one already connected. Drag a node to move it, drag on empty
// space to select several, middle / right drag or Alt + drag pans, the wheel zooms, F frames everything. Alt+click or
// right-click on a pin disconnects it. Delete, Ctrl+D (duplicate), Ctrl+Z / Ctrl+Y, Ctrl+S.
// Left panel: the graph's variables, the selected node's settings and input values, the problems (click one to select
// its node) and the Lua it becomes.
class VisualScriptEditor {
public:
    explicit VisualScriptEditor(std::string assetDir, std::string engineDir);

    void Open(const std::string& path);           // asks first if there are unsaved changes
    void Reopen(const std::string& path) { DoOpen(path); }
    void Close() { m_Path.clear(); m_Graph = Engine::VSGraph(); m_Selected.clear(); m_Status.clear(); }
    void New(const std::string& path);            // writes a starter graph there, then opens it
    const std::string& Path() const { return m_Path; }
    void Draw(bool* open);

    bool IsFocused() const { return m_Focused; }
    bool IsDirty() const;
    bool Save();
    void Revert();
    bool Holds(const std::string& path) const { return IsDirty() && path == m_Path; }

    std::function<void(const std::string& path)> OnSaved;   // e.g. reload scripts while playing

    // Test hook (MDB_VSCRIPT_EDITOR_TEST): edits through the editor's own commands, logs PASS / FAIL lines
    void SelfTest(const std::function<void(const std::string&, bool, const std::string&)>& check);

    static nlohmann::json StarterGraph();         // On Create -> Log, On Update

private:
    struct PinRef { int Node = 0; std::string Pin; bool Output = false; Engine::VSType Type = Engine::VSType::Any; };
    ImVec2 ToScreen(const glm::vec2& p) const;
    glm::vec2 ToCanvas(const ImVec2& p) const;
    float NodeWidth(const Engine::VSNode& n) const;
    float NodeHeight(const Engine::VSNode& n) const;
    ImVec2 PinPos(const Engine::VSNode& n, int index, bool output) const;
    bool PinAt(const ImVec2& mouse, PinRef& out) const;
    int NodeAt(const ImVec2& mouse) const;
    bool Linked(int node, const std::string& pin, bool output) const;
    void DrawCanvas();
    void DrawNode(ImDrawList* dl, const Engine::VSNode& n);
    void DrawAddMenu();
    void FrameAll();

    void DrawSidePanel();
    void DrawVariables();
    void DrawNodeProperties();
    void DrawProblems();
    bool ConstantEditor(const char* label, nlohmann::json& value, Engine::VSType type);

    // edits
    int AddNode(const std::string& type, const glm::vec2& pos, const nlohmann::json& data = nlohmann::json::object());
    bool Connect(const PinRef& a, const PinRef& b);
    void Disconnect(int node, const std::string& pin, bool output);
    void DeleteSelected();
    void DuplicateSelected();
    void RenameVariable(const std::string& from, const std::string& to);
    void Changed();                               // after any edit: compile again
    void Commit();
    void Undo();
    void Redo();
    void DoOpen(const std::string& path);

    std::string m_AssetDir, m_EngineDir;
    std::string m_Path;
    Engine::VSGraph m_Graph;
    std::string m_SavedText;
    std::vector<std::string> m_Undo;
    int m_UndoPos = -1;
    Engine::VSCompiled m_Compiled;
    bool m_Focused = false;
    std::string m_Status;
    LuaApi m_Api;

    ImVec2 m_Origin{ 0, 0 }, m_Size{ 0, 0 };
    glm::vec2 m_Pan{ 0.0f };
    float m_Zoom = 1.0f;
    int m_FrameNext = 3;
    std::set<int> m_Selected;
    int m_Dragging = 0;
    bool m_Panning = false, m_BoxSelecting = false;
    ImVec2 m_BoxStart{ 0, 0 };
    bool m_Linking = false;
    PinRef m_LinkFrom;
    bool m_OpenAddMenu = false;
    glm::vec2 m_AddAt{ 0.0f };
    bool m_AddConnect = false;
    char m_Search[64] = {};
    bool m_ShowCode = false;
    float m_SideWidth = 300.0f;

    std::string m_PendingOpen;
    bool m_AskSwitch = false;
};
