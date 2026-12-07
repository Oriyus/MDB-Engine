#pragma once
// The script debugger: breakpoints in Lua scripts, stepping, the call stack, locals / upvalues / tables, and
// expressions evaluated in a paused frame (an assignment to a local changes it).
//
// The ScriptEngine attaches its Lua state on Start and detaches on Stop. While nothing asks for it (no breakpoints,
// no step, no pause, no break on errors) no hook is installed: scripts run at full speed. A line hook checks each
// line against the breakpoints (a per-line-number filter first, then the file). A break calls the handler with a
// DebugBreak and blocks until it returns: the editor runs its own UI frames meanwhile (the game is frozen mid-frame),
// a script's handler (debugger.set_handler, for tests and tools) wins over the app's. No handler = no break.
//
// Scripts are named by their path under the project's Assets folder ("Scripts/player.lua"); engine library files by
// "Engine/Scripts/Lib/x.lua". Coroutines made before a breakpoint was set don't stop in it (a hook is per thread).

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

struct lua_State;

namespace Engine {

    struct DebugFrame {
        std::string Source;        // "Scripts/x.lua"; "" for C functions
        int Line = 0;
        std::string Function;      // "on_update", "?" when unknown
        std::string What;          // "Lua", "main" (a file's top level) or "C"
        int Level = 0;             // lua_getstack level (internal)
    };

    struct DebugVar {
        std::string Name, Type, Value;   // Value: short text ("42", "\"hi\"", "table (3)")
        int Ref = 0;                      // > 0: a table that has Children (valid during this break)
    };

    enum class DebugAction { Continue, StepOver, StepInto, StepOut, Stop };

    // What a breakpoint does when its line runs (all optional: the default just breaks)
    enum class HitMode { Off, Equal, AtLeast, Every };   // break on hit N only / from hit N on / every Nth hit
    struct BreakpointSettings {
        std::string Condition;     // a Lua expression in the function's scope: only a true value counts as a hit
        HitMode Mode = HitMode::Off;
        int HitCount = 0;
        std::string Log;           // a logpoint: writes this to the Console instead of breaking; {expr} parts are
                                   // worked out in the function's scope ("hp = {self.hp}")
        bool Enabled = true;       // off: kept, ignored
        bool operator==(const BreakpointSettings&) const = default;
    };
    struct LogpointLine { std::string Source; int Line = 0; std::string Text; };

    // Valid only while the handler runs. Frames[0] is the innermost Lua function.
    struct DebugBreak {
        std::string Reason;          // "breakpoint", "step", "pause", "break" (debugger.break_here), "error"
        std::string Error;           // the error message for "error"
        std::string Label;           // break_here's argument
        std::vector<DebugFrame> Frames;
        std::function<std::vector<DebugVar>(int frame)> Locals, Upvalues;
        std::function<std::vector<DebugVar>(int ref)> Children;
        // Runs code in the frame's scope: "x * 2" returns its value, a statement ("x = 5") runs (locals and upvalues
        // it assigns change in the paused function). ok false: the error message.
        std::function<std::string(int frame, const std::string& code, bool& ok)> Evaluate;
    };

    class ScriptDebugger {
    public:
        static ScriptDebugger& Get();

        // ScriptEngine: the `debugger` Lua table, the error handler (lua global __mdb_error_handler), the hook
        void Attach(lua_State* L, const std::string& assetDir, const std::string& engineDir);
        void Detach(lua_State* L);             // only if L is the attached state (several engines may exist)
        bool Attached() const { return m_L != nullptr; }

        void SetBreakpoint(const std::string& source, int line, bool on);
        bool HasBreakpoint(const std::string& source, int line) const;
        void ToggleBreakpoint(const std::string& source, int line) { SetBreakpoint(source, line, !HasBreakpoint(source, line)); }
        const std::set<std::pair<std::string, int>>& Breakpoints() const { return m_Breakpoints; }
        // Settings of a breakpoint (made if missing); Settings() = null if there is none
        void SetBreakpointSettings(const std::string& source, int line, const BreakpointSettings& s);
        const BreakpointSettings* Settings(const std::string& source, int line) const;
        int BreakpointHits(const std::string& source, int line) const;   // times its condition held (since Attach)
        // The last logpoint messages (at most 200), oldest first
        const std::vector<LogpointLine>& LogpointLines() const { return m_LogLines; }
        void ClearBreakpoints();

        void SetBreakOnError(bool on) { m_BreakOnError = on; }
        bool BreakOnError() const { return m_BreakOnError; }
        // Off: nothing breaks (breakpoints stay); the editor turns it off for the rest of a Play it is stopping
        void SetEnabled(bool on) { m_Enabled = on; UpdateHook(); }
        bool Enabled() const { return m_Enabled; }

        // The app's handler (the editor). Called on the main thread from inside the running script.
        void SetHandler(std::function<DebugAction(DebugBreak&)> handler) { m_Handler = std::move(handler); }
        void Pause();                          // break at the next line any script runs
        bool Paused() const { return m_InBreak; }
        int Hits() const { return m_Hits; }    // breaks since Attach

        std::string SourceName(const char* chunkName) const;   // "@D:/.../Assets/Scripts/x.lua" -> "Scripts/x.lua"
        std::string FilePath(const std::string& source) const; // the other way: a file to show

        // internal (the Lua hook, the error handler, debugger.break_here)
        void OnLine(lua_State* L, int line);
        void Break(lua_State* L, const std::string& reason, const std::string& error = {}, const std::string& label = {});
        int LuaHandlerRef() const { return m_LuaHandler; }
        void SetLuaHandler(int ref);

    private:
        void UpdateHook();
        bool WantsHook() const;

        lua_State* m_L = nullptr;
        std::string m_AssetDir, m_EngineDir;
        std::set<std::pair<std::string, int>> m_Breakpoints;
        std::vector<int> m_LineCount;          // breakpoints per line number (the hook's quick filter)
        std::map<std::pair<std::string, int>, BreakpointSettings> m_Settings;   // only breakpoints that have some
        std::map<std::pair<std::string, int>, int> m_BreakpointHits;
        std::vector<LogpointLine> m_LogLines;
        bool m_BreakOnError = false;
        bool m_Enabled = true;
        bool m_InBreak = false;
        bool m_PauseAsked = false;
        bool m_HookOn = false;
        DebugAction m_Step = DebugAction::Continue;
        int m_StepDepth = 0;
        int m_Hits = 0;
        int m_LuaHandler = 0;                  // registry ref of debugger.set_handler's function (0 = none)
        std::function<DebugAction(DebugBreak&)> m_Handler;
        mutable std::map<std::string, std::string> m_Names;   // chunk name -> source name
    };
}
