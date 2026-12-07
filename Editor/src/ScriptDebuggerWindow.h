#pragma once
#include "CodeEditor.h"
#include "LuaApi.h"
#include "Scripting/ScriptDebugger.h"
#include <functional>
#include <map>
#include <string>
#include <vector>

// The Script Editor window (Window > Script Editor; double-click a .lua file in Assets): edits a script (CodeEditor:
// Lua colours, undo, find, Ctrl+S saves; a file changed on disk reloads, or asks when there are unsaved edits) and is
// the script debugger: a gutter of breakpoints (click, or F9 on the hovered line), Break on errors, and while a script
// is paused (the editor waits inside it, drawing only this, the Console and the last Viewport picture): Continue (F5),
// Step Over (F10), Step Into (F11), Step Out (Shift+F11), Stop Play; the call stack (click a frame to look at it), its
// locals and upvalues (tables open), watches and an Evaluate line (an assignment changes the variable); hovering a
// name shows its value. Breakpoints are the engine's (ScriptDebugger), kept for the editor session.
class ScriptDebuggerWindow {
public:
    std::string AssetDir, EngineDir;           // where scripts are ("<project>/Assets/", "<engine>/EngineAssets/")
    struct ImFont* Mono = nullptr;              // the Console's font for the source (set by the editor)
    std::function<void(const std::string&)> OnSaved;   // a script was saved (the editor reloads scripts while playing)
    bool ReloadOnSave = true;

    void Draw(bool* open, Engine::DebugBreak* paused);
    void OnBreak(Engine::DebugBreak& b);       // a new pause: its innermost frame, its file at its line
    bool HasAction() const { return m_HasAction; }
    Engine::DebugAction TakeAction() { m_HasAction = false; return m_Action; }
    // Shows a script (an unsaved one asks first) at a line (1-based, 0 = where it was)
    void OpenFile(const std::string& source, int line = 0);
    const std::string& File() const { return m_File; }
    bool IsDirty() const { return !m_File.empty() && m_Editor.Dirty(); }
    bool IsFocused() const { return m_Focused; }
    bool Save();                               // writes the file (false + logged on failure)
    void Discard();                            // back to the file as it is on disk
    CodeEditor& Editor() { return m_Editor; }
    LuaApi& Api() { return m_Api; }          // completion data (EngineAssets/Scripts/Types/mdb_api.lua)

private:
    void DrawToolbar(Engine::DebugBreak* paused);
    void DrawSource(Engine::DebugBreak* paused);
    void DrawPausedPanels(Engine::DebugBreak& b);
    void DrawVars(Engine::DebugBreak& b, const std::vector<Engine::DebugVar>& vars, int depth);
    void DrawAskModal();
    void HookApi();                            // loads the API definitions and gives the editor its completion
    // Breakpoint settings (right-click a breakpoint in the gutter or the Breakpoints list): condition, hit count, logpoint
    void BeginEditBreakpoint(const std::string& source, int line);
    void DrawBreakpointPopup();
    static std::string Describe(const std::string& source, int line);   // "if x > 2, hit 3, log ..." ("" = plain)
    void Refresh(Engine::DebugBreak& b);       // locals / upvalues / watches of the chosen frame, again
    void Act(Engine::DebugAction a) { m_Action = a; m_HasAction = true; }
    std::string PathOf(const std::string& source) const;
    void ListScripts();
    void Load(const std::string& source);
    long long DiskStamp() const;               // the file's write time (0 = none)
    void CheckDisk();

    std::string m_File;                        // the source shown ("Scripts/x.lua", "Engine/Scripts/Lib/x.lua")
    CodeEditor m_Editor;
    LuaApi m_Api;
    std::string m_BpSource;
    int m_BpLine = 0, m_BpMode = 0, m_BpCount = 1;
    char m_BpCondition[256] = {}, m_BpLog[256] = {};
    bool m_BpEnabled = true, m_BpOpen = false, m_BpFocus = false;
    bool m_ApiHooked = false;
    long long m_Stamp = 0;
    double m_LastCheck = 0.0;
    bool m_DiskChanged = false;                // changed on disk while there were unsaved edits
    bool m_Focused = false;
    std::string m_AskFile;                     // waiting for an answer about unsaved edits before opening this
    int m_AskLine = 0;
    bool m_Ask = false;
    std::string m_Status;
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
