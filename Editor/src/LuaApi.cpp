#include "LuaApi.h"

#include <imgui.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace {
    bool IsIdent(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }
    bool IsIdentStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; }

    const char* kKeywords[] = { "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if",
        "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while" };
    const char* kLuaGlobals[] = { "print", "pairs", "ipairs", "type", "tostring", "tonumber", "select", "next", "error",
        "assert", "pcall", "xpcall", "rawget", "rawset", "rawequal", "rawlen", "setmetatable", "getmetatable", "unpack",
        "require", "math", "string", "table", "utf8", "coroutine" };

    std::string Lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }
    std::string Trim(const std::string& s) {
        size_t a = 0, b = s.size();
        while (a < b && std::isspace((unsigned char)s[a])) a++;
        while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
        return s.substr(a, b - a);
    }
    // A type token at s[i]: up to a space, or a whole { ... } / fun(...) group
    std::string TakeType(const std::string& s, size_t& i) {
        while (i < s.size() && s[i] == ' ') i++;
        const size_t start = i;
        int depth = 0;
        while (i < s.size()) {
            const char c = s[i];
            if (c == '{' || c == '(' || c == '<') depth++;
            else if (c == '}' || c == ')' || c == '>') depth--;
            else if (c == ' ' && depth <= 0) break;
            i++;
        }
        return s.substr(start, i - start);
    }
    long long Stamp(const std::string& file) {
        std::error_code ec;
        const auto t = std::filesystem::last_write_time(std::filesystem::u8path(file), ec);
        return ec ? 0 : (long long)t.time_since_epoch().count();
    }

    // The dotted expression ending at `end` (exclusive): (name, called) pairs, innermost last; calls with arguments
    // are skipped back over their brackets ("scene.find("x"):" -> scene, find()).
    std::vector<std::pair<std::string, bool>> ChainBefore(const std::string& l, int end) {
        std::vector<std::pair<std::string, bool>> chain;
        int i = end;
        while (true) {
            bool called = false;
            if (i > 0 && (l[i - 1] == ')' || l[i - 1] == '}')) {   // a call: back over its arguments
                const char close = l[i - 1], open = close == ')' ? '(' : '{';
                int depth = 0, k = i - 1;
                for (; k >= 0; k--) {
                    if (l[k] == close) depth++;
                    else if (l[k] == open && --depth == 0) break;
                }
                if (k < 0) return {};
                i = k;
                called = true;
                while (i > 0 && l[i - 1] == ' ') i--;
            }
            int s = i;
            while (s > 0 && IsIdent((unsigned char)l[s - 1])) s--;
            if (s == i || !IsIdentStart((unsigned char)l[s])) return {};
            chain.insert(chain.begin(), { l.substr((size_t)s, (size_t)(i - s)), called });
            if (s > 0 && (l[s - 1] == '.' || l[s - 1] == ':') && !(s > 1 && l[s - 2] == '.')) { i = s - 1; continue; }
            return chain;
        }
    }
}

std::string LuaApi::Item::Signature() const {
    if (K == Kind::Field || K == Kind::Global) return Name + (Type.empty() ? "" : ": " + Type);
    if (K == Kind::Table || K == Kind::Keyword || K == Kind::Word) return Name;
    std::string s = (Owner.empty() ? "" : Owner + (K == Kind::Method ? ":" : ".")) + Name + "(";
    for (size_t i = 0; i < Params.size(); i++) {
        if (i) s += ", ";
        s += Params[i].Name == "..." ? "..." : Params[i].Name + (Params[i].Optional ? "?" : "") + ": " + Params[i].Type;
    }
    s += ")";
    if (!Type.empty()) s += " -> " + Type;
    return s;
}

bool LuaApi::Load(const std::string& file) {
    std::ifstream in(std::filesystem::u8path(file), std::ios::binary);
    if (!in) return false;
    m_Owners.clear();
    m_Globals.clear();
    m_Stamp = Stamp(file);

    std::vector<std::string> doc;
    std::vector<Param> params;
    std::string ret, cls, pendingType;
    std::string line;
    auto reset = [&] { doc.clear(); params.clear(); ret.clear(); pendingType.clear(); };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("---@", 0) == 0) {
            const std::string tag = line.substr(4);
            if (tag.rfind("param ", 0) == 0) {
                size_t i = 6;
                while (i < tag.size() && tag[i] == ' ') i++;
                size_t e = i;
                while (e < tag.size() && tag[e] != ' ') e++;
                Param p;
                p.Name = tag.substr(i, e - i);
                if (!p.Name.empty() && p.Name.back() == '?') { p.Optional = true; p.Name.pop_back(); }
                p.Type = TakeType(tag, e);
                p.Doc = Trim(tag.substr(std::min(e, tag.size())));
                params.push_back(p);
            }
            else if (tag.rfind("return ", 0) == 0) { size_t i = 7; ret = TakeType(tag, i); }
            else if (tag.rfind("type ", 0) == 0) { size_t i = 5; pendingType = TakeType(tag, i); }
            else if (tag.rfind("class ", 0) == 0) {
                cls = Trim(tag.substr(6));
                if (cls.rfind("mdb.", 0) == 0) cls = cls.substr(4);
                m_Owners[cls];
                if (!doc.empty()) {   // the class's own docs: kept for hovering its name
                    Item it; it.Name = cls; it.K = Item::Kind::Table; it.Type = cls; it.Doc = doc;
                    m_Globals.push_back(it);
                }
                doc.clear();
            }
            else if (tag.rfind("field ", 0) == 0) {
                size_t i = 6;
                while (i < tag.size() && tag[i] == ' ') i++;
                size_t e = i;
                while (e < tag.size() && tag[e] != ' ') e++;
                Item f;
                f.Name = tag.substr(i, e - i);
                f.Owner = cls;
                f.K = Item::Kind::Field;
                f.Type = TakeType(tag, e);
                const std::string d = Trim(tag.substr(std::min(e, tag.size())));
                if (!d.empty()) f.Doc.push_back(d);
                if (!cls.empty()) m_Owners[cls].push_back(f);
            }
            continue;
        }
        if (line.rfind("--- ", 0) == 0) { doc.push_back(line.substr(4)); continue; }
        if (line.rfind("function ", 0) == 0) {
            const size_t open = line.find('(');
            if (open == std::string::npos) { reset(); continue; }
            const std::string full = Trim(line.substr(9, open - 9));
            Item it;
            it.Doc = doc;
            it.Params = params;
            it.Type = ret;
            const size_t sep = full.find_first_of(".:");
            if (sep == std::string::npos) {
                it.Name = full;
                it.K = full.rfind("on_", 0) == 0 ? Item::Kind::Callback : Item::Kind::Function;
                if (it.K == Item::Kind::Callback && !it.Params.empty() && it.Params[0].Name == "self") it.Params.erase(it.Params.begin());
                m_Globals.push_back(it);
            }
            else {
                it.Owner = full.substr(0, sep);
                it.Name = full.substr(sep + 1);
                it.K = full[sep] == ':' ? Item::Kind::Method : Item::Kind::Function;
                m_Owners[it.Owner].push_back(it);
            }
            reset();
            continue;
        }
        // "name = {}" at the top: a global table (or game / shared with a ---@type)
        const size_t eq = line.find(" = {}");
        if (eq != std::string::npos && eq > 0 && IsIdentStart((unsigned char)line[0]) && line.find_first_of(" .:") == eq) {
            Item it;
            it.Name = line.substr(0, eq);
            it.Doc = doc;
            if (!pendingType.empty() && pendingType != it.Name) { it.K = Item::Kind::Global; it.Type = pendingType; }
            else { it.K = Item::Kind::Table; it.Type = it.Name; }
            // replace the class-doc entry of the same name
            m_Globals.erase(std::remove_if(m_Globals.begin(), m_Globals.end(), [&](const Item& g) { return g.Name == it.Name && g.K == Item::Kind::Table; }), m_Globals.end());
            if (it.Doc.empty() && it.K == Item::Kind::Table) {
                // the doc above "---@class" came first; keep it if there was one
            }
            m_Globals.push_back(it);
        }
        if (line.rfind("local ", 0) != 0) reset();
        else { doc.clear(); params.clear(); ret.clear(); }
    }
    for (auto& [owner, items] : m_Owners)
        std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.Name < b.Name; });
    return true;
}

void LuaApi::Refresh(const std::string& file) {
    const double now = ImGui::GetTime();
    if (Loaded() && now - m_LastCheck < 2.0) return;
    m_LastCheck = now;
    const long long s = Stamp(file);
    if (s != 0 && s != m_Stamp) Load(file);
}

const std::vector<LuaApi::Item>* LuaApi::Members(const std::string& owner) const {
    const auto it = m_Owners.find(owner);
    return it == m_Owners.end() ? nullptr : &it->second;
}

const LuaApi::Item* LuaApi::Member(const std::string& owner, const std::string& name) const {
    if (const auto* list = Members(owner))
        for (const Item& it : *list) if (it.Name == name) return &it;
    return nullptr;
}

std::string LuaApi::Resolve(const std::vector<std::pair<std::string, bool>>& chain) const {
    if (chain.empty()) return std::string();
    std::string owner;
    const std::string& first = chain[0].first;
    if (first == "self" || first == "other" || first == "e" || first == "ent" || first == "entity") owner = "Entity";
    for (const Item& g : m_Globals)
        if (g.Name == first) {
            if (g.K == Item::Kind::Table) owner = g.Type;
            else if (g.K == Item::Kind::Function && chain[0].second) owner = g.Type;
            break;
        }
    if (owner.empty() && !m_Locals.empty()) {
        const auto it = m_Locals.find(first);
        if (it != m_Locals.end()) owner = it->second;
    }
    for (size_t i = 1; i < chain.size() && !owner.empty(); i++) {
        const Item* m = Member(owner, chain[i].first);
        if (!m) return std::string();
        std::string t = m->Type;
        if (!t.empty() && t.back() == '?') t.pop_back();
        owner = m_Owners.count(t) ? t : std::string();
    }
    return owner;
}

void LuaApi::ScanLocals(const std::vector<std::string>& lines, int upTo) const {
    // "local x = <expr>" lines above the caret whose expression resolves to a class: x has that type (last one wins)
    m_Locals.clear();
    for (int i = 0; i < upTo && i < (int)lines.size(); i++) {
        const std::string& l = lines[i];
        size_t p = l.find("local ");
        if (p == std::string::npos) continue;
        p += 6;
        while (p < l.size() && l[p] == ' ') p++;
        size_t e = p;
        while (e < l.size() && IsIdent((unsigned char)l[e])) e++;
        if (e == p) continue;
        const std::string name = l.substr(p, e - p);
        size_t q = e;
        while (q < l.size() && l[q] == ' ') q++;
        if (q >= l.size() || l[q] != '=' || (q + 1 < l.size() && l[q + 1] == '=')) continue;
        // the expression: up to the end of the line (or an "or" / "and" / comment)
        std::string expr = Trim(l.substr(q + 1));
        for (const char* stop : { " or ", " and ", "--" }) { const size_t s = expr.find(stop); if (s != std::string::npos) expr = Trim(expr.substr(0, s)); }
        const auto chain = ChainBefore(expr, (int)expr.size());
        if (chain.empty()) continue;
        // the last element is what the expression gives: resolve all but it, then its type
        std::string owner;
        if (chain.size() == 1) {
            for (const Item& g : m_Globals) if (g.Name == chain[0].first && g.K == Item::Kind::Table) owner = g.Type;
            if (owner.empty() && chain[0].first == "vec3" && chain[0].second) owner = "vec3";
        }
        else {
            const std::vector<std::pair<std::string, bool>> head(chain.begin(), chain.end() - 1);
            const std::string base = Resolve(head);
            if (const Item* m = base.empty() ? nullptr : Member(base, chain.back().first)) {
                std::string t = m->Type;
                if (!t.empty() && t.back() == '?') t.pop_back();
                if (m_Owners.count(t)) owner = t;
            }
        }
        if (!owner.empty()) m_Locals[name] = owner;
        else m_Locals.erase(name);
    }
}

CodeEditor::CompletionList LuaApi::Complete(const std::string& l, int col, bool explicitAsk, const std::vector<std::string>& lines) const {
    CodeEditor::CompletionList out;
    col = std::clamp(col, 0, (int)l.size());
    int start = col;
    while (start > 0 && IsIdent((unsigned char)l[start - 1])) start--;
    out.StartCol = start;
    const std::string prefix = l.substr((size_t)start, (size_t)(col - start));
    if (!prefix.empty() && std::isdigit((unsigned char)prefix[0])) return out;
    const std::string low = Lower(prefix);
    auto matches = [&](const std::string& name) { return low.empty() || Lower(name).rfind(low, 0) == 0; };
    auto add = [&](const std::string& label, const std::string& detail, const std::vector<std::string>& doc, int kind, const std::string& insert = std::string()) {
        out.Items.push_back({ label, detail, insert, doc, kind });
    };
    auto kindOf = [](Item::Kind k) {
        switch (k) {
        case Item::Kind::Field: case Item::Kind::Global: return 1;
        case Item::Kind::Table: return 2;
        case Item::Kind::Keyword: return 3;
        case Item::Kind::Word: return 4;
        default: return 0;
        }
    };

    // the caret's line number, for locals above it
    int lineNo = 0;
    for (int i = 0; i < (int)lines.size(); i++) if (&lines[i] == &l) { lineNo = i; break; }
    ScanLocals(lines, lineNo);

    const char sep = start > 0 ? l[start - 1] : 0;
    if ((sep == '.' || sep == ':') && !(start > 1 && l[start - 2] == '.')) {
        const auto chain = ChainBefore(l, start - 1);
        const std::string owner = Resolve(chain);
        if (owner.empty()) return out;
        if (const auto* list = Members(owner)) {
            const bool instance = !m_Owners.empty() && std::none_of(m_Globals.begin(), m_Globals.end(), [&](const Item& g) { return g.K == Item::Kind::Table && g.Type == owner && g.Name == owner && owner != "vec3"; });
            for (const Item& it : *list) {
                if (sep == ':' && it.K == Item::Kind::Field) continue;
                if (sep == '.' && instance && it.K == Item::Kind::Method && it.Name == prefix) continue;
                if (!matches(it.Name)) continue;
                add(it.Name, it.Signature(), it.Doc, kindOf(it.K));
            }
        }
        return out;
    }
    if (prefix.empty() && !explicitAsk) return out;

    // after "function " at a line's start: the callbacks with their parameters
    const std::string before = Trim(l.substr(0, (size_t)start));
    if (before == "function") {
        for (const Item& g : m_Globals) {
            if (g.K != Item::Kind::Callback || !matches(g.Name)) continue;
            std::string args = "self";
            for (const Param& p : g.Params) args += ", " + p.Name;
            add(g.Name, g.Signature(), g.Doc, 0, g.Name + "(" + args + ")");
        }
        if (!out.Items.empty()) return out;
    }

    std::set<std::string> seen;
    for (const Item& g : m_Globals) {
        if (g.K == Item::Kind::Callback || !matches(g.Name) || !seen.insert(g.Name).second) continue;
        add(g.Name, g.K == Item::Kind::Table ? std::string("table") : g.Signature(), g.Doc, kindOf(g.K));
    }
    for (const char* k : kKeywords) if (matches(k) && seen.insert(k).second) add(k, "keyword", {}, 3);
    for (const char* k : kLuaGlobals) if (matches(k) && seen.insert(k).second) add(k, "Lua", {}, 2);
    // names used in this script (locals, functions, fields)
    std::vector<std::string> words;
    for (int i = 0; i < (int)lines.size(); i++) {
        const std::string& s = lines[i];
        for (size_t a = 0; a < s.size();) {
            if (s[a] == '-' && a + 1 < s.size() && s[a + 1] == '-') break;   // the rest is a comment
            if (s[a] == '"' || s[a] == '\'') { const char q = s[a++]; while (a < s.size() && s[a] != q) { if (s[a] == '\\') a++; a++; } a++; continue; }
            if (!IsIdentStart((unsigned char)s[a]) || (a > 0 && IsIdent((unsigned char)s[a - 1]))) { a++; continue; }
            size_t b = a;
            while (b < s.size() && IsIdent((unsigned char)s[b])) b++;
            const std::string w = s.substr(a, b - a);
            const bool atCaret = i == lineNo && (int)a == start;
            if (!atCaret && w.size() >= 2 && matches(w) && w != prefix && seen.insert(w).second) words.push_back(w);
            a = b;
        }
    }
    std::sort(words.begin(), words.end());
    for (const std::string& w : words) add(w, "", {}, 4);

    // case-sensitive prefix matches first, then the API, then the rest; alphabetical within
    std::stable_sort(out.Items.begin(), out.Items.end(), [&](const CodeEditor::Completion& a, const CodeEditor::Completion& b) {
        const bool ea = a.Label.rfind(prefix, 0) == 0, eb = b.Label.rfind(prefix, 0) == 0;
        if (ea != eb) return ea;
        const int ga = a.Kind == 4 ? 2 : (a.Kind == 3 ? 1 : 0), gb = b.Kind == 4 ? 2 : (b.Kind == 3 ? 1 : 0);
        if (ga != gb) return ga < gb;
        return Lower(a.Label) < Lower(b.Label);
    });
    if (out.Items.size() > 200) out.Items.resize(200);
    return out;
}

CodeEditor::Signature LuaApi::SignatureAt(const std::string& l, int col) const {
    CodeEditor::Signature sig;
    col = std::clamp(col, 0, (int)l.size());
    // the innermost unclosed '(' (or '{' straight after a name: e:add_mesh{ ... }) before the caret
    int arg = 0;
    bool inString = false;
    char quote = 0;
    struct Open { int At; char C; int Args; };
    std::vector<Open> stack;
    for (int i = 0; i < col; i++) {
        const char c = l[i];
        if (inString) { if (c == '\\') i++; else if (c == quote) inString = false; continue; }
        if (c == '"' || c == '\'') { inString = true; quote = c; continue; }
        if (c == '-' && i + 1 < col && l[i + 1] == '-') return sig;   // in a comment
        if (c == '(' || c == '{' || c == '[') stack.push_back({ i, c, 0 });
        else if ((c == ')' || c == '}' || c == ']') && !stack.empty()) stack.pop_back();
        else if (c == ',' && !stack.empty()) stack.back().Args++;
    }
    for (int s = (int)stack.size() - 1; s >= 0; s--) {
        const Open& o = stack[s];
        if (o.C == '[') return sig;
        int nameEnd = o.At;
        while (nameEnd > 0 && l[nameEnd - 1] == ' ' && o.C == '(') nameEnd--;
        const auto chain = ChainBefore(l, nameEnd);
        if (chain.empty()) { if (o.C == '{') continue; return sig; }
        const Item* fn = nullptr;
        if (chain.size() == 1) {
            for (const Item& g : m_Globals) if (g.Name == chain[0].first && (g.K == Item::Kind::Function || g.K == Item::Kind::Callback)) fn = &g;
        }
        else {
            const std::vector<std::pair<std::string, bool>> head(chain.begin(), chain.end() - 1);
            const std::string owner = Resolve(head);
            if (!owner.empty()) fn = Member(owner, chain.back().first);
        }
        if (!fn || fn->K == Item::Kind::Field) { if (o.C == '{') continue; return sig; }
        arg = o.C == '{' ? 0 : o.Args;
        sig.Text = fn->Name + "(";
        for (size_t i = 0; i < fn->Params.size(); i++) {
            if (i) sig.Text += ", ";
            const Param& p = fn->Params[i];
            const std::string t = p.Name == "..." ? "..." : p.Name + (p.Optional ? "?" : "") + ": " + p.Type;
            if ((int)i == arg || (p.Name == "..." && arg >= (int)i)) { sig.HiStart = (int)sig.Text.size(); sig.HiEnd = sig.HiStart + (int)t.size(); }
            sig.Text += t;
        }
        sig.Text += ")";
        if (!fn->Type.empty()) sig.Text += " -> " + fn->Type;
        for (size_t i = 0; i < fn->Doc.size() && i < 6; i++) sig.Doc.push_back(fn->Doc[i]);
        if (arg < (int)fn->Params.size() && !fn->Params[arg].Doc.empty()) sig.Doc.insert(sig.Doc.begin(), fn->Params[arg].Name + ": " + fn->Params[arg].Doc);
        break;
    }
    return sig;
}

const LuaApi::Item* LuaApi::Lookup(const std::string& dotted) const {
    std::vector<std::pair<std::string, bool>> chain;
    std::stringstream ss(dotted);
    std::string part;
    while (std::getline(ss, part, '.')) { if (part.empty()) return nullptr; chain.push_back({ part, false }); }
    if (chain.empty()) return nullptr;
    if (chain.size() == 1) {
        for (const Item& g : m_Globals) if (g.Name == chain[0].first) return &g;
        return nullptr;
    }
    const std::vector<std::pair<std::string, bool>> head(chain.begin(), chain.end() - 1);
    const std::string owner = Resolve(head);
    return owner.empty() ? nullptr : Member(owner, chain.back().first);
}

std::string LuaApi::HoverText(const std::string& dotted) const {
    const Item* it = Lookup(dotted);
    if (!it) return std::string();
    std::string s = it->Signature();
    for (size_t i = 0; i < it->Doc.size() && i < 10; i++) s += "\n" + it->Doc[i];
    return s;
}
