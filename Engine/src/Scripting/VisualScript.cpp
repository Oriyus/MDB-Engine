#include "Scripting/VisualScript.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>

namespace Engine {

    // ---------------------------------------------------------------- types
    static const char* kTypeNames[] = { "exec", "any", "number", "bool", "string", "vec3", "entity", "table" };
    const char* VSTypeName(VSType t) { return kTypeNames[(int)t]; }
    bool VSTypeFromName(const std::string& s, VSType& out) {
        for (int i = 0; i < 8; i++) if (s == kTypeNames[i]) { out = (VSType)i; return true; }
        return false;
    }

    // ---------------------------------------------------------------- the graph
    const VSNode* VSGraph::Find(int id) const { for (const VSNode& n : Nodes) if (n.Id == id) return &n; return nullptr; }
    VSNode* VSGraph::Find(int id) { for (VSNode& n : Nodes) if (n.Id == id) return &n; return nullptr; }
    const VSVariable* VSGraph::FindVariable(const std::string& name) const {
        for (const VSVariable& v : Variables) if (v.Name == name) return &v;
        return nullptr;
    }
    int VSGraph::NextId() const { int m = 0; for (const VSNode& n : Nodes) m = std::max(m, n.Id); return m + 1; }

    nlohmann::json VSGraph::ToJson() const {
        nlohmann::json j;
        j["version"] = 1;
        if (!Comment.empty()) j["comment"] = Comment;
        j["variables"] = nlohmann::json::array();
        for (const VSVariable& v : Variables) {
            nlohmann::json o = { { "name", v.Name }, { "type", VSTypeName(v.Type) }, { "default", v.Default } };
            if (!v.Saved) o["saved"] = false;
            j["variables"].push_back(o);
        }
        j["nodes"] = nlohmann::json::array();
        for (const VSNode& n : Nodes) {
            nlohmann::json o = { { "id", n.Id }, { "type", n.Type }, { "pos", { std::round(n.Pos.x), std::round(n.Pos.y) } } };
            if (n.Values.is_object() && !n.Values.empty()) o["values"] = n.Values;
            if (n.Data.is_object() && !n.Data.empty()) o["data"] = n.Data;
            j["nodes"].push_back(o);
        }
        j["links"] = nlohmann::json::array();
        for (const VSLink& l : Links) j["links"].push_back({ { "from", { l.FromNode, l.FromPin } }, { "to", { l.ToNode, l.ToPin } } });
        return j;
    }

    bool VSGraph::FromJson(const nlohmann::json& j, VSGraph& out, std::string* error) {
        auto fail = [&](const std::string& e) { if (error) *error = e; return false; };
        if (!j.is_object()) return fail("not a JSON object");
        // an empty list may arrive as {} (an empty Lua table): treat it as []
        auto list = [&](const char* key) { return j.contains(key) && !(j[key].is_object() && j[key].empty()); };
        VSGraph g;
        g.Comment = j.value("comment", std::string());
        if (list("variables")) {
            if (!j["variables"].is_array()) return fail("\"variables\" is not a list");
            for (const auto& v : j["variables"]) {
                VSVariable var;
                var.Name = v.value("name", std::string());
                if (!VSTypeFromName(v.value("type", std::string("any")), var.Type) || var.Type == VSType::Exec)
                    return fail("variable " + var.Name + ": unknown type " + v.value("type", std::string()));
                var.Default = v.contains("default") ? v["default"] : nlohmann::json();
                var.Saved = v.value("saved", true);
                g.Variables.push_back(std::move(var));
            }
        }
        if (list("nodes")) {
            if (!j["nodes"].is_array()) return fail("\"nodes\" is not a list");
            for (const auto& o : j["nodes"]) {
                VSNode n;
                n.Id = o.value("id", 0);
                n.Type = o.value("type", std::string());
                if (n.Id <= 0) return fail("a node without a positive id");
                if (g.Find(n.Id)) return fail("two nodes with id " + std::to_string(n.Id));
                if (o.contains("pos") && o["pos"].is_array() && o["pos"].size() == 2) n.Pos = { o["pos"][0].get<float>(), o["pos"][1].get<float>() };
                if (o.contains("values") && o["values"].is_object()) n.Values = o["values"];
                if (o.contains("data") && o["data"].is_object()) n.Data = o["data"];
                g.Nodes.push_back(std::move(n));
            }
        }
        if (list("links")) {
            if (!j["links"].is_array()) return fail("\"links\" is not a list");
            for (const auto& o : j["links"]) {
                const auto& f = o.contains("from") ? o["from"] : nlohmann::json();
                const auto& t = o.contains("to") ? o["to"] : nlohmann::json();
                if (!f.is_array() || f.size() != 2 || !t.is_array() || t.size() != 2) return fail("a link is not { from: [node, pin], to: [node, pin] }");
                VSLink l;
                l.FromNode = f[0].get<int>(); l.FromPin = f[1].get<std::string>();
                l.ToNode = t[0].get<int>(); l.ToPin = t[1].get<std::string>();
                g.Links.push_back(std::move(l));
            }
        }
        out = std::move(g);
        return true;
    }

    bool VSGraph::Load(const std::string& path, VSGraph& out, std::string* error) {
        std::ifstream f(path, std::ios::binary);
        if (!f) { if (error) *error = "can't open " + path; return false; }
        std::stringstream ss;
        ss << f.rdbuf();
        const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
        if (j.is_discarded()) { if (error) *error = path + " is not valid JSON"; return false; }
        std::string e;
        if (!FromJson(j, out, &e)) { if (error) *error = path + ": " + e; return false; }
        return true;
    }

    // ---------------------------------------------------------------- the library
    namespace {
        VSPin P(const char* name, VSType t, nlohmann::json def = nullptr) { return VSPin{ name, t, std::move(def) }; }
        const VSPin kExecIn = { "In", VSType::Exec, nullptr };
        const VSPin kThen = { "Then", VSType::Exec, nullptr };

        std::vector<VSNodeDef> MakeDefs() {
            std::vector<VSNodeDef> d;
            auto event = [&](const char* type, const char* cb, const char* params, std::vector<VSPin> outs,
                             std::map<std::string, std::string> exprs, const char* help, std::vector<VSPin> ins = {}, const char* guard = "") {
                VSNodeDef def;
                def.Type = type; def.Category = "Events"; def.Help = help; def.Kind = VSKind::Event;
                def.Callback = cb; def.Params = params; def.Guard = guard;
                def.Inputs = std::move(ins);
                def.Outputs.push_back(kThen);
                for (auto& o : outs) def.Outputs.push_back(o);
                def.Out = std::move(exprs);
                d.push_back(std::move(def));
            };
            auto action = [&](const char* type, const char* cat, std::vector<VSPin> ins, const char* code, const char* help,
                              std::vector<VSPin> outs = {}, std::map<std::string, std::string> exprs = {}) {
                VSNodeDef def;
                def.Type = type; def.Category = cat; def.Help = help; def.Kind = VSKind::Action; def.Code = code;
                def.Inputs.push_back(kExecIn);
                for (auto& i : ins) def.Inputs.push_back(i);
                def.Outputs.push_back(kThen);
                for (auto& o : outs) def.Outputs.push_back(o);
                def.Out = std::move(exprs);
                d.push_back(std::move(def));
            };
            auto pure = [&](const char* type, const char* cat, std::vector<VSPin> ins, std::vector<std::pair<VSPin, std::string>> outs, const char* help) {
                VSNodeDef def;
                def.Type = type; def.Category = cat; def.Help = help; def.Kind = VSKind::Pure;
                def.Inputs = std::move(ins);
                for (auto& [pin, expr] : outs) { def.Outputs.push_back(pin); def.Out[pin.Name] = expr; }
                d.push_back(std::move(def));
            };
            auto flow = [&](const char* type, std::vector<VSPin> ins, std::vector<VSPin> outs, std::map<std::string, std::string> exprs, const char* help) {
                VSNodeDef def;
                def.Type = type; def.Category = "Flow"; def.Help = help; def.Kind = VSKind::Flow;
                def.Inputs.push_back(kExecIn);
                for (auto& i : ins) def.Inputs.push_back(i);
                def.Outputs = std::move(outs);
                def.Out = std::move(exprs);
                d.push_back(std::move(def));
            };
            using T = VSType;
            const VSPin other = P("Other", T::Entity);

            // ---- events
            event("On Create", "on_create", "self", {}, {}, "Once, when Play starts or the entity appears");
            event("On Update", "on_update", "self, dt", { P("Delta", T::Number) }, { { "Delta", "dt" } }, "Every frame (Delta = seconds since the last)");
            event("On Destroy", "on_destroy", "self", {}, {}, "On Stop, or when the entity is destroyed by a script");
            event("On Collision Begin", "on_collision_begin", "self, other, hit",
                  { other, P("Point", T::Vec3), P("Normal", T::Vec3) }, { { "Other", "other" }, { "Point", "hit.point" }, { "Normal", "hit.normal" } },
                  "Started touching another body");
            event("On Collision End", "on_collision_end", "self, other", { other }, { { "Other", "other" } }, "Stopped touching (Other may be gone)");
            event("On Trigger Enter", "on_trigger_enter", "self, other", { other }, { { "Other", "other" } }, "Something entered a trigger (either of the two)");
            event("On Trigger Exit", "on_trigger_exit", "self, other", { other }, { { "Other", "other" } }, "Something left a trigger");
            event("On Event", "on_event", "self, name, data", { P("Data", T::Table), P("Name", T::String) }, { { "Data", "data" }, { "Name", "name" } },
                  "events.emit(name, data) from any script (Event empty = every event)", { P("Event", T::String, "") },
                  "({Event} == \"\" or name == {Event})");
            event("On Action Pressed", "on_update", "self, dt", { P("Delta", T::Number) }, { { "Delta", "dt" } },
                  "The frame an input action (Data/input.json) went down", { P("Action", T::String, "jump") }, "input.pressed({Action})");
            event("On Action Released", "on_update", "self, dt", { P("Delta", T::Number) }, { { "Delta", "dt" } },
                  "The frame an input action was let go", { P("Action", T::String, "jump") }, "input.released({Action})");
            event("Every", "on_update", "self, dt", { P("Delta", T::Number) }, { { "Delta", "dt" } },
                  "Every N seconds of play", { P("Seconds", T::Number, 1.0) }, "_vs_every({#}, {Seconds}, dt)");
            event("On Anim Event", "on_anim_event", "self, name, clip", { P("Name", T::String), P("Clip", T::String) },
                  { { "Name", "name" }, { "Clip", "clip" } }, "An animation event (Event empty = every one)", { P("Event", T::String, "") },
                  "({Event} == \"\" or name == {Event})");

            // ---- flow
            flow("Branch", { P("Condition", T::Bool, false) }, { P("True", T::Exec), P("False", T::Exec) }, {}, "If Condition then True, else False");
            flow("Sequence", {}, {}, {}, "Its outputs one after another (data.count, 2..8)");
            flow("For Loop", { P("First", T::Number, 1), P("Last", T::Number, 10) },
                 { P("Body", T::Exec), P("Index", T::Number), P("Completed", T::Exec) }, { { "Index", "_i{#}" } }, "Body for each whole number First..Last");
            flow("For Each", { P("List", T::Table) }, { P("Body", T::Exec), P("Item", T::Any), P("Index", T::Number), P("Completed", T::Exec) },
                 { { "Item", "_v{#}" }, { "Index", "_k{#}" } }, "Body for each item of a list (in order)");
            flow("Do Once", {}, { kThen }, {}, "Then the first time only (per entity)");

            // ---- actions
            action("Log", "Actions", { P("Text", T::Any, "Hello") }, "log({Text})", "Writes to the Console");
            action("Set Variable", "Variables", { P("Value", T::Any) }, "{$variable} = {Value}", "Sets a graph variable (data.variable)");
            action("Set Field", "Objects", { P("Target", T::Any, "self"), P("Value", T::Any) }, "{Target}.{$field} = {Value}",
                   "target.field = value (data.field), e.g. position, rotation, scale, name");
            action("Call", "Objects", {}, "", "Calls a script API function (data.func, data.args, data.result, data.method)");
            action("Emit Event", "Actions", { P("Name", T::String, "my_event"), P("Data", T::Any) }, "events.emit({Name}, {Data})",
                   "On Event / on_event of every script hears it after this frame's updates");
            action("Destroy", "Actions", { P("Target", T::Entity, "self") }, "{Target}:destroy()", "Removes an entity (and its children)");
            action("Spawn Prefab", "Actions", { P("Prefab", T::String, "crate"), P("Position", T::Vec3, nlohmann::json::array({ 0, 0, 0 })) },
                   "_r{#} = scene.spawn_prefab({Prefab}, {Position})", "Places an instance of Assets/Prefabs/<name>.json",
                   { P("Entity", T::Entity) }, { { "Entity", "_r{#}" } });
            action("Lua", "Lua", {}, "", "A Lua statement (data.code; {Name} = the input Name, data.inputs)");

            // ---- values
            pure("Self", "Values", {}, { { P("Self", T::Entity), "self" } }, "The entity running this script");
            pure("Number", "Values", { P("Value", T::Number, 0) }, { { P("Value", T::Number), "{Value}" } }, "A number");
            pure("String", "Values", { P("Value", T::String, "") }, { { P("Value", T::String), "{Value}" } }, "Text");
            pure("Bool", "Values", { P("Value", T::Bool, false) }, { { P("Value", T::Bool), "{Value}" } }, "True or false");
            pure("Make Vector", "Vectors", { P("X", T::Number, 0), P("Y", T::Number, 0), P("Z", T::Number, 0) },
                 { { P("Vector", T::Vec3), "vec3({X}, {Y}, {Z})" } }, "A vec3 from three numbers");
            pure("Break Vector", "Vectors", { P("Vector", T::Vec3) },
                 { { P("X", T::Number), "{Vector}.x" }, { P("Y", T::Number), "{Vector}.y" }, { P("Z", T::Number), "{Vector}.z" } }, "A vec3's numbers");
            pure("Length", "Vectors", { P("Vector", T::Vec3) }, { { P("Length", T::Number), "{Vector}:length()" } }, "How long a vector is");
            pure("Normalize", "Vectors", { P("Vector", T::Vec3) }, { { P("Vector", T::Vec3), "{Vector}:normalize()" } }, "The same direction, length 1");
            pure("Distance", "Vectors", { P("A", T::Vec3), P("B", T::Vec3) }, { { P("Distance", T::Number), "({A} - {B}):length()" } }, "Between two points");
            pure("Dot", "Vectors", { P("A", T::Vec3), P("B", T::Vec3) }, { { P("Dot", T::Number), "{A}:dot({B})" } }, "Dot product");
            pure("Get Variable", "Variables", {}, { { P("Value", T::Any), "{$variable}" } }, "A graph variable (data.variable)");
            pure("Get Field", "Objects", { P("Target", T::Any, "self") }, { { P("Value", T::Any), "{Target}.{$field}" } },
                 "target.field (data.field), e.g. position, forward, name");
            pure("Lua Expression", "Lua", {}, { { P("Value", T::Any), "({$code})" } }, "A Lua expression (data.code; {Name} = the input Name)");
            for (auto [type, op] : std::vector<std::pair<const char*, const char*>>{ { "Add", "+" }, { "Subtract", "-" }, { "Multiply", "*" }, { "Divide", "/" } })
                pure(type, "Math", { P("A", T::Any, 0), P("B", T::Any, 0) }, { { P("Result", T::Any), std::string("({A} ") + op + " {B})" } }, "Numbers or vec3s");
            pure("Negate", "Math", { P("A", T::Any, 0) }, { { P("Result", T::Any), "(-{A})" } }, "-A");
            pure("Min", "Math", { P("A", T::Number, 0), P("B", T::Number, 0) }, { { P("Result", T::Number), "math.min({A}, {B})" } }, "The smaller");
            pure("Max", "Math", { P("A", T::Number, 0), P("B", T::Number, 0) }, { { P("Result", T::Number), "math.max({A}, {B})" } }, "The larger");
            pure("Abs", "Math", { P("A", T::Number, 0) }, { { P("Result", T::Number), "math.abs({A})" } }, "Without its sign");
            pure("Clamp", "Math", { P("Value", T::Number, 0), P("Min", T::Number, 0), P("Max", T::Number, 1) },
                 { { P("Result", T::Number), "math.max({Min}, math.min({Max}, {Value}))" } }, "Kept within Min..Max");
            pure("Lerp", "Math", { P("A", T::Any, 0), P("B", T::Any, 1), P("T", T::Number, 0.5) },
                 { { P("Result", T::Any), "({A} + ({B} - {A}) * {T})" } }, "From A (T 0) to B (T 1)");
            pure("Sin", "Math", { P("A", T::Number, 0) }, { { P("Result", T::Number), "math.sin({A})" } }, "Sine (radians)");
            pure("Cos", "Math", { P("A", T::Number, 0) }, { { P("Result", T::Number), "math.cos({A})" } }, "Cosine (radians)");
            pure("Random", "Math", { P("Min", T::Number, 0), P("Max", T::Number, 1) },
                 { { P("Result", T::Number), "({Min} + math.random() * ({Max} - {Min}))" } }, "A random number Min..Max (new at each use)");
            for (auto [type, op] : std::vector<std::pair<const char*, const char*>>{ { "Equal", "==" }, { "Not Equal", "~=" }, { "Less", "<" },
                                                                                     { "Less Or Equal", "<=" }, { "Greater", ">" }, { "Greater Or Equal", ">=" } })
                pure(type, "Logic", { P("A", T::Any, 0), P("B", T::Any, 0) }, { { P("Result", T::Bool), std::string("({A} ") + op + " {B})" } }, "Compares two values");
            pure("And", "Logic", { P("A", T::Bool, false), P("B", T::Bool, false) }, { { P("Result", T::Bool), "({A} and {B})" } }, "Both");
            pure("Or", "Logic", { P("A", T::Bool, false), P("B", T::Bool, false) }, { { P("Result", T::Bool), "({A} or {B})" } }, "Either");
            pure("Not", "Logic", { P("A", T::Bool, false) }, { { P("Result", T::Bool), "(not {A})" } }, "The opposite");
            pure("Join Text", "Text", { P("A", T::Any, ""), P("B", T::Any, "") }, { { P("Text", T::String), "(tostring({A}) .. tostring({B}))" } }, "A then B as text");
            pure("To Text", "Text", { P("Value", T::Any) }, { { P("Text", T::String), "tostring({Value})" } }, "Any value as text");
            pure("Action Down", "Input", { P("Action", T::String, "jump") }, { { P("Down", T::Bool), "input.action({Action})" } }, "An input action held");
            pure("Action Value", "Input", { P("Action", T::String, "jump") }, { { P("Value", T::Number), "input.value({Action})" } }, "An axis / button action's value");
            pure("Action Vector", "Input", { P("Action", T::String, "move") }, { { P("Vector", T::Vec3), "input.vector({Action})" } },
                 "A vector action (x = right, y = up)");
            pure("Find Entity", "Scene", { P("Name", T::String, "Player") }, { { P("Entity", T::Entity), "scene.find({Name})" } }, "The first entity of that name (or nil)");
            pure("Is Valid", "Scene", { P("Target", T::Entity) }, { { P("Valid", T::Bool), "({Target} ~= nil and {Target}:valid())" } }, "Exists and not destroyed");
            pure("Time", "Scene", {}, { { P("Seconds", T::Number), "scene.time()" } }, "Seconds of play");
            return d;
        }
    }

    const std::vector<VSNodeDef>& VSNodeDefs() { static const std::vector<VSNodeDef> defs = MakeDefs(); return defs; }
    const VSNodeDef* VSFindDef(const std::string& type) {
        for (const VSNodeDef& d : VSNodeDefs()) if (d.Type == type) return &d;
        return nullptr;
    }

    namespace {
        std::vector<std::string> StringList(const nlohmann::json& j) {
            std::vector<std::string> out;
            if (j.is_array()) for (const auto& s : j) if (s.is_string()) out.push_back(s.get<std::string>());
            return out;
        }
        VSType VariableType(const VSGraph& g, const VSNode& n) {
            const VSVariable* v = g.FindVariable(n.Data.value("variable", std::string()));
            return v ? v->Type : VSType::Any;
        }
        bool CallPure(const VSNode& n) { return n.Data.value("pure", false); }
    }

    VSKind VSKindOf(const VSNode& n) {
        if (n.Type == "Call") return CallPure(n) ? VSKind::Pure : VSKind::Action;
        const VSNodeDef* d = VSFindDef(n.Type);
        return d ? d->Kind : VSKind::Action;
    }

    std::vector<VSPin> VSInputs(const VSGraph& g, const VSNode& n) {
        const VSNodeDef* d = VSFindDef(n.Type);
        if (n.Type == "Call") {
            std::vector<VSPin> in;
            if (!CallPure(n)) in.push_back(kExecIn);
            if (n.Data.value("method", false)) in.push_back(P("Target", VSType::Any, "self"));
            for (const std::string& a : StringList(n.Data.value("args", nlohmann::json::array()))) in.push_back(P(a.c_str(), VSType::Any));
            return in;
        }
        if (n.Type == "Lua" || n.Type == "Lua Expression") {
            std::vector<VSPin> in;
            if (n.Type == "Lua") in.push_back(kExecIn);
            for (const std::string& a : StringList(n.Data.value("inputs", nlohmann::json::array()))) in.push_back(P(a.c_str(), VSType::Any));
            return in;
        }
        if (!d) return {};
        std::vector<VSPin> in = d->Inputs;
        if (n.Type == "Set Variable") for (VSPin& p : in) if (p.Name == "Value") p.Type = VariableType(g, n);
        return in;
    }

    std::vector<VSPin> VSOutputs(const VSGraph& g, const VSNode& n) {
        if (n.Type == "Call") {
            std::vector<VSPin> out;
            if (!CallPure(n)) out.push_back(kThen);
            if (n.Data.value("result", CallPure(n))) out.push_back(P("Result", VSType::Any));
            return out;
        }
        if (n.Type == "Sequence") {
            std::vector<VSPin> out;
            const int count = std::clamp(n.Data.value("count", 2), 2, 8);
            for (int i = 1; i <= count; i++) out.push_back(P(("Then " + std::to_string(i)).c_str(), VSType::Exec));
            return out;
        }
        if (n.Type == "Lua") return { kThen };
        const VSNodeDef* d = VSFindDef(n.Type);
        if (!d) return {};
        std::vector<VSPin> out = d->Outputs;
        if (n.Type == "Get Variable") for (VSPin& p : out) p.Type = VariableType(g, n);
        return out;
    }

    std::string VSTitle(const VSNode& n) {
        if (n.Type == "Call") return n.Data.value("func", std::string("Call"));
        if (n.Type == "Get Variable") return n.Data.value("variable", std::string("?"));
        if (n.Type == "Set Variable") return "Set " + n.Data.value("variable", std::string("?"));
        if (n.Type == "Get Field") return "Get ." + n.Data.value("field", std::string("?"));
        if (n.Type == "Set Field") return "Set ." + n.Data.value("field", std::string("?"));
        return n.Type;
    }

    // ---------------------------------------------------------------- the compiler
    namespace {
        const std::set<std::string> kLuaWords = { "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in",
                                                  "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while" };
        // names the generated code uses: a variable may not take them
        const std::set<std::string> kReserved = { "self", "dt", "other", "hit", "name", "data", "clip", "on_create", "on_update", "on_destroy",
                                                  "on_save", "on_load", "on_event", "vec3", "log", "input", "scene", "events", "math", "string", "table" };

        bool IsIdentifier(const std::string& s) {
            if (s.empty() || !(std::isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
            for (char c : s) if (!(std::isalnum((unsigned char)c) || c == '_')) return false;
            return !kLuaWords.count(s);
        }
        bool IsFunctionPath(const std::string& s) {           // a.b.c (Call's func)
            if (s.empty()) return false;
            size_t start = 0;
            for (;;) {
                const size_t dot = s.find('.', start);
                if (!IsIdentifier(s.substr(start, dot == std::string::npos ? std::string::npos : dot - start))) return false;
                if (dot == std::string::npos) return true;
                start = dot + 1;
            }
        }

        std::string Quote(const std::string& s) {
            std::string out = "\"";
            for (char c : s) {
                switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if ((unsigned char)c < 32) { char b[8]; std::snprintf(b, sizeof b, "\\%03d", (int)(unsigned char)c); out += b; }
                    else out += c;
                }
            }
            return out + "\"";
        }
        std::string Number(double v) {
            if (!std::isfinite(v)) return "0";
            if (v == std::floor(v) && std::abs(v) < 1e15) return std::to_string((long long)v);
            char b[32];
            std::snprintf(b, sizeof b, "%.9g", v);
            return b;
        }

        // A constant as Lua (for a pin of type t)
        std::string Literal(const nlohmann::json& v, VSType t) {
            if (v.is_null()) return t == VSType::Number ? "0" : t == VSType::Bool ? "false" : t == VSType::String ? "\"\"" : "nil";
            if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
            if (v.is_number()) return Number(v.get<double>());
            if (v.is_string()) {
                const std::string s = v.get<std::string>();
                if ((t == VSType::Entity || t == VSType::Any) && s == "self") return "self";
                if (t == VSType::Number) { char* end = nullptr; const double d = std::strtod(s.c_str(), &end); return end && *end == 0 && !s.empty() ? Number(d) : "0"; }
                return Quote(s);
            }
            if (v.is_array()) {
                if (v.size() == 3 && v[0].is_number() && v[1].is_number() && v[2].is_number())
                    return "vec3(" + Number(v[0].get<double>()) + ", " + Number(v[1].get<double>()) + ", " + Number(v[2].get<double>()) + ")";
                std::string out = "{ ";
                for (size_t i = 0; i < v.size(); i++) out += (i ? ", " : "") + Literal(v[i], VSType::Any);
                return out + " }";
            }
            if (v.is_object()) {
                std::string out = "{ ";
                bool first = true;
                for (auto it = v.begin(); it != v.end(); ++it) {
                    out += (first ? "" : ", ") + (IsIdentifier(it.key()) ? it.key() : "[" + Quote(it.key()) + "]") + " = " + Literal(it.value(), VSType::Any);
                    first = false;
                }
                return out + " }";
            }
            return "nil";
        }

        struct PinRef { int Node; std::string Pin; bool operator<(const PinRef& o) const { return Node != o.Node ? Node < o.Node : Pin < o.Pin; } };

        struct Compiler {
            const VSGraph& G;
            std::string Name;
            std::map<int, const VSNode*> ById;
            std::map<PinRef, PinRef> DataIn;              // input -> the output feeding it
            std::map<PinRef, PinRef> ExecOut;             // exec output -> the exec input it leads to
            std::vector<std::string> Lines;
            std::vector<int> LineNode;
            std::vector<VSProblem> Problems;
            std::set<int> Reached;                         // action / flow nodes some event leads to
            std::vector<int> ExprStack, ExecStack;
            bool UsesEvery = false, UsesOnce = false;

            explicit Compiler(const VSGraph& g) : G(g) {}

            void Error(int node, const std::string& m) { Problems.push_back({ node, m, false }); }
            void Warn(int node, const std::string& m) { Problems.push_back({ node, m, true }); }
            void Line(int indent, const std::string& text, int node = 0) {
                Lines.push_back(std::string((size_t)indent * 4, ' ') + text);
                LineNode.push_back(node);
            }

            static const VSPin* FindPin(const std::vector<VSPin>& pins, const std::string& name) {
                for (const VSPin& p : pins) if (p.Name == name) return &p;
                return nullptr;
            }

            bool Prepare() {
                for (const VSNode& n : G.Nodes) {
                    ById[n.Id] = &n;
                    if (n.Type != "Call" && !VSFindDef(n.Type)) Error(n.Id, "unknown node type \"" + n.Type + "\"");
                }
                std::set<std::string> varNames;
                for (const VSVariable& v : G.Variables) {
                    if (!IsIdentifier(v.Name)) Error(0, "variable \"" + v.Name + "\": a name of letters, digits and _ (not starting with a digit, not a Lua word)");
                    else if (kReserved.count(v.Name) || v.Name.rfind("_vs", 0) == 0 || v.Name.rfind("_r", 0) == 0)
                        Error(0, "variable \"" + v.Name + "\": that name is taken by the generated code");
                    if (!varNames.insert(v.Name).second) Error(0, "two variables named \"" + v.Name + "\"");
                }
                for (const VSLink& l : G.Links) {
                    const VSNode* a = ById.count(l.FromNode) ? ById[l.FromNode] : nullptr;
                    const VSNode* b = ById.count(l.ToNode) ? ById[l.ToNode] : nullptr;
                    if (!a || !b) { Error(a ? a->Id : b ? b->Id : 0, "a link to a node that doesn't exist"); continue; }
                    const auto outs = VSOutputs(G, *a);
                    const auto ins = VSInputs(G, *b);
                    const VSPin* op = FindPin(outs, l.FromPin);
                    const VSPin* ip = FindPin(ins, l.ToPin);
                    if (!op) { Error(a->Id, "a link from \"" + l.FromPin + "\", which " + VSTitle(*a) + " doesn't have"); continue; }
                    if (!ip) { Error(b->Id, "a link into \"" + l.ToPin + "\", which " + VSTitle(*b) + " doesn't have"); continue; }
                    if ((op->Type == VSType::Exec) != (ip->Type == VSType::Exec)) { Error(b->Id, "a flow pin linked to a value pin"); continue; }
                    if (op->Type == VSType::Exec) {
                        if (ExecOut.count({ a->Id, l.FromPin })) Error(a->Id, "\"" + l.FromPin + "\" leads to two nodes: use a Sequence");
                        ExecOut[{ a->Id, l.FromPin }] = { b->Id, l.ToPin };
                    }
                    else {
                        if (DataIn.count({ b->Id, l.ToPin })) Error(b->Id, "\"" + l.ToPin + "\" has two links");
                        DataIn[{ b->Id, l.ToPin }] = { a->Id, l.FromPin };
                    }
                }
                for (const VSNode& n : G.Nodes) {
                    if (n.Type == "Call") {
                        const std::string f = n.Data.value("func", std::string());
                        if (n.Data.value("method", false) ? !IsIdentifier(f) : !IsFunctionPath(f))
                            Error(n.Id, "Call: \"" + f + "\" is not a function name" + (n.Data.value("method", false) ? " (a method: one name)" : " (like audio.play)"));
                    }
                    if ((n.Type == "Get Variable" || n.Type == "Set Variable") && !G.FindVariable(n.Data.value("variable", std::string())))
                        Error(n.Id, VSTitle(n) + ": no variable \"" + n.Data.value("variable", std::string()) + "\"");
                    if ((n.Type == "Get Field" || n.Type == "Set Field") && !IsIdentifier(n.Data.value("field", std::string())))
                        Error(n.Id, VSTitle(n) + ": \"" + n.Data.value("field", std::string()) + "\" is not a field name");
                    if ((n.Type == "Lua" || n.Type == "Lua Expression") && n.Data.value("code", std::string()).empty())
                        Error(n.Id, n.Type + ": no code");
                }
                return !HasErrors();
            }
            bool HasErrors() const { for (const VSProblem& p : Problems) if (!p.Warning) return true; return false; }

            // {Pin} -> the input's expression, {#} -> the node id, {$key} -> the node's data[key]
            std::string Fill(const VSNode& n, const std::string& tmpl) {
                std::string out;
                for (size_t i = 0; i < tmpl.size();) {
                    if (tmpl[i] != '{') { out += tmpl[i++]; continue; }
                    const size_t close = tmpl.find('}', i);
                    if (close == std::string::npos) { out += tmpl.substr(i); break; }
                    const std::string key = tmpl.substr(i + 1, close - i - 1);
                    if (key == "#") out += std::to_string(n.Id);
                    else if (!key.empty() && key[0] == '$') {
                        const auto& v = n.Data.contains(key.substr(1)) ? n.Data[key.substr(1)] : nlohmann::json();
                        out += v.is_string() ? v.get<std::string>() : v.is_null() ? std::string() : v.dump();
                    }
                    else out += Input(n, key);
                    i = close + 1;
                }
                return out;
            }

            // An input pin's expression: its link, else its constant, else the pin's default
            std::string Input(const VSNode& n, const std::string& pinName) {
                const auto ins = VSInputs(G, n);
                const VSPin* pin = FindPin(ins, pinName);
                const VSType t = pin ? pin->Type : VSType::Any;
                if (auto it = DataIn.find({ n.Id, pinName }); it != DataIn.end()) return Output(it->second.Node, it->second.Pin);
                if (n.Values.contains(pinName)) return Literal(n.Values[pinName], t);
                return Literal(pin ? pin->Default : nlohmann::json(), t);
            }

            // A data output's expression
            std::string Output(int nodeId, const std::string& pin) {
                const VSNode& n = *ById[nodeId];
                if (std::find(ExprStack.begin(), ExprStack.end(), nodeId) != ExprStack.end()) {
                    Error(nodeId, VSTitle(n) + ": its value depends on itself");
                    return "nil";
                }
                ExprStack.push_back(nodeId);
                std::string e = "nil";
                if (n.Type == "Call") {
                    if (CallPure(n)) e = CallExpr(n);
                    else e = "_r" + std::to_string(n.Id);
                }
                else if (const VSNodeDef* d = VSFindDef(n.Type)) {
                    auto it = d->Out.find(pin);
                    if (it != d->Out.end()) e = Fill(n, it->second);
                }
                ExprStack.pop_back();
                return e;
            }

            std::string CallExpr(const VSNode& n) {
                std::string args;
                for (const std::string& a : StringList(n.Data.value("args", nlohmann::json::array()))) args += (args.empty() ? "" : ", ") + Input(n, a);
                const std::string f = n.Data.value("func", std::string());
                if (n.Data.value("method", false)) return Input(n, "Target") + ":" + f + "(" + args + ")";
                return f + "(" + args + ")";
            }

            void Follow(const VSNode& n, const std::string& outPin, int indent) {
                auto it = ExecOut.find({ n.Id, outPin });
                if (it != ExecOut.end()) Chain(it->second.Node, indent);
            }

            // One node of a flow and what follows it
            void Chain(int nodeId, int indent) {
                const VSNode& n = *ById[nodeId];
                if (std::find(ExecStack.begin(), ExecStack.end(), nodeId) != ExecStack.end()) {
                    Error(nodeId, VSTitle(n) + ": the flow comes back to it (a loop: use For Loop / For Each)");
                    return;
                }
                if (ExecStack.size() > 400) { Error(nodeId, "the flow is too deep"); return; }
                ExecStack.push_back(nodeId);
                Reached.insert(nodeId);
                const VSKind kind = VSKindOf(n);
                if (kind == VSKind::Event || kind == VSKind::Pure) Error(nodeId, VSTitle(n) + " has no flow input");
                else if (n.Type == "Call") {
                    const std::string call = CallExpr(n);
                    Line(indent, (n.Data.value("result", false) ? "_r" + std::to_string(n.Id) + " = " : std::string()) + call, n.Id);
                    Follow(n, "Then", indent);
                }
                else if (n.Type == "Lua") {
                    std::istringstream code(Fill(n, n.Data.value("code", std::string())));
                    for (std::string l; std::getline(code, l);) Line(indent, l, n.Id);
                    Follow(n, "Then", indent);
                }
                else if (n.Type == "Branch") {
                    Line(indent, "if " + Input(n, "Condition") + " then", n.Id);
                    Follow(n, "True", indent + 1);
                    if (ExecOut.count({ n.Id, "False" })) { Line(indent, "else", n.Id); Follow(n, "False", indent + 1); }
                    Line(indent, "end", n.Id);
                }
                else if (n.Type == "Sequence") {
                    for (const VSPin& p : VSOutputs(G, n)) Follow(n, p.Name, indent);
                }
                else if (n.Type == "For Loop") {
                    const std::string i = "_i" + std::to_string(n.Id);
                    Line(indent, "for " + i + " = " + Input(n, "First") + ", " + Input(n, "Last") + " do", n.Id);
                    Follow(n, "Body", indent + 1);
                    Line(indent, "end", n.Id);
                    Follow(n, "Completed", indent);
                }
                else if (n.Type == "For Each") {
                    const std::string id = std::to_string(n.Id);
                    Line(indent, "for _k" + id + ", _v" + id + " in ipairs(" + Input(n, "List") + " or {}) do", n.Id);
                    Follow(n, "Body", indent + 1);
                    Line(indent, "end", n.Id);
                    Follow(n, "Completed", indent);
                }
                else if (n.Type == "Do Once") {
                    UsesOnce = true;
                    const std::string id = std::to_string(n.Id);
                    Line(indent, "if not _vs_once[" + id + "] then", n.Id);
                    Line(indent + 1, "_vs_once[" + id + "] = true", n.Id);
                    Follow(n, "Then", indent + 1);
                    Line(indent, "end", n.Id);
                }
                else if (const VSNodeDef* d = VSFindDef(n.Type)) {
                    Line(indent, Fill(n, d->Code), n.Id);
                    Follow(n, "Then", indent);
                }
                ExecStack.pop_back();
            }

            void Emit() {
                Line(0, "-- Generated from " + (Name.empty() ? std::string("a visual script") : Name) + ": edit the graph, not this code");
                for (const VSVariable& v : G.Variables) Line(0, v.Name + " = " + Literal(v.Default, v.Type));
                const size_t helpers = Lines.size();          // the helpers go here once known to be used

                // events grouped by callback, each callback's in order down the canvas
                std::vector<const VSNode*> events;
                for (const VSNode& n : G.Nodes) if (VSKindOf(n) == VSKind::Event) events.push_back(&n);
                std::stable_sort(events.begin(), events.end(), [](const VSNode* a, const VSNode* b) {
                    return a->Pos.y != b->Pos.y ? a->Pos.y < b->Pos.y : a->Pos.x != b->Pos.x ? a->Pos.x < b->Pos.x : a->Id < b->Id;
                });
                std::vector<std::string> callbacks;
                for (const VSNode* e : events) {
                    const std::string cb = VSFindDef(e->Type)->Callback;
                    if (std::find(callbacks.begin(), callbacks.end(), cb) == callbacks.end()) callbacks.push_back(cb);
                }
                for (const std::string& cb : callbacks) {
                    std::string params;
                    for (const VSNode* e : events) if (VSFindDef(e->Type)->Callback == cb) { params = VSFindDef(e->Type)->Params; break; }
                    Line(0, "function " + cb + "(" + params + ")");
                    for (const VSNode* e : events) {
                        const VSNodeDef* d = VSFindDef(e->Type);
                        if (d->Callback != cb) continue;
                        if (e->Type == "Every") UsesEvery = true;
                        Reached.insert(e->Id);
                        if (!d->Guard.empty()) {
                            Line(1, "if " + Fill(*e, d->Guard) + " then", e->Id);
                            Follow(*e, "Then", 2);
                            Line(1, "end", e->Id);
                        }
                        else Follow(*e, "Then", 1);
                    }
                    Line(0, "end");
                }

                // saved variables: an on_save / on_load of them
                std::vector<const VSVariable*> saved;
                for (const VSVariable& v : G.Variables) if (v.Saved) saved.push_back(&v);
                if (!saved.empty()) {
                    std::string t;
                    for (const VSVariable* v : saved) t += (t.empty() ? "" : ", ") + v->Name + " = " + v->Name;
                    Line(0, "function on_save(self) return { " + t + " } end");
                    Line(0, "function on_load(self, d)");
                    for (const VSVariable* v : saved) Line(1, "if d." + v->Name + " ~= nil then " + v->Name + " = d." + v->Name + " end");
                    Line(0, "end");
                }

                std::vector<std::string> h;
                if (UsesOnce) h.push_back("_vs_once = {}");
                if (UsesEvery) {
                    h.push_back("_vs_t = {}");
                    h.push_back("function _vs_every(id, s, dt)");
                    h.push_back("    local t = (_vs_t[id] or 0) + dt");
                    h.push_back("    if s > 0 and t >= s then _vs_t[id] = t - s; return true end");
                    h.push_back("    _vs_t[id] = t");
                    h.push_back("    return false");
                    h.push_back("end");
                }
                Lines.insert(Lines.begin() + (std::ptrdiff_t)helpers, h.begin(), h.end());
                LineNode.insert(LineNode.begin() + (std::ptrdiff_t)helpers, h.size(), 0);

                for (const VSNode& n : G.Nodes) {
                    const VSKind k = VSKindOf(n);
                    if ((k == VSKind::Action || k == VSKind::Flow) && !Reached.count(n.Id)) Warn(n.Id, VSTitle(n) + " never runs (no event leads to it)");
                }
                if (events.empty() && !G.Nodes.empty()) Warn(0, "no event node: nothing runs (start with On Create or On Update)");
            }
        };
    }

    VSCompiled CompileVisualScript(const VSGraph& g, const std::string& name) {
        VSCompiled out;
        Compiler c(g);
        c.Name = name;
        if (c.Prepare()) c.Emit();
        out.Problems = std::move(c.Problems);
        out.Ok = true;
        for (const VSProblem& p : out.Problems) if (!p.Warning) out.Ok = false;
        if (out.Ok) {
            for (const std::string& l : c.Lines) out.Code += l + "\n";
            out.LineNode = std::move(c.LineNode);
        }
        return out;
    }

    std::string VSExplainError(const std::string& message, const std::string& path, const VSGraph& g, const VSCompiled& c) {
        // Lua names the chunk by its path (possibly cut short at the front: "...ripts/x.scriptgraph:12:")
        const std::string file = path.substr(path.find_last_of("/\\") + 1);
        size_t at = message.find(file + ":");
        if (at == std::string::npos) return message;
        at += file.size() + 1;
        int line = 0;
        while (at < message.size() && std::isdigit((unsigned char)message[at])) line = line * 10 + (message[at++] - '0');
        const int node = c.NodeAtLine(line);
        const VSNode* n = node ? g.Find(node) : nullptr;
        if (!n) return message;
        return message + " [node " + std::to_string(node) + ": " + VSTitle(*n) + "]";
    }
}
