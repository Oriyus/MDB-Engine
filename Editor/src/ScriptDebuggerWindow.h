#pragma once
#include "Scripting/ScriptDebugger.h"
#include <map>
#include <string>
#include <vector>

// The Script Debugger window (Window > Script Debugger, F9 toggles a breakpoint on the hovered / caret line): a
// script's source with a gutter of breakpoints (click), Break on errors, and while a script is paused (the editor
// waits inside it, drawing only this, the Console and the last Viewport picture): Continue (F5), Step Over (F10),
// Step Into (F11), Step Out (Shift+F11), Stop Play; the call stack (click a frame to look at it), its locals and
// upvalues (tables open), watches and an Evaluate line (an assignment changes the variable). Breakpoints are the
// engine's (ScriptDebugger), kept for the editor session.
class ScriptDebuggerWindow {
public:
    std::string AssetDir, EngineDir;           // where scripts are ("<project>/Assets/", "<engine>/EngineAssets/")
    struct ImFont* Mono = nullptr;              // the Console's font for the source (set by the editor)

    void Draw(bool* open, Engine::DebugBreak* paused);
    void OnBreak(Engine::DebugBreak& b);       // a new pause: its innermost frame, its file at its line
    bool HasAction() const { return m_HasAction; }
    Engine::DebugAction TakeAction() { m_HasAction = false; return m_Action; }
    void OpenFile(const std::string& source, int line = 0);
    const std::string& File() const { return m_File; }

private:
    void DrawToolbar(Engine::DebugBreak* paused);
    void DrawSource(Engine::DebugBreak* paused);
    void DrawPausedPanels(Engine::DebugBreak& b);
    void DrawVars(Engine::DebugBreak& b, const std::vector<Engine::DebugVar>& vars, int depth);
    void Refresh(Engine::DebugBreak& b);       // locals / upvalues / watches of the chosen frame, again
    void Act(Engine::DebugAction a) { m_Action = a; m_HasAction = true; }
    std::string PathOf(const std::string& source) const;
    void ListScripts();

    std::string m_File;                        // the source shown ("Scripts/x.lua")
    std::vector<std::string> m_Lines;
    int m_ScrollTo = 0;                        // a line to bring into view next frame
    int m_HoverLine = 0;
    std::vector<std::string> m_Scripts;
    char m_Filter[64] = {};

    int m_Frame = 0;                           // the stack frame looked at
    std::vector<Engine::DebugVar> m_Locals, m_Upvalues;
    std::map<int, std::vector<Engine::DebugVar>> m_Children;   // by table ref (this pause only)
    std::vector<std::string> m_Watches;
    std::vector<std::pair<bool, std::string>> m_WatchValues;
    char m_WatchInput[128] = {};
    char m_Eval[256] = {};
    std::vector<std::pair<std::string, std::string>> m_EvalLog;   // code, result
    bool m_FocusEval = false;

    bool m_HasAction = false;
    Engine::DebugAction m_Action = Engine::DebugAction::Continue;
};
