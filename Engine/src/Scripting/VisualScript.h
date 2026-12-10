#pragma once
// Visual scripts: node graphs (Assets/**/*.scriptgraph) compiled to Lua and run by the script engine exactly like a .lua
// script on the entity (its own environment, the same callbacks, the whole script API, saves, the debugger).
//
// File format (JSON):
//   { "version": 1,
//     "variables": [ { "name": "speed", "type": "number", "default": 3, "saved": true } ],
//     "nodes": [ { "id": 1, "type": "On Update", "pos": [x, y], "values": { "<input pin>": <constant> }, "data": { ... } } ],
//     "links": [ { "from": [node, "<output pin>"], "to": [node, "<input pin>"] } ],
//     "comment": "..." }
// Pins are named; exec pins (flow) have type "exec". An exec output leads to one exec input (an input may be reached
// from several); a data input takes one link, else its constant in "values", else the pin's default.
// Node "data" holds what a node type needs beyond pins: the variable of Get / Set Variable, the function, argument names
// and result of Call nodes, the field of Get / Set Field, the count of Sequence, the code of Lua nodes.
//
// Compiled: graph variables become the script's globals (initialised at load; "saved" ones are written by an on_save /
// on_load the compiler adds unless the graph has its own On Save / On Load); every event node becomes (part of) its
// callback (two On Update nodes share on_update, run top to bottom); exec chains become statements, data pins
// expressions (pure nodes inlined where used; results of action nodes kept in globals _r<id>).
#include <nlohmann/json.hpp>
#include <glm/glm.hpp>
#include <map>
#include <string>
#include <vector>

namespace Engine {

    enum class VSType : uint8_t { Exec, Any, Number, Bool, String, Vec3, Entity, Table };
    const char* VSTypeName(VSType t);                 // "exec", "any", "number", "bool", "string", "vec3", "entity", "table"
    bool VSTypeFromName(const std::string& s, VSType& out);

    struct VSPin {
        std::string Name;
        VSType Type = VSType::Any;
        nlohmann::json Default;                       // the constant an unlinked input has (null = nil, or "self" for Entity)
    };

    enum class VSKind : uint8_t { Event, Action, Pure, Flow };

    struct VSNode {
        int Id = 0;
        std::string Type;
        glm::vec2 Pos{ 0.0f };
        nlohmann::json Values = nlohmann::json::object();   // input pin -> constant
        nlohmann::json Data = nlohmann::json::object();     // type-specific settings
    };

    struct VSLink {
        int FromNode = 0, ToNode = 0;
        std::string FromPin, ToPin;
        bool operator==(const VSLink& o) const { return FromNode == o.FromNode && ToNode == o.ToNode && FromPin == o.FromPin && ToPin == o.ToPin; }
    };

    struct VSVariable {
        std::string Name;
        VSType Type = VSType::Number;
        nlohmann::json Default;
        bool Saved = true;                            // kept in save games (the generated on_save / on_load)
    };

    struct VSGraph {
        std::vector<VSVariable> Variables;
        std::vector<VSNode> Nodes;
        std::vector<VSLink> Links;
        std::string Comment;

        const VSNode* Find(int id) const;
        VSNode* Find(int id);
        const VSVariable* FindVariable(const std::string& name) const;
        int NextId() const;
        nlohmann::json ToJson() const;
        static bool FromJson(const nlohmann::json& j, VSGraph& out, std::string* error = nullptr);
        static bool Load(const std::string& path, VSGraph& out, std::string* error = nullptr);
    };

    // A node type of the library
    struct VSNodeDef {
        std::string Type, Category, Help;
        VSKind Kind = VSKind::Action;
        std::vector<VSPin> Inputs, Outputs;
        std::string Callback, Params;                 // events: the callback ("on_update") and its parameters ("self, dt")
        std::string Guard;                            // events: a condition the callback checks first ("" = none)
        std::string Code;                             // actions: the statement ({Pin} = an input, {#} = the node id)
        std::map<std::string, std::string> Out;       // data outputs -> expression (pure, events, actions' results)
    };
    const std::vector<VSNodeDef>& VSNodeDefs();
    const VSNodeDef* VSFindDef(const std::string& type);

    // The pins a node has (its type's, or worked out from its data: Call, variables, Sequence, Lua)
    std::vector<VSPin> VSInputs(const VSGraph& g, const VSNode& n);
    std::vector<VSPin> VSOutputs(const VSGraph& g, const VSNode& n);
    VSKind VSKindOf(const VSNode& n);
    std::string VSTitle(const VSNode& n);            // "On Update", "Call audio.play", "Set speed"

    struct VSProblem {
        int Node = 0;                                 // 0 = the graph
        std::string Message;
        bool Warning = false;
    };
    struct VSCompiled {
        bool Ok = false;
        std::string Code;
        std::vector<VSProblem> Problems;              // errors (Ok false) and warnings
        std::vector<int> LineNode;                    // [line - 1] = the node that line came from (0 = none)
        int NodeAtLine(int line) const { return line >= 1 && line <= (int)LineNode.size() ? LineNode[(size_t)line - 1] : 0; }
    };
    // name: shown in the generated code's first line (the file)
    VSCompiled CompileVisualScript(const VSGraph& g, const std::string& name = "");

    // "[script] Scripts/x.scriptgraph:12: ..." -> "...: node 7 (Set speed): ..." (errors name the node, not the generated line)
    std::string VSExplainError(const std::string& message, const std::string& path, const VSGraph& g, const VSCompiled& c);
}
