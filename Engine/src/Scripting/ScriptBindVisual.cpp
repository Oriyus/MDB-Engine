// Lua bindings: vscript.* (visual scripts; part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindVisualScriptApi() {
        sol::state& lua = *Lua;
        sol::table vs = lua.create_named_table("vscript");
        auto problemsTable = [](sol::state_view& L, const std::vector<VSProblem>& problems) {
            sol::table t = L.create_table();
            int i = 1;
            for (const VSProblem& p : problems)
                t[i++] = L.create_table_with("node", p.Node, "message", p.Message, "warning", p.Warning);
            return t;
        };
        // Compiles the graph as the engine does when a script starts (nothing runs)
        vs.set_function("compile", [this, problemsTable](sol::object src, sol::this_state s) {
            sol::state_view L(s);
            VSGraph g;
            std::string err, name;
            bool read = false;
            if (src.is<std::string>()) {
                name = src.as<std::string>();
                read = VSGraph::Load(Mounts::File(AssetDir, name), g, &err);
            }
            else if (src.is<sol::table>()) read = VSGraph::FromJson(ToJson(src), g, &err);
            else throw std::runtime_error("vscript.compile: a path or a graph table");
            sol::table out = L.create_table();
            if (!read) {
                out["ok"] = false;
                out["problems"] = problemsTable(L, { VSProblem{ 0, err, false } });
                return out;
            }
            const VSCompiled c = CompileVisualScript(g, name);
            out["ok"] = c.Ok;
            out["code"] = c.Code;
            out["problems"] = problemsTable(L, c.Problems);
            return out;
        });
        // For tests: what the Console listed
        vs.set_function("errors", [this](sol::this_state s) {
            sol::state_view L(s);
            sol::table t = L.create_table();
            int i = 1;
            for (const std::string& e : Errors) t[i++] = e;
            return t;
        });
        // Every node type the editor offers
        vs.set_function("nodes", [](sol::this_state s) {
            sol::state_view L(s);
            static const char* kinds[] = { "event", "action", "pure", "flow" };
            sol::table t = L.create_table();
            int i = 1;
            for (const VSNodeDef& d : VSNodeDefs())
                t[i++] = L.create_table_with("type", d.Type, "category", d.Category, "kind", kinds[(int)d.Kind], "help", d.Help);
            return t;
        });
    }

} // namespace Engine
