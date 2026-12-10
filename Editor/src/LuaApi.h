#pragma once
// The engine's script API for the Script Editor's completion, signature help and hover docs: read from the Lua
// language server definitions EngineAssets/Scripts/Types/mdb_api.lua (Tools/generate_lua_api.ps1), the same file
// VS Code uses through .luarc.json. Owners are the global tables (scene, ui ...) and classes (Entity, Mesh, vec3 ...).
#include "CodeEditor.h"
#include <map>
#include <string>
#include <vector>

class LuaApi {
public:
    struct Param { std::string Name, Type, Doc; bool Optional = false; };
    struct Item {
        enum class Kind { Function, Method, Field, Table, Global, Callback, Keyword, Word };
        std::string Name, Owner;             // owner "" = a global
        Kind K = Kind::Function;
        std::string Type;                    // a field's type, a function's return type
        std::vector<Param> Params;
        std::vector<std::string> Doc;
        std::string Signature() const;       // "spawn(name: string, pos?: vec3) -> Entity"
    };

    bool Load(const std::string& file);      // false if it can't be read (completion offers keywords and words only)
    // Re-reads the file if it changed (checked at most every 2 s)
    void Refresh(const std::string& file);
    bool Loaded() const { return !m_Owners.empty(); }
    // Every owner (tables such as scene, classes such as Entity) and its members (the Visual Script Editor lists them)
    const std::map<std::string, std::vector<Item>>& Owners() const { return m_Owners; }

    // What to offer at the caret: line = the caret's line, col = the caret's byte offset; explicitAsk = Ctrl+Space
    CodeEditor::CompletionList Complete(const std::string& line, int col, bool explicitAsk, const std::vector<std::string>& lines) const;
    // The call the caret is inside: its signature with the current argument marked; Text "" = none
    CodeEditor::Signature SignatureAt(const std::string& line, int col) const;
    // A dotted name ("scene.spawn", "self.position") as the API knows it, or null
    const Item* Lookup(const std::string& dotted) const;
    std::string HoverText(const std::string& dotted) const;   // signature + docs, "" if unknown

private:
    const std::vector<Item>* Members(const std::string& owner) const;
    const Item* Member(const std::string& owner, const std::string& name) const;
    // The owner the expression before a '.' / ':' evaluates to ("Entity", "scene", ...), "" if unknown
    std::string Resolve(const std::vector<std::pair<std::string, bool>>& chain) const;
    void ScanLocals(const std::vector<std::string>& lines, int upTo) const;   // "local x = scene.find(..)" -> x: Entity

    std::map<std::string, std::vector<Item>> m_Owners;   // owner -> members (functions, methods, fields)
    std::vector<Item> m_Globals;                          // tables, callbacks, log, vec3, game, shared
    mutable std::map<std::string, std::string> m_Locals;   // local name -> class, for the line being completed
    long long m_Stamp = 0;
    double m_LastCheck = -10.0;
};
