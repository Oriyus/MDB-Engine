#include "Scripting/ScriptDebugger.h"
#include "Core/Mounts.h"
#include "Core/Log.h"

extern "C" {
#include <lua.h>
#include <lauxlib.h>
}

#include <algorithm>
#include <cstring>
#include <filesystem>

// Lua is built as C: an error is a longjmp. Functions Lua calls (the hook, the library) raise errors only where no
// C++ object with a destructor is alive, and everything that may run Lua code goes through lua_pcall.

namespace Engine {

    namespace {
        void HookFn(lua_State* L, lua_Debug* ar) {
            if (ar->event == LUA_HOOKLINE) ScriptDebugger::Get().OnLine(L, ar->currentline);
        }

        int Depth(lua_State* L) {
            lua_Debug ar;
            int n = 0;
            while (lua_getstack(L, n, &ar)) n++;
            return n;
        }

        // The first level that runs a Lua function (0 inside the hook; deeper from C functions and handlers)
        int TopLuaLevel(lua_State* L) {
            lua_Debug ar;
            for (int n = 0; lua_getstack(L, n, &ar); n++) {
                lua_getinfo(L, "S", &ar);
                if (std::strcmp(ar.what, "C") != 0) return n;
            }
            return 0;
        }

        int SafeToString(lua_State* L) {          // luaL_tolstring under a pcall (__tostring may fail)
            luaL_tolstring(L, 1, nullptr);
            return 1;
        }

        std::string Clip(std::string s, size_t n = 200) {
            if (s.size() > n) { s.resize(n); s += "..."; }
            for (char& c : s) if (c == '\n' || c == '\r') c = ' ';
            return s;
        }

        // A value (at index i) as text; tables get a registry reference so they can be opened
        DebugVar Describe(lua_State* L, int i, std::vector<int>& refs) {
            i = lua_absindex(L, i);
            DebugVar v;
            const int t = lua_type(L, i);
            v.Type = lua_typename(L, t);
            switch (t) {
            case LUA_TNIL: v.Value = "nil"; break;
            case LUA_TBOOLEAN: v.Value = lua_toboolean(L, i) ? "true" : "false"; break;
            case LUA_TNUMBER:
                if (lua_isinteger(L, i)) v.Value = std::to_string((long long)lua_tointeger(L, i));
                else { char b[64]; std::snprintf(b, sizeof b, "%.14g", (double)lua_tonumber(L, i)); v.Value = b; }
                break;
            case LUA_TSTRING: {
                size_t n = 0;
                const char* s = lua_tolstring(L, i, &n);
                v.Value = "\"" + Clip(std::string(s, n)) + "\"";
                break;
            }
            case LUA_TTABLE: {
                int count = 0;
                lua_pushnil(L);
                while (lua_next(L, i) && count < 100000) { lua_pop(L, 1); count++; }
                v.Value = "table (" + std::to_string(count) + ")";
                if (count > 0) {
                    lua_pushvalue(L, i);
                    v.Ref = luaL_ref(L, LUA_REGISTRYINDEX);
                    refs.push_back(v.Ref);
                }
                break;
            }
            case LUA_TFUNCTION: {
                lua_Debug ar;
                lua_pushvalue(L, i);
                lua_getinfo(L, ">S", &ar);
                v.Value = std::strcmp(ar.what, "C") == 0 ? "function (C)"
                    : "function (" + ScriptDebugger::Get().SourceName(ar.source) + ":" + std::to_string(ar.linedefined) + ")";
                break;
            }
            default: {                                  // userdata (vec3, entities...), threads: their tostring
                lua_pushcfunction(L, SafeToString);
                lua_pushvalue(L, i);
                if (lua_pcall(L, 1, 1, 0) == LUA_OK && lua_isstring(L, -1)) v.Value = Clip(lua_tostring(L, -1));
                else v.Value = v.Type;
                lua_pop(L, 1);
                break;
            }
            }
            return v;
        }

        // A function called from C (on_update from the engine) has no name in the debug info: the key it is kept
        // under in its _ENV (a script's functions are its environment's fields), else ""
        std::string NameInEnv(lua_State* L, lua_Debug* ar) {
            std::string name;
            lua_getinfo(L, "f", ar);                       // the function
            const int fn = lua_gettop(L);
            for (int i = 1;; i++) {
                const char* up = lua_getupvalue(L, fn, i);
                if (!up) break;
                if (std::strcmp(up, "_ENV") == 0 && lua_istable(L, -1)) {
                    const int env = lua_gettop(L);
                    lua_pushnil(L);
                    while (lua_next(L, env)) {
                        if (lua_rawequal(L, -1, fn) && lua_type(L, -2) == LUA_TSTRING) { name = lua_tostring(L, -2); lua_pop(L, 2); break; }
                        lua_pop(L, 1);
                    }
                }
                lua_pop(L, 1);
                if (!name.empty() || std::strcmp(up, "_ENV") == 0) break;
            }
            lua_settop(L, fn - 1);
            return name;
        }

        // Locals of a frame: (name, index), temporaries "(...)" left out; a name used twice keeps the later one
        std::vector<std::pair<std::string, int>> LocalNames(lua_State* L, lua_Debug* ar) {
            std::vector<std::pair<std::string, int>> out;
            for (int n = 1;; n++) {
                const char* name = lua_getlocal(L, ar, n);
                if (!name) break;
                lua_pop(L, 1);
                if (name[0] == '(') continue;
                auto it = std::find_if(out.begin(), out.end(), [&](const auto& p) { return p.first == name; });
                if (it != out.end()) out.erase(it);
                out.push_back({ name, n });
            }
            return out;
        }


        // Pushes a read-only scope of a frame: its upvalues then locals, other names read from the function's _ENV
        // (conditions and logpoint messages; nothing written back)
        void PushScope(lua_State* L, lua_Debug* ar) {
            lua_getinfo(L, "f", ar);
            const int fn = lua_gettop(L);
            lua_newtable(L);
            const int scope = fn + 1;
            int envUp = 0;
            for (int i = 1;; i++) {
                const char* name = lua_getupvalue(L, fn, i);
                if (!name) break;
                if (std::strcmp(name, "_ENV") == 0) { envUp = i; lua_pop(L, 1); continue; }
                if (name[0]) lua_setfield(L, scope, name);
                else lua_pop(L, 1);
            }
            for (const auto& [name, n] : LocalNames(L, ar)) { lua_getlocal(L, ar, n); lua_setfield(L, scope, name.c_str()); }
            lua_newtable(L);
            if (envUp) lua_getupvalue(L, fn, envUp); else lua_pushglobaltable(L);
            lua_setfield(L, -2, "__index");
            lua_setmetatable(L, scope);
            lua_remove(L, fn);
        }

        // "return <expr>" with _ENV = the scope at `scope`: true + its value pushed, or false + the error
        bool EvalExpr(lua_State* L, int scope, const std::string& expr, std::string& err) {
            const std::string chunk = "return " + expr;
            if (luaL_loadbuffer(L, chunk.data(), chunk.size(), "=breakpoint") != LUA_OK || (lua_pushvalue(L, scope), lua_setupvalue(L, -2, 1), lua_pcall(L, 0, 1, 0) != LUA_OK)) {
                err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "error";
                lua_pop(L, 1);
                return false;
            }
            return true;
        }

        // The value on top as text (removed): strings as they are, others through tostring
        std::string PopText(lua_State* L) {
            std::string s;
            if (lua_type(L, -1) == LUA_TSTRING) s = lua_tostring(L, -1);
            else {
                lua_pushcfunction(L, SafeToString);
                lua_pushvalue(L, -2);
                if (lua_pcall(L, 1, 1, 0) == LUA_OK && lua_tostring(L, -1)) s = lua_tostring(L, -1);
                else s = "?";
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
            return s;
        }

        // A logpoint message: {expr} parts worked out in the frame's scope ({{ and }} are braces)
        std::string Interpolate(lua_State* L, lua_Debug* ar, const std::string& msg) {
            const int top = lua_gettop(L);
            PushScope(L, ar);
            const int scope = top + 1;
            std::string out;
            for (size_t i = 0; i < msg.size(); i++) {
                const char c = msg[i];
                if ((c == '{' || c == '}') && i + 1 < msg.size() && msg[i + 1] == c) { out += c; i++; continue; }
                if (c != '{') { out += c; continue; }
                int depth = 1;
                size_t j = i + 1;
                for (; j < msg.size(); j++) { if (msg[j] == '{') depth++; else if (msg[j] == '}' && --depth == 0) break; }
                if (j >= msg.size()) { out += msg.substr(i); break; }
                std::string err;
                if (EvalExpr(L, scope, msg.substr(i + 1, j - i - 1), err)) out += PopText(L);
                else out += "{error: " + err + "}";
                i = j;
            }
            lua_settop(L, top);
            return out;
        }
        // ---- the `debugger` Lua table
        ScriptDebugger& D() { return ScriptDebugger::Get(); }

        const char* ModeName(HitMode m) { return m == HitMode::Equal ? "==" : m == HitMode::AtLeast ? ">=" : m == HitMode::Every ? "%" : ""; }

        // Fields of a breakpoint into the table on top
        void PushSettingsFields(lua_State* L, const std::string& src, int line) {
            const BreakpointSettings* s = D().Settings(src, line);
            lua_pushlstring(L, src.data(), src.size()); lua_setfield(L, -2, "source");
            lua_pushinteger(L, line); lua_setfield(L, -2, "line");
            if (!s) return;
            if (!s->Condition.empty()) { lua_pushstring(L, s->Condition.c_str()); lua_setfield(L, -2, "condition"); }
            if (s->Mode != HitMode::Off) {
                lua_pushinteger(L, s->HitCount); lua_setfield(L, -2, "hit_count");
                lua_pushstring(L, ModeName(s->Mode)); lua_setfield(L, -2, "hit_mode");
            }
            if (!s->Log.empty()) { lua_pushstring(L, s->Log.c_str()); lua_setfield(L, -2, "log"); }
            lua_pushboolean(L, s->Enabled); lua_setfield(L, -2, "enabled");
            lua_pushinteger(L, D().BreakpointHits(src, line)); lua_setfield(L, -2, "hits");
        }

        // set_breakpoint(source, line [, on | { condition, hit_count, hit_mode = "==" | ">=" | "%", log, enabled }])
        int L_SetBreakpoint(lua_State* L) {
            const char* src = luaL_checkstring(L, 1);
            const lua_Integer line = luaL_checkinteger(L, 2);
            if (line < 1) return luaL_error(L, "debugger.set_breakpoint: line %d", (int)line);
            if (!lua_istable(L, 3)) {
                const bool on = lua_isnone(L, 3) || lua_toboolean(L, 3);
                D().SetBreakpoint(src, (int)line, on);
                return 0;
            }
            // read and check everything before any C++ object exists (a Lua error is a longjmp)
            static const char* keys[] = { "condition", "hit_count", "hit_mode", "log", "enabled" };
            lua_pushnil(L);
            while (lua_next(L, 3)) {
                lua_pop(L, 1);
                const char* k = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : nullptr;
                if (!k || std::none_of(std::begin(keys), std::end(keys), [&](const char* x) { return std::strcmp(x, k) == 0; }))
                    return luaL_error(L, "debugger.set_breakpoint: unknown option '%s' (condition, hit_count, hit_mode, log, enabled)", k ? k : "?");
            }
            lua_getfield(L, 3, "condition");
            lua_getfield(L, 3, "hit_count");
            lua_getfield(L, 3, "hit_mode");
            lua_getfield(L, 3, "log");
            lua_getfield(L, 3, "enabled");
            const char* cond = luaL_optstring(L, -5, "");
            const lua_Integer count = luaL_optinteger(L, -4, 0);
            const char* mode = luaL_optstring(L, -3, "");
            const char* log = luaL_optstring(L, -2, "");
            const bool enabled = lua_isnil(L, -1) || lua_toboolean(L, -1);
            HitMode m = HitMode::Off;
            if (std::strcmp(mode, "==") == 0) m = HitMode::Equal;
            else if (std::strcmp(mode, ">=") == 0) m = HitMode::AtLeast;
            else if (std::strcmp(mode, "%") == 0) m = HitMode::Every;
            else if (mode[0]) return luaL_error(L, "debugger.set_breakpoint: hit_mode '%s' (\"==\", \">=\" or \"%%\")", mode);
            if (m == HitMode::Off && count > 0) m = HitMode::Equal;   // a count alone: break on that hit
            if (m != HitMode::Off && count < 1) return luaL_error(L, "debugger.set_breakpoint: hit_count must be 1 or more");
            {
                BreakpointSettings s;
                s.Condition = cond;
                s.Mode = m;
                s.HitCount = (int)count;
                s.Log = log;
                s.Enabled = enabled;
                D().SetBreakpointSettings(src, (int)line, s);
            }
            return 0;
        }
        // breakpoint(source, line) -> { source, line, condition, hit_count, hit_mode, log, enabled, hits } or nil
        int L_Breakpoint(lua_State* L) {
            const char* src = luaL_checkstring(L, 1);
            const lua_Integer line = luaL_checkinteger(L, 2);
            if (!D().Settings(src, (int)line)) { lua_pushnil(L); return 1; }
            lua_createtable(L, 0, 8);
            PushSettingsFields(L, src, (int)line);
            return 1;
        }
        // logpoints() -> { { source, line, text }... } the last messages, oldest first
        int L_Logpoints(lua_State* L) {
            const auto& lines = D().LogpointLines();
            lua_createtable(L, (int)lines.size(), 0);
            for (size_t i = 0; i < lines.size(); i++) {
                lua_createtable(L, 0, 3);
                lua_pushstring(L, lines[i].Source.c_str()); lua_setfield(L, -2, "source");
                lua_pushinteger(L, lines[i].Line); lua_setfield(L, -2, "line");
                lua_pushstring(L, lines[i].Text.c_str()); lua_setfield(L, -2, "text");
                lua_rawseti(L, -2, (lua_Integer)i + 1);
            }
            return 1;
        }
        int L_HasBreakpoint(lua_State* L) {
            const char* src = luaL_checkstring(L, 1);
            const lua_Integer line = luaL_checkinteger(L, 2);
            lua_pushboolean(L, D().HasBreakpoint(src, (int)line));
            return 1;
        }
        int L_Breakpoints(lua_State* L) {
            lua_createtable(L, (int)D().Breakpoints().size(), 0);
            int i = 1;
            for (const auto& [src, line] : D().Breakpoints()) {
                lua_createtable(L, 0, 8);
                PushSettingsFields(L, src, line);
                lua_rawseti(L, -2, i++);
            }
            return 1;
        }
        int L_ClearBreakpoints(lua_State*) { D().ClearBreakpoints(); return 0; }
        int L_BreakOnError(lua_State* L) {
            if (!lua_isnone(L, 1)) D().SetBreakOnError(lua_toboolean(L, 1));
            lua_pushboolean(L, D().BreakOnError());
            return 1;
        }
        int L_Pause(lua_State*) { D().Pause(); return 0; }
        int L_Hits(lua_State* L) { lua_pushinteger(L, D().Hits()); return 1; }
        int L_SetHandler(lua_State* L) {
            if (!lua_isnoneornil(L, 1)) luaL_checktype(L, 1, LUA_TFUNCTION);
            int ref = 0;
            if (!lua_isnoneornil(L, 1)) { lua_pushvalue(L, 1); ref = luaL_ref(L, LUA_REGISTRYINDEX); }
            D().SetLuaHandler(ref);
            return 0;
        }
        int L_BreakHere(lua_State* L) {
            size_t n = 0;
            const char* label = luaL_optlstring(L, 1, "", &n);
            D().Break(L, "break", {}, std::string(label, n));
            return 0;
        }
        int L_Source(lua_State* L) {          // the name the debugger uses for the calling script (or a level's)
            lua_Debug ar;
            const int level = (int)luaL_optinteger(L, 1, 1);
            if (!lua_getstack(L, level, &ar)) return 0;
            lua_getinfo(L, "S", &ar);
            const std::string s = D().SourceName(ar.source);
            lua_pushlstring(L, s.data(), s.size());
            return 1;
        }

        // The error handler sol's protected calls use (set as the default handler by ScriptEngine): breaks with the
        // stack still there, then hands the message on unchanged
        int L_ErrorHandler(lua_State* L) {
            if (D().BreakOnError() && D().Enabled()) {
                std::string msg;
                if (lua_type(L, 1) == LUA_TSTRING) msg = lua_tostring(L, 1);
                else msg = "(error object)";
                D().Break(L, "error", msg);
            }
            lua_settop(L, 1);
            return 1;
        }

        void PushVars(lua_State* L, const std::vector<DebugVar>& vars) {
            lua_createtable(L, (int)vars.size(), 0);
            for (size_t i = 0; i < vars.size(); i++) {
                lua_createtable(L, 0, 4);
                lua_pushstring(L, vars[i].Name.c_str()); lua_setfield(L, -2, "name");
                lua_pushstring(L, vars[i].Type.c_str()); lua_setfield(L, -2, "type");
                lua_pushstring(L, vars[i].Value.c_str()); lua_setfield(L, -2, "value");
                if (vars[i].Ref) { lua_pushinteger(L, vars[i].Ref); lua_setfield(L, -2, "ref"); }
                lua_rawseti(L, -2, (int)i + 1);
            }
        }

        // The Lua handler's view of a break: { reason, error, label, frames, locals(f), upvalues(f), children(ref),
        // eval(f, code) -> ok, text }; the functions read the DebugBreak through an upvalue (light userdata)
        DebugBreak* BreakOf(lua_State* L) { return static_cast<DebugBreak*>(lua_touserdata(L, lua_upvalueindex(1))); }
        int B_Locals(lua_State* L) { DebugBreak* b = BreakOf(L); const int f = (int)luaL_checkinteger(L, 1) - 1; PushVars(L, b->Locals(f)); return 1; }
        int B_Upvalues(lua_State* L) { DebugBreak* b = BreakOf(L); const int f = (int)luaL_checkinteger(L, 1) - 1; PushVars(L, b->Upvalues(f)); return 1; }
        int B_Children(lua_State* L) { DebugBreak* b = BreakOf(L); const int r = (int)luaL_checkinteger(L, 1); PushVars(L, b->Children(r)); return 1; }
        int B_Eval(lua_State* L) {
            DebugBreak* b = BreakOf(L);
            const int f = (int)luaL_checkinteger(L, 1) - 1;
            const char* code = luaL_checkstring(L, 2);
            bool ok = false;
            const std::string r = b->Evaluate(f, code, ok);
            lua_pushboolean(L, ok);
            lua_pushlstring(L, r.data(), r.size());
            return 2;
        }
    }

    ScriptDebugger& ScriptDebugger::Get() {
        static ScriptDebugger d;
        return d;
    }

    void ScriptDebugger::Attach(lua_State* L, const std::string& assetDir, const std::string& engineDir) {
        if (m_L) Detach(m_L);
        m_L = L;
        auto norm = [](std::string s) {
            std::replace(s.begin(), s.end(), '\\', '/');
            if (!s.empty() && s.back() != '/') s += '/';
            return s;
        };
        m_AssetDir = norm(assetDir);
        m_EngineDir = norm(engineDir);
        m_Names.clear();
        m_Hits = 0;
        m_BreakpointHits.clear();   // hit counts are per Play
        m_LogLines.clear();
        m_Step = DebugAction::Continue;
        m_PauseAsked = false;
        m_InBreak = false;
        m_Enabled = true;

        static const luaL_Reg lib[] = {
            { "set_breakpoint", L_SetBreakpoint }, { "has_breakpoint", L_HasBreakpoint }, { "breakpoints", L_Breakpoints },
            { "clear_breakpoints", L_ClearBreakpoints }, { "break_on_error", L_BreakOnError }, { "pause", L_Pause },
            { "hits", L_Hits }, { "set_handler", L_SetHandler }, { "break_here", L_BreakHere }, { "source", L_Source },
            { "breakpoint", L_Breakpoint }, { "logpoints", L_Logpoints },
            { nullptr, nullptr } };
        luaL_newlib(L, lib);
        lua_setglobal(L, "debugger");
        lua_pushcfunction(L, L_ErrorHandler);
        lua_setglobal(L, "__mdb_error_handler");
        UpdateHook();
    }

    void ScriptDebugger::Detach(lua_State* L) {
        if (!m_L || L != m_L) return;
        {
            lua_sethook(m_L, nullptr, 0, 0);
            if (m_LuaHandler) luaL_unref(m_L, LUA_REGISTRYINDEX, m_LuaHandler);
        }
        m_LuaHandler = 0;
        m_HookOn = false;
        m_L = nullptr;
        m_Step = DebugAction::Continue;
        m_PauseAsked = false;
    }

    void ScriptDebugger::SetLuaHandler(int ref) {
        if (m_L && m_LuaHandler) luaL_unref(m_L, LUA_REGISTRYINDEX, m_LuaHandler);
        m_LuaHandler = ref;
    }

    std::string ScriptDebugger::SourceName(const char* chunk) const {
        if (!chunk) return {};
        auto it = m_Names.find(chunk);
        if (it != m_Names.end()) return it->second;
        std::string s = chunk;
        if (!s.empty() && (s[0] == '@' || s[0] == '=')) s.erase(0, 1);
        std::replace(s.begin(), s.end(), '\\', '/');
        auto starts = [&](const std::string& dir) {
            return !dir.empty() && s.size() > dir.size() && std::equal(dir.begin(), dir.end(), s.begin(),
                [](char a, char b) { return std::tolower((unsigned char)a) == std::tolower((unsigned char)b); });
        };
        if (starts(m_AssetDir)) s = s.substr(m_AssetDir.size());
        else if (starts(m_EngineDir)) s = "Engine/" + s.substr(m_EngineDir.size());
        m_Names.emplace(chunk, s);
        return s;
    }

    std::string ScriptDebugger::FilePath(const std::string& source) const {
        if (source.rfind("Engine/", 0) == 0) return m_EngineDir + source.substr(7);
        return Mounts::File(m_AssetDir, source);
    }

    void ScriptDebugger::SetBreakpoint(const std::string& source, int line, bool on) {
        if (line < 1) return;
        const auto key = std::make_pair(source, line);
        if (on == (m_Breakpoints.count(key) != 0)) return;
        if (on) m_Breakpoints.insert(key);
        else { m_Breakpoints.erase(key); m_Settings.erase(key); m_BreakpointHits.erase(key); }
        m_LineCount.clear();
        for (const auto& [s, l] : m_Breakpoints) {
            if ((int)m_LineCount.size() <= l) m_LineCount.resize(l + 1, 0);
            m_LineCount[l]++;
        }
        UpdateHook();
    }

    bool ScriptDebugger::HasBreakpoint(const std::string& source, int line) const {
        return m_Breakpoints.count({ source, line }) != 0;
    }

    void ScriptDebugger::ClearBreakpoints() {
        m_Breakpoints.clear();
        m_Settings.clear();
        m_BreakpointHits.clear();
        m_LineCount.clear();
        UpdateHook();
    }

    void ScriptDebugger::Pause() {
        m_PauseAsked = true;
        UpdateHook();
    }

    bool ScriptDebugger::WantsHook() const {
        return m_Enabled && (!m_Breakpoints.empty() || m_PauseAsked || m_Step != DebugAction::Continue);
    }

    void ScriptDebugger::UpdateHook() {
        if (!m_L) return;
        const bool want = WantsHook();
        if (want == m_HookOn) return;
        lua_sethook(m_L, want ? HookFn : nullptr, want ? LUA_MASKLINE : 0, 0);
        m_HookOn = want;
    }

    void ScriptDebugger::OnLine(lua_State* L, int line) {
        if (m_InBreak || !m_Enabled) return;
        if (m_PauseAsked) { m_PauseAsked = false; Break(L, "pause"); return; }
        if (m_Step != DebugAction::Continue) {
            const int d = Depth(L);
            if (m_Step == DebugAction::StepInto || (m_Step == DebugAction::StepOver && d <= m_StepDepth)
                || (m_Step == DebugAction::StepOut && d < m_StepDepth)) {
                Break(L, "step");
                return;
            }
        }
        if (line <= 0 || line >= (int)m_LineCount.size() || m_LineCount[line] == 0) return;
        lua_Debug ar;
        if (!lua_getstack(L, 0, &ar)) return;
        lua_getinfo(L, "S", &ar);
        const auto key = std::make_pair(SourceName(ar.source), line);
        if (!m_Breakpoints.count(key)) return;
        const auto it = m_Settings.find(key);
        if (it == m_Settings.end()) { m_BreakpointHits[key]++; Break(L, "breakpoint"); return; }
        const BreakpointSettings s = it->second;   // a copy: the code it runs could change the settings
        if (!s.Enabled) return;
        // the condition: only a true value counts; one that fails breaks with its error (as in other debuggers)
        std::string label;
        if (!s.Condition.empty()) {
            const int top = lua_gettop(L);
            PushScope(L, &ar);
            std::string err;
            bool truthy = false;
            if (EvalExpr(L, top + 1, s.Condition, err)) truthy = lua_toboolean(L, -1) != 0;
            else label = "condition error: " + err;
            lua_settop(L, top);
            if (label.empty() && !truthy) return;
        }
        const int hits = ++m_BreakpointHits[key];
        if (label.empty()) {
            const int n = std::max(s.HitCount, 1);
            if (s.Mode == HitMode::Equal && hits != n) return;
            if (s.Mode == HitMode::AtLeast && hits < n) return;
            if (s.Mode == HitMode::Every && hits % n != 0) return;
            if (!s.Log.empty()) {   // a logpoint: a Console line, no break
                const std::string text = Interpolate(L, &ar, s.Log);
                ENGINE_INFO("[logpoint] {}:{}: {}", key.first, line, text);
                m_LogLines.push_back({ key.first, line, text });
                if (m_LogLines.size() > 200) m_LogLines.erase(m_LogLines.begin());
                return;
            }
        }
        Break(L, "breakpoint", {}, label);
    }

    void ScriptDebugger::SetBreakpointSettings(const std::string& source, int line, const BreakpointSettings& s) {
        if (line < 1) return;
        SetBreakpoint(source, line, true);
        if (s == BreakpointSettings{}) m_Settings.erase({ source, line });
        else m_Settings[{ source, line }] = s;
    }

    const BreakpointSettings* ScriptDebugger::Settings(const std::string& source, int line) const {
        if (!m_Breakpoints.count({ source, line })) return nullptr;
        static const BreakpointSettings kPlain;
        const auto it = m_Settings.find({ source, line });
        return it == m_Settings.end() ? &kPlain : &it->second;
    }

    int ScriptDebugger::BreakpointHits(const std::string& source, int line) const {
        const auto it = m_BreakpointHits.find({ source, line });
        return it == m_BreakpointHits.end() ? 0 : it->second;
    }

    void ScriptDebugger::Break(lua_State* L, const std::string& reason, const std::string& error, const std::string& label) {
        if (m_InBreak || !m_Enabled) return;
        if (!m_LuaHandler && !m_Handler) return;
        m_InBreak = true;
        m_Hits++;
        const int top = lua_gettop(L);
        const int first = TopLuaLevel(L);
        std::vector<int> refs;

        DebugBreak b;
        b.Reason = reason;
        b.Error = error;
        b.Label = label;
        {
            lua_Debug ar;
            for (int n = first; lua_getstack(L, n, &ar); n++) {
                lua_getinfo(L, "Sln", &ar);
                DebugFrame f;
                f.Level = n;
                f.What = ar.what;
                f.Line = ar.currentline;
                f.Source = std::strcmp(ar.what, "C") == 0 ? std::string() : SourceName(ar.source);
                if (ar.name) f.Function = ar.name;
                else if (std::strcmp(ar.what, "main") == 0) f.Function = "(file)";
                else if (std::strcmp(ar.what, "Lua") == 0) {
                    f.Function = NameInEnv(L, &ar);
                    if (f.Function.empty()) f.Function = "function:" + std::to_string(ar.linedefined);
                }
                else f.Function = "?";
                b.Frames.push_back(f);
            }
        }
        // a frame's level now: a Lua handler's own calls sit on top of the paused stack while it asks
        const int depthAtBreak = Depth(L);
        auto levelOf = [&b, L, depthAtBreak](int frame) {
            return frame >= 0 && frame < (int)b.Frames.size() ? b.Frames[frame].Level + (Depth(L) - depthAtBreak) : -1;
        };

        b.Locals = [&, L](int frame) {
            std::vector<DebugVar> out;
            lua_Debug ar;
            const int level = levelOf(frame);
            if (level < 0 || !lua_getstack(L, level, &ar)) return out;
            for (const auto& [name, n] : LocalNames(L, &ar)) {
                lua_getlocal(L, &ar, n);
                DebugVar v = Describe(L, -1, refs);
                lua_pop(L, 1);
                v.Name = name;
                out.push_back(v);
            }
            return out;
        };
        b.Upvalues = [&, L](int frame) {
            std::vector<DebugVar> out;
            lua_Debug ar;
            const int level = levelOf(frame);
            if (level < 0 || !lua_getstack(L, level, &ar)) return out;
            lua_getinfo(L, "f", &ar);
            for (int i = 1;; i++) {
                const char* name = lua_getupvalue(L, -1, i);
                if (!name) break;
                if (std::strcmp(name, "_ENV") != 0 && name[0]) {
                    DebugVar v = Describe(L, -1, refs);
                    v.Name = name;
                    out.push_back(v);
                }
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
            return out;
        };
        b.Children = [&, L](int ref) {
            std::vector<DebugVar> out;
            if (ref <= 0) return out;
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_istable(L, -1)) { lua_pop(L, 1); return out; }
            const int t = lua_gettop(L);
            lua_pushnil(L);
            while (lua_next(L, t)) {
                if (out.size() >= 500) { lua_pop(L, 2); break; }
                DebugVar v = Describe(L, -1, refs);
                if (lua_type(L, -2) == LUA_TSTRING) v.Name = lua_tostring(L, -2);   // not lua_tostring on a number key: it would change it
                else { std::vector<int> none; v.Name = "[" + Describe(L, -2, none).Value + "]"; }
                out.push_back(v);
                lua_pop(L, 1);
            }
            lua_settop(L, t - 1);
            std::sort(out.begin(), out.end(), [](const DebugVar& a, const DebugVar& c) { return a.Name < c.Name; });
            return out;
        };
        b.Evaluate = [&, L](int frame, const std::string& code, bool& ok) -> std::string {
            ok = false;
            lua_Debug ar;
            const int level = levelOf(frame);
            if (level < 0 || !lua_getstack(L, level, &ar)) return "no such frame";
            const int base = lua_gettop(L);
            // the scope: a table of the frame's locals and upvalues, falling back to (and writing new names into)
            // the function's _ENV
            lua_getinfo(L, "f", &ar);                       // base+1: the function
            const int fn = base + 1;
            lua_newtable(L);                                // base+2: scope
            const int scope = base + 2;
            std::vector<std::pair<std::string, int>> ups;
            int envUp = 0;
            for (int i = 1;; i++) {
                const char* name = lua_getupvalue(L, fn, i);
                if (!name) break;
                if (std::strcmp(name, "_ENV") == 0) { envUp = i; lua_pop(L, 1); continue; }
                if (name[0]) { ups.push_back({ name, i }); lua_setfield(L, scope, name); }
                else lua_pop(L, 1);
            }
            const auto locals = LocalNames(L, &ar);
            for (const auto& [name, n] : locals) { lua_getlocal(L, &ar, n); lua_setfield(L, scope, name.c_str()); }
            lua_newtable(L);                                // the metatable
            if (envUp) lua_getupvalue(L, fn, envUp); else lua_pushglobaltable(L);
            lua_pushvalue(L, -1);
            lua_setfield(L, -3, "__index");
            lua_setfield(L, -2, "__newindex");
            lua_setmetatable(L, scope);
            // the chunk: an expression first, else statements
            std::string chunk = "return " + code;
            if (luaL_loadbuffer(L, chunk.data(), chunk.size(), "=eval") != LUA_OK) {
                lua_pop(L, 1);
                if (luaL_loadbuffer(L, code.data(), code.size(), "=eval") != LUA_OK) {
                    std::string err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "syntax error";
                    lua_settop(L, base);
                    return err;
                }
            }
            lua_pushvalue(L, scope);
            lua_setupvalue(L, -2, 1);                       // its _ENV = the scope
            const int before = lua_gettop(L) - 1;
            if (lua_pcall(L, 0, LUA_MULTRET, 0) != LUA_OK) {
                std::string err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "error";
                lua_settop(L, base);
                return err;
            }
            std::string text;
            const int results = lua_gettop(L) - before;
            for (int i = 0; i < results; i++) {
                if (i) text += ", ";
                text += Describe(L, before + 1 + i, refs).Value;
            }
            if (results == 0) text = "ok";
            lua_settop(L, before);
            // what the code assigned goes back into the frame's locals and upvalues
            for (const auto& [name, n] : locals) {
                lua_pushstring(L, name.c_str());             // raw: a nil local must not read the global of its name
                lua_rawget(L, scope);
                lua_getlocal(L, &ar, n);
                const bool same = lua_rawequal(L, -1, -2);
                lua_pop(L, 1);
                if (!same) { if (!lua_setlocal(L, &ar, n)) lua_pop(L, 1); }
                else lua_pop(L, 1);
            }
            for (const auto& [name, i] : ups) {
                if (std::any_of(locals.begin(), locals.end(), [&](const auto& p) { return p.first == name; })) continue;
                lua_pushstring(L, name.c_str());
                lua_rawget(L, scope);
                lua_getupvalue(L, fn, i);
                const bool same = lua_rawequal(L, -1, -2);
                lua_pop(L, 1);
                if (!same) { if (!lua_setupvalue(L, fn, i)) lua_pop(L, 1); }
                else lua_pop(L, 1);
            }
            lua_settop(L, base);
            ok = true;
            return text;
        };

        DebugAction action = DebugAction::Continue;
        if (m_LuaHandler) {
            // the script's handler: a table describing the break, its answer a string
            lua_rawgeti(L, LUA_REGISTRYINDEX, m_LuaHandler);
            lua_createtable(L, 0, 8);
            lua_pushstring(L, b.Reason.c_str()); lua_setfield(L, -2, "reason");
            lua_pushstring(L, b.Error.c_str()); lua_setfield(L, -2, "error");
            lua_pushstring(L, b.Label.c_str()); lua_setfield(L, -2, "label");
            lua_createtable(L, (int)b.Frames.size(), 0);
            for (size_t i = 0; i < b.Frames.size(); i++) {
                lua_createtable(L, 0, 4);
                lua_pushstring(L, b.Frames[i].Source.c_str()); lua_setfield(L, -2, "source");
                lua_pushinteger(L, b.Frames[i].Line); lua_setfield(L, -2, "line");
                lua_pushstring(L, b.Frames[i].Function.c_str()); lua_setfield(L, -2, "func");
                lua_pushstring(L, b.Frames[i].What.c_str()); lua_setfield(L, -2, "what");
                lua_rawseti(L, -2, (int)i + 1);
            }
            lua_setfield(L, -2, "frames");
            const std::pair<const char*, lua_CFunction> fns[] = { { "locals", B_Locals }, { "upvalues", B_Upvalues },
                                                                   { "children", B_Children }, { "eval", B_Eval } };
            for (const auto& [name, f] : fns) {
                lua_pushlightuserdata(L, &b);
                lua_pushcclosure(L, f, 1);
                lua_setfield(L, -2, name);
            }
            if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
                ENGINE_ERROR("[script] debugger handler: {}", lua_tostring(L, -1) ? lua_tostring(L, -1) : "error");
            }
            else if (lua_type(L, -1) == LUA_TSTRING) {
                const std::string a = lua_tostring(L, -1);
                action = a == "step_over" ? DebugAction::StepOver : a == "step_into" ? DebugAction::StepInto
                       : a == "step_out" ? DebugAction::StepOut : a == "stop" ? DebugAction::Stop : DebugAction::Continue;
            }
        }
        else action = m_Handler(b);

        for (int r : refs) luaL_unref(L, LUA_REGISTRYINDEX, r);
        lua_settop(L, top);
        // stepping from here: depth of the paused Lua frame (C frames above it, e.g. break_here's, don't count)
        m_Step = reason == "error" || action == DebugAction::Stop ? DebugAction::Continue : action;
        m_StepDepth = Depth(L) - first;
        if (action == DebugAction::Stop) m_Enabled = false;
        m_InBreak = false;
        UpdateHook();
    }
}
