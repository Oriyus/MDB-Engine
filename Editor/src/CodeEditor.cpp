#include "CodeEditor.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace {
    constexpr int kTab = 4;

    bool IsCont(unsigned char c) { return (c & 0xC0) == 0x80; }
    bool IsWordByte(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

    // One code point from UTF-8 at s[i] (advances i); bad bytes count as one
    unsigned Decode(const std::string& s, size_t& i) {
        const unsigned char c = (unsigned char)s[i];
        int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : 0;
        unsigned cp = n == 0 ? c : n == 1 ? (c & 0x1F) : n == 2 ? (c & 0x0F) : (c & 0x07);
        i++;
        for (int k = 0; k < n && i < s.size() && IsCont((unsigned char)s[i]); k++, i++) cp = (cp << 6) | ((unsigned char)s[i] & 0x3F);
        return cp;
    }
    std::string Encode(unsigned cp) {
        std::string o;
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
        else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
        return o;
    }
    std::string Trim(const std::string& s) {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
        return s.substr(a, b - a);
    }
    std::string Leading(const std::string& s) {
        size_t a = 0;
        while (a < s.size() && (s[a] == ' ' || s[a] == '\t')) a++;
        return s.substr(0, a);
    }
    int IndentWidth(const std::string& ws) {
        int w = 0;
        for (char c : ws) w = c == '\t' ? (w / kTab + 1) * kTab : w + 1;
        return w;
    }
    bool EndsWithWord(const std::string& s, const char* w) {
        const size_t n = std::strlen(w);
        return s.size() >= n && s.compare(s.size() - n, n, w) == 0 && (s.size() == n || !IsWordByte((unsigned char)s[s.size() - n - 1]));
    }
    bool HasWord(const std::string& s, const char* w) {
        const size_t n = std::strlen(w);
        for (size_t at = s.find(w); at != std::string::npos; at = s.find(w, at + 1))
            if ((at == 0 || !IsWordByte((unsigned char)s[at - 1])) && (at + n >= s.size() || !IsWordByte((unsigned char)s[at + n]))) return true;
        return false;
    }
    // Does this line (code before the caret, comments cut) open a block the next line goes inside?
    bool Opens(std::string s) {
        if (size_t c = s.find("--"); c != std::string::npos) s = s.substr(0, c);
        s = Trim(s);
        if (s.empty() || EndsWithWord(s, "end")) return false;
        if (EndsWithWord(s, "then") || EndsWithWord(s, "do") || EndsWithWord(s, "else") || EndsWithWord(s, "repeat")) return true;
        const char last = s.back();
        if (last == '{' || last == '(') return true;
        return last == ')' && HasWord(s, "function");
    }

    const char* kControl[] = { "if", "then", "else", "elseif", "end", "for", "in", "do", "while", "repeat", "until", "return", "break", "goto" };
    const char* kKeyword[] = { "local", "function", "and", "or", "not" };
    const char* kConstant[] = { "nil", "true", "false" };
    const char* kBuiltin[] = { "print", "pairs", "ipairs", "next", "type", "tostring", "tonumber", "error", "assert", "pcall", "xpcall",
        "select", "setmetatable", "getmetatable", "rawget", "rawset", "rawequal", "rawlen", "require", "unpack", "math", "string",
        "table", "coroutine", "utf8", "os", "io", "_G", "_ENV", "collectgarbage", "load" };
    template <size_t N> bool In(const char* (&list)[N], const std::string& w) {
        for (const char* k : list) if (w == k) return true;
        return false;
    }

    ImU32 Color(CodeEditor::Tok t) {
        switch (t) {
        case CodeEditor::Tok::Keyword:  return IM_COL32(86, 156, 214, 255);
        case CodeEditor::Tok::Control:  return IM_COL32(197, 134, 192, 255);
        case CodeEditor::Tok::Constant: return IM_COL32(86, 156, 214, 255);
        case CodeEditor::Tok::String:   return IM_COL32(206, 145, 120, 255);
        case CodeEditor::Tok::Number:   return IM_COL32(181, 206, 168, 255);
        case CodeEditor::Tok::Comment:  return IM_COL32(106, 153, 85, 255);
        case CodeEditor::Tok::Builtin:  return IM_COL32(220, 220, 170, 255);
        case CodeEditor::Tok::Engine:   return IM_COL32(78, 201, 176, 255);
        case CodeEditor::Tok::Self:     return IM_COL32(86, 156, 214, 255);
        case CodeEditor::Tok::Function: return IM_COL32(220, 220, 170, 255);
        case CodeEditor::Tok::Field:    return IM_COL32(156, 220, 254, 255);
        default:                        return IM_COL32(212, 212, 212, 255);
        }
    }
}

std::vector<std::string>& CodeEditor::EngineNames() {
    static std::vector<std::string> names = { "accessibility", "audio", "behavior", "crash", "data", "db", "debugger", "decal",
        "events", "fog", "foliage", "game", "input", "level", "lightmaps", "loc", "log", "markers", "material", "minimap", "music",
        "nav", "net", "prefab", "prefs", "profiler", "quest", "replay", "saves", "scene", "sequence", "shared", "stream",
        "subtitles", "terrain", "ui", "vec3", "video", "water", "journal", "dialogue", "worldmap" };
    return names;
}

// ---------------------------------------------------------------- colours

void CodeEditor::Highlight(const std::string& line, int& state, std::vector<Span>& out) {
    out.clear();
    const size_t n = line.size();
    auto push = [&](size_t a, size_t b, Tok k) { if (b > a) out.push_back({ (int)a, (int)b, k }); };
    auto openLevel = [&](size_t p) -> int {   // "[[", "[=[", ... at p: its level, else -1
        if (p >= n || line[p] != '[') return -1;
        size_t q = p + 1;
        int lv = 0;
        while (q < n && line[q] == '=') { lv++; q++; }
        return q < n && line[q] == '[' ? lv : -1;
    };
    auto closeAt = [&](size_t from, int lv) -> size_t {
        const std::string close = "]" + std::string((size_t)lv, '=') + "]";
        const size_t f = line.find(close, from);
        return f == std::string::npos ? std::string::npos : f + close.size();
    };
    size_t i = 0;
    if (state != 0) {                            // inside a long comment / string from the line before
        const bool comment = state > 0;
        const int lv = (comment ? state : -state) - 1;
        const size_t e = closeAt(0, lv);
        if (e == std::string::npos) { push(0, n, comment ? Tok::Comment : Tok::String); return; }
        push(0, e, comment ? Tok::Comment : Tok::String);
        i = e;
        state = 0;
    }
    char lastPunct = 0;                          // the punctuation right before a word ('.' / ':' = a field)
    bool afterFunction = false;
    while (i < n) {
        const unsigned char c = (unsigned char)line[i];
        if (c == ' ' || c == '\t') { i++; continue; }
        if (c == '-' && i + 1 < n && line[i + 1] == '-') {
            const int lv = openLevel(i + 2);
            if (lv >= 0) {
                const size_t e = closeAt(i + 2 + lv + 2, lv);
                if (e == std::string::npos) { push(i, n, Tok::Comment); state = 1 + lv; return; }
                push(i, e, Tok::Comment);
                i = e;
                continue;
            }
            push(i, n, Tok::Comment);
            return;
        }
        if (c == '"' || c == '\'') {
            size_t j = i + 1;
            while (j < n && line[j] != (char)c) { if (line[j] == '\\') j++; j++; }
            j = std::min(j + 1, n);
            push(i, j, Tok::String);
            i = j; lastPunct = 0;
            continue;
        }
        if (c == '[') {
            const int lv = openLevel(i);
            if (lv >= 0) {
                const size_t e = closeAt(i + lv + 2, lv);
                if (e == std::string::npos) { push(i, n, Tok::String); state = -(1 + lv); return; }
                push(i, e, Tok::String);
                i = e; lastPunct = 0;
                continue;
            }
        }
        if (std::isdigit(c) || (c == '.' && i + 1 < n && std::isdigit((unsigned char)line[i + 1]) && lastPunct != '.')) {
            size_t j = i;
            if (c == '0' && j + 1 < n && (line[j + 1] == 'x' || line[j + 1] == 'X')) {
                j += 2;
                while (j < n && (std::isxdigit((unsigned char)line[j]) || line[j] == '.')) j++;
            }
            else {
                while (j < n && (std::isdigit((unsigned char)line[j]) || line[j] == '.')) j++;
                if (j < n && (line[j] == 'e' || line[j] == 'E')) {
                    j++;
                    if (j < n && (line[j] == '+' || line[j] == '-')) j++;
                    while (j < n && std::isdigit((unsigned char)line[j])) j++;
                }
            }
            push(i, j, Tok::Number);
            i = j; lastPunct = 0;
            continue;
        }
        if (IsWordByte(c)) {
            size_t j = i;
            while (j < n && IsWordByte((unsigned char)line[j])) j++;
            const std::string w = line.substr(i, j - i);
            size_t k = j;
            while (k < n && (line[k] == ' ' || line[k] == '\t')) k++;
            const char next = k < n ? line[k] : 0;
            const bool call = next == '(' || next == '{' || next == '"' || next == '\'';
            Tok kind = Tok::Text;
            if (lastPunct == '.' || lastPunct == ':') kind = call ? Tok::Function : Tok::Field;
            else if (In(kControl, w)) kind = Tok::Control;
            else if (In(kKeyword, w)) kind = Tok::Keyword;
            else if (In(kConstant, w)) kind = Tok::Constant;
            else if (w == "self") kind = Tok::Self;
            else if (std::find(EngineNames().begin(), EngineNames().end(), w) != EngineNames().end()) kind = Tok::Engine;
            else if (In(kBuiltin, w)) kind = Tok::Builtin;
            else if (call) kind = Tok::Function;
            if (afterFunction && kind != Tok::Keyword) {   // function a.b:c(...): the last name is the function's
                if (next == '.' || next == ':') { if (kind == Tok::Function) kind = Tok::Text; }
                else { kind = Tok::Function; afterFunction = false; }
            }
            if (w == "function") afterFunction = true;
            else if (next == '(' ) afterFunction = false;
            push(i, j, kind);
            i = j; lastPunct = 0;
            continue;
        }
        if (c == '.' && i + 1 < n && line[i + 1] == '.') { i += 2; lastPunct = 0; continue; }   // .. joins strings
        lastPunct = (char)c;
        if (c == '(' || c == '=') afterFunction = false;
        i++;
    }
}

void CodeEditor::Recolor() {
    m_LineState.resize(m_Lines.size());
    m_Spans.resize(m_Lines.size());
    int state = 0;
    m_MaxWidth = 0.0f;
    for (size_t i = 0; i < m_Lines.size(); i++) {
        m_LineState[i] = state;
        Highlight(m_Lines[i], state, m_Spans[i]);
        m_MaxWidth = std::max(m_MaxWidth, (float)IndentWidth(m_Lines[i]) * m_CharW);   // (tabs widen; close enough for the scroll range)
        m_MaxWidth = std::max(m_MaxWidth, (float)m_Lines[i].size() * m_CharW);
    }
}

// ---------------------------------------------------------------- text

void CodeEditor::SetText(const std::string& text) {
    m_Crlf = text.find("\r\n") != std::string::npos;
    m_Lines.clear();
    size_t start = 0;
    while (true) {
        const size_t e = text.find('\n', start);
        std::string l = text.substr(start, e == std::string::npos ? std::string::npos : e - start);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (e == std::string::npos) { m_Lines.push_back(l); break; }   // (after a last newline: an empty line, as editors show it)
        m_Lines.push_back(l);
        start = e + 1;
    }
    if (m_Lines.empty()) m_Lines.push_back(std::string());
    m_Undo.clear(); m_Redo.clear();
    m_Caret = m_Anchor = Clamp(m_Caret);
    m_Revision = m_SavedRevision = ++m_RevCounter;
    Recolor();
}

std::string CodeEditor::Text() const {
    const char* nl = m_Crlf ? "\r\n" : "\n";
    std::string out;
    for (size_t i = 0; i < m_Lines.size(); i++) {
        out += m_Lines[i];
        if (i + 1 < m_Lines.size()) out += nl;
    }
    return out;
}

CodeEditor::Pos CodeEditor::Clamp(Pos p) const {
    p.Line = std::clamp(p.Line, 0, (int)m_Lines.size() - 1);
    const std::string& l = m_Lines[p.Line];
    p.Col = std::clamp(p.Col, 0, (int)l.size());
    while (p.Col > 0 && p.Col < (int)l.size() && IsCont((unsigned char)l[p.Col])) p.Col--;
    return p;
}

int CodeEditor::NextCol(int line, int col) const {
    const std::string& l = m_Lines[line];
    if (col >= (int)l.size()) return (int)l.size();
    col++;
    while (col < (int)l.size() && IsCont((unsigned char)l[col])) col++;
    return col;
}

int CodeEditor::PrevCol(int line, int col) const {
    const std::string& l = m_Lines[line];
    if (col <= 0) return 0;
    col--;
    while (col > 0 && IsCont((unsigned char)l[col])) col--;
    return col;
}

float CodeEditor::XOf(int line, int col) const {
    const std::string& l = m_Lines[line];
    float x = 0.0f;
    const float tabW = m_CharW * kTab;
    for (size_t i = 0; i < l.size() && (int)i < col;) {
        const unsigned cp = Decode(l, i);
        if (cp == '\t') x = (std::floor(x / tabW + 0.001f) + 1.0f) * tabW;
        else x += m_Font ? m_Font->GetCharAdvance((ImWchar)(cp < 0x10000 ? cp : '?')) * m_Scale : m_CharW;
    }
    return x;
}

int CodeEditor::ColAt(int line, float x) const {
    const std::string& l = m_Lines[line];
    float at = 0.0f;
    const float tabW = m_CharW * kTab;
    for (size_t i = 0; i < l.size();) {
        const size_t start = i;
        const unsigned cp = Decode(l, i);
        const float next = cp == '\t' ? (std::floor(at / tabW + 0.001f) + 1.0f) * tabW
                                      : at + (m_Font ? m_Font->GetCharAdvance((ImWchar)(cp < 0x10000 ? cp : '?')) * m_Scale : m_CharW);
        if (x < (at + next) * 0.5f) return (int)start;
        at = next;
    }
    return (int)l.size();
}

CodeEditor::Pos CodeEditor::WordLeft(Pos p) const {
    if (p.Col == 0) return p.Line > 0 ? Pos{ p.Line - 1, (int)m_Lines[p.Line - 1].size() } : p;
    const std::string& l = m_Lines[p.Line];
    int c = p.Col;
    while (c > 0 && (l[c - 1] == ' ' || l[c - 1] == '\t')) c--;
    if (c > 0 && IsWordByte((unsigned char)l[c - 1])) { while (c > 0 && IsWordByte((unsigned char)l[c - 1])) c--; }
    else if (c > 0) c = PrevCol(p.Line, c);
    return { p.Line, c };
}

CodeEditor::Pos CodeEditor::WordRight(Pos p) const {
    const std::string& l = m_Lines[p.Line];
    if (p.Col >= (int)l.size()) return p.Line + 1 < (int)m_Lines.size() ? Pos{ p.Line + 1, 0 } : p;
    int c = p.Col;
    if (IsWordByte((unsigned char)l[c])) { while (c < (int)l.size() && IsWordByte((unsigned char)l[c])) c++; }
    else c = NextCol(p.Line, c);
    while (c < (int)l.size() && (l[c] == ' ' || l[c] == '\t')) c++;
    return { p.Line, c };
}

std::pair<CodeEditor::Pos, CodeEditor::Pos> CodeEditor::WordAt(Pos p) const {
    const std::string& l = m_Lines[p.Line];
    int a = p.Col, b = p.Col;
    if (a < (int)l.size() && IsWordByte((unsigned char)l[a])) {
        while (a > 0 && IsWordByte((unsigned char)l[a - 1])) a--;
        while (b < (int)l.size() && IsWordByte((unsigned char)l[b])) b++;
    }
    else b = NextCol(p.Line, b);
    return { { p.Line, a }, { p.Line, b } };
}

// ---------------------------------------------------------------- editing

void CodeEditor::Edit(int kind) {
    const double now = ImGui::GetTime();
    if (!(kind == 1 && m_LastEditKind == 1 && now - m_LastEditTime < 1.5)) {
        m_Undo.push_back({ m_Lines, m_Caret, m_Anchor, m_Revision });
        if (m_Undo.size() > 400) m_Undo.erase(m_Undo.begin());
    }
    m_Redo.clear();
    m_LastEditKind = kind;
    m_LastEditTime = now;
}

void CodeEditor::Changed() {
    m_Revision = ++m_RevCounter;
    Recolor();
    m_EnsureVisible = true;
    m_BlinkStart = ImGui::GetTime();
    m_WantX = -1.0f;
}

void CodeEditor::InsertAt(Pos& at, const std::string& text) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        const size_t e = text.find('\n', start);
        parts.push_back(text.substr(start, e == std::string::npos ? std::string::npos : e - start));
        if (e == std::string::npos) break;
        start = e + 1;
    }
    std::string& l = m_Lines[at.Line];
    if (parts.size() == 1) { l.insert((size_t)at.Col, parts[0]); at.Col += (int)parts[0].size(); return; }
    const std::string tail = l.substr((size_t)at.Col);
    l = l.substr(0, (size_t)at.Col) + parts[0];
    for (size_t k = 1; k < parts.size(); k++) m_Lines.insert(m_Lines.begin() + at.Line + (int)k, parts[k]);
    at.Line += (int)parts.size() - 1;
    at.Col = (int)parts.back().size();
    m_Lines[at.Line] += tail;
}

void CodeEditor::Erase(Pos a, Pos b) {
    if (b < a) std::swap(a, b);
    if (a.Line == b.Line) { m_Lines[a.Line].erase((size_t)a.Col, (size_t)(b.Col - a.Col)); return; }
    m_Lines[a.Line] = m_Lines[a.Line].substr(0, (size_t)a.Col) + m_Lines[b.Line].substr((size_t)b.Col);
    m_Lines.erase(m_Lines.begin() + a.Line + 1, m_Lines.begin() + b.Line + 1);
}

void CodeEditor::DeleteSelection() {
    if (!HasSelection()) return;
    const Pos a = std::min(m_Caret, m_Anchor);
    Erase(m_Caret, m_Anchor);
    m_Caret = m_Anchor = a;
}

std::string CodeEditor::Selected() const {
    Pos a = std::min(m_Caret, m_Anchor), b = std::max(m_Caret, m_Anchor);
    if (a.Line == b.Line) return m_Lines[a.Line].substr((size_t)a.Col, (size_t)(b.Col - a.Col));
    std::string s = m_Lines[a.Line].substr((size_t)a.Col);
    for (int l = a.Line + 1; l < b.Line; l++) s += "\n" + m_Lines[l];
    return s + "\n" + m_Lines[b.Line].substr(0, (size_t)b.Col);
}

void CodeEditor::InsertText(const std::string& text, bool typing) {
    Edit(typing && !HasSelection() ? 1 : 2);
    DeleteSelection();
    InsertAt(m_Caret, text);
    m_Anchor = m_Caret;
    Changed();
}

void CodeEditor::Restore(const Snapshot& s) {
    m_Lines = s.Lines;
    m_Caret = Clamp(s.Caret);
    m_Anchor = Clamp(s.Anchor);
    m_Revision = s.Revision;
    Recolor();
    m_EnsureVisible = true;
    m_LastEditKind = 0;
}

void CodeEditor::Undo() {
    if (m_Undo.empty()) return;
    m_Redo.push_back({ m_Lines, m_Caret, m_Anchor, m_Revision });
    Restore(m_Undo.back());
    m_Undo.pop_back();
}

void CodeEditor::Redo() {
    if (m_Redo.empty()) return;
    m_Undo.push_back({ m_Lines, m_Caret, m_Anchor, m_Revision });
    Restore(m_Redo.back());
    m_Redo.pop_back();
}

void CodeEditor::NewLine() {
    Edit(2);
    DeleteSelection();
    const std::string& l = m_Lines[m_Caret.Line];
    std::string indent = Leading(l);
    if ((int)indent.size() > m_Caret.Col) indent = indent.substr(0, (size_t)m_Caret.Col);
    if (Opens(l.substr(0, (size_t)m_Caret.Col))) indent += indent.find('\t') != std::string::npos ? "\t" : "    ";
    InsertAt(m_Caret, "\n" + indent);
    // the rest of the line moved down: drop the spaces it started with (they're in indent already)
    std::string& moved = m_Lines[m_Caret.Line];
    size_t k = (size_t)m_Caret.Col;
    while (k < moved.size() && (moved[k] == ' ' || moved[k] == '\t')) k++;
    moved.erase((size_t)m_Caret.Col, k - (size_t)m_Caret.Col);
    m_Anchor = m_Caret;
    Changed();
}

// Typing "end" / "else" / "until" / "}" on a line of its own lines it up with the block it closes
void CodeEditor::AutoDedent() {
    std::string& l = m_Lines[m_Caret.Line];
    const std::string t = Trim(l);
    if (!(t == "end" || t == "else" || t == "elseif" || t == "until" || t == "}") || m_Caret.Col != (int)l.size()) return;
    int p = m_Caret.Line - 1;
    while (p >= 0 && Trim(m_Lines[p]).empty()) p--;
    if (p < 0) return;
    const std::string prevWs = Leading(m_Lines[p]);
    const int prev = IndentWidth(prevWs), cur = IndentWidth(Leading(l));
    const bool opens = Opens(m_Lines[p]);
    const int expected = opens ? prev + kTab : prev, target = opens ? prev : prev - kTab;
    if (cur != expected || target < 0 || target >= cur) return;
    const bool tabs = prevWs.find('\t') != std::string::npos;
    const std::string ws = tabs ? std::string((size_t)(target / kTab), '\t') : std::string((size_t)target, ' ');
    l = ws + t;
    m_Caret.Col = m_Anchor.Col = (int)l.size();
    Changed();
}

void CodeEditor::IndentLines(bool out) {
    Edit(2);
    const Pos a = std::min(m_Caret, m_Anchor), b = std::max(m_Caret, m_Anchor);
    const int last = (b.Col == 0 && b.Line > a.Line) ? b.Line - 1 : b.Line;
    for (int line = a.Line; line <= last; line++) {
        std::string& l = m_Lines[line];
        int delta = 0;
        if (!out) {
            if (l.empty()) continue;
            const char* ins = Leading(l).find('\t') != std::string::npos ? "\t" : "    ";
            l.insert(0, ins);
            delta = (int)std::strlen(ins);
        }
        else {
            if (!l.empty() && l[0] == '\t') { l.erase(0, 1); delta = -1; }
            else { int k = 0; while (k < kTab && k < (int)l.size() && l[k] == ' ') k++; l.erase(0, (size_t)k); delta = -k; }
        }
        if (m_Caret.Line == line) m_Caret.Col = std::max(0, m_Caret.Col + delta);
        if (m_Anchor.Line == line) m_Anchor.Col = std::max(0, m_Anchor.Col + delta);
    }
    Changed();
}

void CodeEditor::ToggleComment() {
    Edit(2);
    const Pos a = std::min(m_Caret, m_Anchor), b = std::max(m_Caret, m_Anchor);
    const int last = (b.Col == 0 && b.Line > a.Line) ? b.Line - 1 : b.Line;
    bool all = true;
    size_t minIndent = std::string::npos;
    for (int line = a.Line; line <= last; line++) {
        const std::string t = Trim(m_Lines[line]);
        if (t.empty()) continue;
        if (t.rfind("--", 0) != 0) all = false;
        minIndent = std::min(minIndent, Leading(m_Lines[line]).size());
    }
    if (minIndent == std::string::npos) minIndent = 0;
    for (int line = a.Line; line <= last; line++) {
        std::string& l = m_Lines[line];
        int delta = 0, at = 0;
        if (all) {
            const size_t c = l.find("--");
            if (c == std::string::npos) continue;
            const size_t n = (c + 2 < l.size() && l[c + 2] == ' ') ? 3 : 2;
            l.erase(c, n);
            delta = -(int)n; at = (int)c;
        }
        else {
            if (Trim(l).empty()) continue;
            l.insert(minIndent, "-- ");
            delta = 3; at = (int)minIndent;
        }
        if (m_Caret.Line == line && m_Caret.Col >= at) m_Caret.Col = std::max(at, m_Caret.Col + delta);
        if (m_Anchor.Line == line && m_Anchor.Col >= at) m_Anchor.Col = std::max(at, m_Anchor.Col + delta);
    }
    Changed();
}

bool CodeEditor::FindNext(bool backwards) {
    std::string needle = m_Find;
    if (needle.empty()) return false;
    auto low = [](std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; };
    if (!m_FindCase) needle = low(needle);
    const int count = (int)m_Lines.size();
    const Pos from = backwards ? std::min(m_Caret, m_Anchor) : std::max(m_Caret, m_Anchor);
    for (int step = 0; step <= count; step++) {
        const int line = ((backwards ? from.Line - step : from.Line + step) % count + count) % count;
        const std::string hay = m_FindCase ? m_Lines[line] : low(m_Lines[line]);
        size_t at = std::string::npos;
        if (!backwards) at = hay.find(needle, step == 0 ? (size_t)from.Col : 0);
        else {
            const size_t limit = step == 0 ? (size_t)from.Col : hay.size();
            for (size_t f = hay.find(needle); f != std::string::npos && f + needle.size() <= limit; f = hay.find(needle, f + 1)) at = f;
        }
        if (at != std::string::npos) {
            m_Anchor = { line, (int)at };
            m_Caret = { line, (int)(at + needle.size()) };
            m_EnsureVisible = true;
            return true;
        }
    }
    return false;
}

void CodeEditor::GoToLine(int line, bool select) {
    line = std::clamp(line - 1, 0, (int)m_Lines.size() - 1);
    m_Caret = m_Anchor = { line, 0 };
    if (select) m_Caret = { line, (int)m_Lines[line].size() };
    m_ScrollToLine = line + 1;
}

// ---------------------------------------------------------------- input

void CodeEditor::HandleKeys() {
    ImGuiIO& io = ImGui::GetIO();
    const bool ctrl = io.KeyCtrl, shift = io.KeyShift, alt = io.KeyAlt;
    auto pressed = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, true); };
    auto moveTo = [&](Pos p, bool keepX = false) {
        m_Caret = Clamp(p);
        if (!shift) m_Anchor = m_Caret;
        if (!keepX) m_WantX = -1.0f;
        m_EnsureVisible = true;
        m_BlinkStart = ImGui::GetTime();
        m_LastEditKind = 0;
        m_PopupOpen = false;
    };
    const int page = std::max(1, (int)(ImGui::GetWindowHeight() / m_LineH) - 2);

    // the completion list takes the keys that move in it, accept and close it
    bool eatNav = false, eatEnter = false, eatTab = false, eatEsc = false;
    if (m_PopupOpen && !m_Popup.Items.empty()) {
        const int n = (int)m_Popup.Items.size();
        auto move = [&](int by) { m_PopupSel = std::clamp(m_PopupSel + by, 0, n - 1); eatNav = true; };
        if (pressed(ImGuiKey_DownArrow)) move(m_PopupSel + 1 >= n ? -n : 1);
        if (pressed(ImGuiKey_UpArrow)) move(m_PopupSel == 0 ? n : -1);
        if (pressed(ImGuiKey_PageDown)) move(9);
        if (pressed(ImGuiKey_PageUp)) move(-9);
        if (pressed(ImGuiKey_Escape)) { m_PopupOpen = false; eatEsc = true; }
        else if (pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter)) { AcceptCompletion(); eatEnter = true; }
        else if (pressed(ImGuiKey_Tab) && !shift) { AcceptCompletion(); eatTab = true; }
    }

    if (pressed(ImGuiKey_LeftArrow)) {
        if (!shift && HasSelection() && !ctrl) moveTo(std::min(m_Caret, m_Anchor));
        else if (ctrl) moveTo(WordLeft(m_Caret));
        else if (m_Caret.Col > 0) moveTo({ m_Caret.Line, PrevCol(m_Caret.Line, m_Caret.Col) });
        else if (m_Caret.Line > 0) moveTo({ m_Caret.Line - 1, (int)m_Lines[m_Caret.Line - 1].size() });
        else moveTo(m_Caret);
    }
    if (pressed(ImGuiKey_RightArrow)) {
        if (!shift && HasSelection() && !ctrl) moveTo(std::max(m_Caret, m_Anchor));
        else if (ctrl) moveTo(WordRight(m_Caret));
        else if (m_Caret.Col < (int)m_Lines[m_Caret.Line].size()) moveTo({ m_Caret.Line, NextCol(m_Caret.Line, m_Caret.Col) });
        else if (m_Caret.Line + 1 < (int)m_Lines.size()) moveTo({ m_Caret.Line + 1, 0 });
        else moveTo(m_Caret);
    }
    auto vertical = [&](int lines) {
        if (m_WantX < 0.0f) m_WantX = XOf(m_Caret.Line, m_Caret.Col);
        const int line = std::clamp(m_Caret.Line + lines, 0, (int)m_Lines.size() - 1);
        moveTo({ line, ColAt(line, m_WantX) }, true);
    };
    if (!eatNav && pressed(ImGuiKey_UpArrow) && !ctrl) vertical(-1);
    if (!eatNav && pressed(ImGuiKey_DownArrow) && !ctrl) vertical(1);
    if (pressed(ImGuiKey_UpArrow) && ctrl) ImGui::SetScrollY(std::max(0.0f, ImGui::GetScrollY() - m_LineH));
    if (pressed(ImGuiKey_DownArrow) && ctrl) ImGui::SetScrollY(ImGui::GetScrollY() + m_LineH);
    if (!eatNav && pressed(ImGuiKey_PageUp)) vertical(-page);
    if (!eatNav && pressed(ImGuiKey_PageDown)) vertical(page);
    if (pressed(ImGuiKey_Home)) {
        if (ctrl) moveTo({ 0, 0 });
        else {   // the first character, then the line's start
            const int first = (int)Leading(m_Lines[m_Caret.Line]).size();
            moveTo({ m_Caret.Line, m_Caret.Col == first ? 0 : first });
        }
    }
    if (pressed(ImGuiKey_End)) {
        if (ctrl) moveTo({ (int)m_Lines.size() - 1, (int)m_Lines.back().size() });
        else moveTo({ m_Caret.Line, (int)m_Lines[m_Caret.Line].size() });
    }

    if (ctrl && !alt) {
        if (pressed(ImGuiKey_A)) { m_Anchor = { 0, 0 }; m_Caret = { (int)m_Lines.size() - 1, (int)m_Lines.back().size() }; }
        if (pressed(ImGuiKey_C) || pressed(ImGuiKey_Insert)) {
            if (HasSelection()) ImGui::SetClipboardText(Selected().c_str());
            else ImGui::SetClipboardText((m_Lines[m_Caret.Line] + "\n").c_str());   // no selection: the line
        }
        if (pressed(ImGuiKey_X)) {
            if (HasSelection()) { ImGui::SetClipboardText(Selected().c_str()); Edit(2); DeleteSelection(); Changed(); }
            else {
                ImGui::SetClipboardText((m_Lines[m_Caret.Line] + "\n").c_str());
                Edit(2);
                if (m_Lines.size() > 1) m_Lines.erase(m_Lines.begin() + m_Caret.Line);
                else m_Lines[0].clear();
                m_Caret = m_Anchor = Clamp({ m_Caret.Line, 0 });
                Changed();
            }
        }
        if (pressed(ImGuiKey_V)) {
            if (const char* clip = ImGui::GetClipboardText()) {
                std::string s = clip;
                s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
                if (!s.empty()) InsertText(s);
            }
        }
        if (pressed(ImGuiKey_Z) && !shift) Undo();
        if (pressed(ImGuiKey_Y) || (pressed(ImGuiKey_Z) && shift)) Redo();
        if (pressed(ImGuiKey_D)) {   // duplicate the line(s)
            Edit(2);
            const Pos a = std::min(m_Caret, m_Anchor), b = std::max(m_Caret, m_Anchor);
            std::vector<std::string> copy(m_Lines.begin() + a.Line, m_Lines.begin() + b.Line + 1);
            m_Lines.insert(m_Lines.begin() + b.Line + 1, copy.begin(), copy.end());
            m_Caret.Line += (int)copy.size(); m_Anchor.Line += (int)copy.size();
            Changed();
        }
        if (pressed(ImGuiKey_Slash)) ToggleComment();
        if (pressed(ImGuiKey_F)) {
            if (HasSelection() && m_Caret.Line == m_Anchor.Line) std::snprintf(m_Find, sizeof m_Find, "%s", Selected().c_str());
            OpenFind();
        }
        if (pressed(ImGuiKey_Space)) AskCompletion(true);
        if (pressed(ImGuiKey_G)) { m_GotoOpen = true; m_Goto[0] = 0; m_FocusFind = true; }
    }
    if (pressed(ImGuiKey_F3)) FindNext(shift);
    if (!eatEsc && pressed(ImGuiKey_Escape)) { if (HasSelection()) m_Anchor = m_Caret; m_FindOpen = m_GotoOpen = false; }

    if (pressed(ImGuiKey_Backspace)) {
        if (ctrl && !HasSelection()) { const Pos w = WordLeft(m_Caret); Edit(2); Erase(w, m_Caret); m_Caret = m_Anchor = w; Changed(); }
        else Backspace();
        if (m_PopupOpen) AskCompletion(false);   // narrow it again (closes when nothing is left)
    }
    if (pressed(ImGuiKey_Delete)) {
        if (HasSelection()) { Edit(2); DeleteSelection(); Changed(); }
        else if (ctrl) { const Pos w = WordRight(m_Caret); Edit(2); Erase(m_Caret, w); Changed(); }
        else if (m_Caret.Col < (int)m_Lines[m_Caret.Line].size()) { Edit(1); Erase(m_Caret, { m_Caret.Line, NextCol(m_Caret.Line, m_Caret.Col) }); Changed(); }
        else if (m_Caret.Line + 1 < (int)m_Lines.size()) { Edit(2); Erase(m_Caret, { m_Caret.Line + 1, 0 }); Changed(); }
    }
    if (!eatEnter && (pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter))) { NewLine(); m_PopupOpen = false; }
    if (!eatTab && pressed(ImGuiKey_Tab)) {
        if (shift || (HasSelection() && m_Caret.Line != m_Anchor.Line)) IndentLines(shift);
        else {
            const int x = IndentWidth(m_Lines[m_Caret.Line].substr(0, (size_t)m_Caret.Col));
            InsertText(std::string((size_t)(kTab - x % kTab), ' '), true);
        }
    }

    // typed characters (the text the platform made of the keys: layouts, dead keys, IME results)
    if (!ctrl || alt) {
        for (ImWchar c : io.InputQueueCharacters) {
            if (c < 32 || c == 127 || (c >= 0xD800 && c <= 0xDFFF)) continue;
            Type(Encode(c));
            // names and member access ask for completion (the Completer decides); anything else closes it
            if (c < 128 && (IsWordByte((unsigned char)c) || c == '.' || c == ':')) AskCompletion(false);
            else if (c >= 128) AskCompletion(false);
            else m_PopupOpen = false;
        }
    }
    io.InputQueueCharacters.resize(0);
}

void CodeEditor::HandleMouse(const ImVec2& origin, float gutterW, float lineH, const Gutter& gutter) {
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 winPos = ImGui::GetWindowPos();
    const float textX = origin.x + gutterW;
    const bool hovered = ImGui::IsWindowHovered();
    const int line = std::clamp((int)std::floor((io.MousePos.y - origin.y) / lineH), 0, (int)m_Lines.size() - 1);
    const Pos at = Clamp({ line, ColAt(line, io.MousePos.x - textX) });
    const bool inGutter = io.MousePos.x < winPos.x + gutterW;

    m_HoverWord.clear();
    m_HoverLine = 0;
    if (hovered) {
        m_HoverLine = line + 1;
        if (!inGutter && !m_Selecting && io.MousePos.y < origin.y + lineH * m_Lines.size()) {
            const std::string& l = m_Lines[line];
            int a = at.Col, b = at.Col;
            // the character under the pointer (ColAt rounds to the nearest boundary)
            if (a < (int)l.size() && XOf(line, a) > io.MousePos.x - textX && a > 0) a = b = PrevCol(line, a);
            auto word = [&](int k) { return k >= 0 && k < (int)l.size() && (IsWordByte((unsigned char)l[k]) || l[k] == '.'); };
            if (word(a) && l[a] != '.') {
                while (a > 0 && word(a - 1)) a--;
                while (b < (int)l.size() && word(b)) b++;
                std::string w = l.substr((size_t)a, (size_t)(b - a));
                while (!w.empty() && w.back() == '.') w.pop_back();
                if (!w.empty() && !std::isdigit((unsigned char)w[0])) m_HoverWord = w;
            }
        }
    }

    if (hovered && inGutter && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && gutter.EditBreakpoint) { gutter.EditBreakpoint(line + 1); return; }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (inGutter) { if (gutter.ToggleBreakpoint) gutter.ToggleBreakpoint(line + 1); return; }

        m_BlinkStart = ImGui::GetTime();
        m_WantX = -1.0f;
        m_LastEditKind = 0;
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            const auto [a, b] = WordAt(at);
            m_Anchor = a; m_Caret = b;
            m_WordSelect = true;
        }
        else {
            m_Caret = at;
            if (!io.KeyShift) m_Anchor = at;
            m_WordSelect = false;
        }
        m_Selecting = true;
    }
    if (m_Selecting && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (!m_WordSelect) m_Caret = at;
        else {   // dragging after a double-click selects whole words
            const auto [a, b] = WordAt(at);
            m_Caret = (at < m_Anchor) ? a : b;
        }
        const float top = winPos.y, bottom = winPos.y + ImGui::GetWindowHeight();
        if (io.MousePos.y < top) ImGui::SetScrollY(std::max(0.0f, ImGui::GetScrollY() - lineH));
        if (io.MousePos.y > bottom) ImGui::SetScrollY(ImGui::GetScrollY() + lineH);
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) m_Selecting = false;
}

void CodeEditor::EnsureVisible() {
    const float y = m_Caret.Line * m_LineH, h = ImGui::GetWindowHeight() - ImGui::GetStyle().ScrollbarSize - m_LineH * 0.5f;
    if (y < ImGui::GetScrollY()) ImGui::SetScrollY(y);
    else if (y + m_LineH > ImGui::GetScrollY() + h) ImGui::SetScrollY(y + m_LineH - h);
}

// ---------------------------------------------------------------- drawing

bool CodeEditor::Draw(const char* id, ImVec2 size, const Gutter& gutter, ImFont* font) {
    m_Font = font ? font : ImGui::GetFont();
    ImGui::PushFont(m_Font);
    m_Scale = ImGui::GetFontSize() / m_Font->FontSize;
    m_LineH = ImGui::GetTextLineHeightWithSpacing();
    const float charW = ImGui::CalcTextSize(" ").x;
    if (std::fabs(charW - m_CharW) > 0.01f) { m_CharW = charW; Recolor(); }

    // find / go to line, above the text
    if (m_FindOpen || m_GotoOpen) {
        if (m_GotoOpen) {
            ImGui::TextUnformatted("Go to line");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::CalcTextSize("000000").x + 16.0f);
            if (m_FocusFind) { ImGui::SetKeyboardFocusHere(); m_FocusFind = false; }
            if (ImGui::InputText("##goto", m_Goto, sizeof m_Goto, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal)) {
                GoToLine(std::atoi(m_Goto));
                m_GotoOpen = false;
                m_WantFocus = true;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("of %d", (int)m_Lines.size());
            if (m_FindOpen) ImGui::SameLine();
        }
        if (m_FindOpen) {
            ImGui::SetNextItemWidth(std::min(260.0f, ImGui::GetContentRegionAvail().x * 0.5f));
            if (m_FocusFind) { ImGui::SetKeyboardFocusHere(); m_FocusFind = false; }
            if (ImGui::InputTextWithHint("##find", "find", m_Find, sizeof m_Find, ImGuiInputTextFlags_EnterReturnsTrue)) {
                FindNext(ImGui::GetIO().KeyShift);
                ImGui::SetKeyboardFocusHere(-1);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Next")) FindNext(false);
            ImGui::SameLine();
            if (ImGui::SmallButton("Previous")) FindNext(true);
            ImGui::SameLine();
            ImGui::Checkbox("Match case", &m_FindCase);
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) { m_FindOpen = false; m_WantFocus = true; }
        }
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 2.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(30, 30, 32, 255));
    ImGui::BeginChild(id, size, ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoNav);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (m_WantFocus) { ImGui::SetWindowFocus(); m_WantFocus = false; }
    m_Focused = ImGui::IsWindowFocused();

    const float lineH = m_LineH;
    const float gutterW = ImGui::CalcTextSize("00000").x + lineH * 1.4f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 winPos = ImGui::GetWindowPos(), winSize = ImGui::GetWindowSize();
    ImGui::Dummy(ImVec2(gutterW + m_MaxWidth + m_CharW * 8.0f, lineH * (float)m_Lines.size() + ImGui::GetWindowHeight() * 0.5f));

    if (m_Focused) { HandleKeys(); ImGui::SetNextFrameWantCaptureKeyboard(true); }
    // a click on the completion list picks that item; anywhere else closes it
    bool popupClick = false;
    if (m_PopupOpen && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        if (m_PopupRowH > 0.0f && mp.x >= m_PopupMin.x && mp.x < m_PopupMax.x && mp.y >= m_PopupMin.y && mp.y < m_PopupMax.y) {
            const int row = (int)((mp.y - m_PopupMin.y - 2.0f) / m_PopupRowH);
            if (row >= 0 && m_PopupTop + row < (int)m_Popup.Items.size()) { m_PopupSel = m_PopupTop + row; AcceptCompletion(); m_WantFocus = true; }
            popupClick = true;
        }
        else m_PopupOpen = false;
    }
    if (!popupClick) HandleMouse(origin, gutterW, lineH, gutter);
    if (m_EnsureVisible) { EnsureVisible(); m_EnsureVisible = false; }
    if (m_ScrollToLine > 0) {
        ImGui::SetScrollY(std::max(0.0f, (m_ScrollToLine - 1) * lineH - ImGui::GetWindowHeight() * 0.35f));
        m_ScrollToLine = 0;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float textX = origin.x + gutterW;
    const int first = std::max(0, (int)std::floor((winPos.y - origin.y) / lineH));
    const int last = std::min((int)m_Lines.size() - 1, (int)std::ceil((winPos.y + winSize.y - origin.y) / lineH));
    const Pos selA = std::min(m_Caret, m_Anchor), selB = std::max(m_Caret, m_Anchor);
    const float fontSize = ImGui::GetFontSize();

    dl->PushClipRect(ImVec2(winPos.x + gutterW, winPos.y), ImVec2(winPos.x + winSize.x, winPos.y + winSize.y), true);
    for (int i = first; i <= last; i++) {
        const float y = origin.y + i * lineH;
        if (i + 1 == gutter.Current)
            dl->AddRectFilled(ImVec2(winPos.x, y), ImVec2(winPos.x + winSize.x, y + lineH), IM_COL32(110, 90, 20, 150));
        else if (m_Focused && !HasSelection() && i == m_Caret.Line)
            dl->AddRectFilled(ImVec2(winPos.x, y), ImVec2(winPos.x + winSize.x, y + lineH), IM_COL32(255, 255, 255, 12));
        if (HasSelection() && i >= selA.Line && i <= selB.Line) {
            const float x0 = i == selA.Line ? XOf(i, selA.Col) : 0.0f;
            const float x1 = i == selB.Line ? XOf(i, selB.Col) : XOf(i, (int)m_Lines[i].size()) + m_CharW * 0.6f;
            dl->AddRectFilled(ImVec2(textX + x0, y), ImVec2(textX + x1, y + lineH), m_Focused ? IM_COL32(38, 79, 120, 255) : IM_COL32(58, 61, 65, 255));
        }
        // text: each span (and the gaps between) in its colour, tabs to their stops
        const std::string& l = m_Lines[i];
        const std::vector<Span>& spans = m_Spans[i];
        size_t si = 0;
        float x = 0.0f;
        const float tabW = m_CharW * kTab;
        for (size_t at = 0; at < l.size();) {
            while (si < spans.size() && spans[si].End <= (int)at) si++;
            const bool inSpan = si < spans.size() && spans[si].Start <= (int)at;
            const size_t end = inSpan ? (size_t)spans[si].End : (si < spans.size() ? (size_t)spans[si].Start : l.size());
            const ImU32 col = Color(inSpan ? spans[si].Kind : Tok::Text);
            size_t run = at;
            while (run < end) {
                if (l[run] == '\t') { x = (std::floor(x / tabW + 0.001f) + 1.0f) * tabW; run++; continue; }
                size_t stop = run;
                while (stop < end && l[stop] != '\t') stop++;
                dl->AddText(m_Font, fontSize, ImVec2(textX + x, y), col, l.c_str() + run, l.c_str() + stop);
                x += m_Font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, l.c_str() + run, l.c_str() + stop).x;
                run = stop;
            }
            at = end;
        }
        // the caret
        if (m_Focused && i == m_Caret.Line && std::fmod(ImGui::GetTime() - m_BlinkStart, 1.0) < 0.6) {
            const float cx = textX + XOf(i, m_Caret.Col);
            dl->AddRectFilled(ImVec2(cx, y + 1.0f), ImVec2(cx + 2.0f, y + lineH - 1.0f), IM_COL32(230, 230, 230, 255));
        }
    }
    dl->PopClipRect();

    // the gutter stays put when scrolling sideways
    dl->AddRectFilled(winPos, ImVec2(winPos.x + gutterW - 4.0f, winPos.y + winSize.y), IM_COL32(37, 37, 40, 255));
    for (int i = first; i <= last; i++) {
        const int line = i + 1;
        const float y = origin.y + i * lineH;
        const ImVec2 c(winPos.x + lineH * 0.5f, y + lineH * 0.5f);
        const bool hoverGutter = m_HoverLine == line && ImGui::GetIO().MousePos.x < winPos.x + gutterW;
        const int kind = gutter.HasBreakpoint && gutter.HasBreakpoint(line) ? (gutter.BreakpointKind ? gutter.BreakpointKind(line) : 1) : 0;
        const float br = lineH * 0.32f;
        if (kind == 1) dl->AddCircleFilled(c, br, IM_COL32(220, 50, 50, 255));
        else if (kind == 2) {   // a condition or hit count: a dot with an equals sign
            dl->AddCircleFilled(c, br, IM_COL32(220, 50, 50, 255));
            dl->AddLine(ImVec2(c.x - br * 0.5f, c.y - br * 0.25f), ImVec2(c.x + br * 0.5f, c.y - br * 0.25f), IM_COL32(255, 255, 255, 255), 1.5f);
            dl->AddLine(ImVec2(c.x - br * 0.5f, c.y + br * 0.3f), ImVec2(c.x + br * 0.5f, c.y + br * 0.3f), IM_COL32(255, 255, 255, 255), 1.5f);
        }
        else if (kind == 3) dl->AddQuadFilled(ImVec2(c.x, c.y - br * 1.15f), ImVec2(c.x + br * 1.15f, c.y), ImVec2(c.x, c.y + br * 1.15f), ImVec2(c.x - br * 1.15f, c.y), IM_COL32(220, 50, 50, 255));   // a logpoint: a diamond
        else if (kind == 4) dl->AddCircle(c, br, IM_COL32(150, 150, 155, 255), 0, 1.5f);   // off: a grey ring
        else if (hoverGutter) dl->AddCircle(c, lineH * 0.32f, IM_COL32(220, 50, 50, 140));
        if (line == gutter.Current) {
            const float ax = winPos.x + lineH * 0.15f;
            dl->AddTriangleFilled(ImVec2(ax, c.y - lineH * 0.25f), ImVec2(ax + lineH * 0.55f, c.y), ImVec2(ax, c.y + lineH * 0.25f), IM_COL32(255, 210, 60, 255));
        }
        char num[16];
        std::snprintf(num, sizeof num, "%4d", line);
        dl->AddText(m_Font, fontSize, ImVec2(winPos.x + lineH, y), i == m_Caret.Line ? IM_COL32(200, 200, 205, 255) : IM_COL32(110, 115, 125, 255), num);
    }
    const ImVec2 caretPos(textX + XOf(m_Caret.Line, m_Caret.Col), origin.y + m_Caret.Line * lineH);
    const bool caretShown = caretPos.y + lineH > winPos.y && caretPos.y < winPos.y + winSize.y;
    ImGui::EndChild();
    if (m_Focused && caretShown) DrawPopups(caretPos, lineH);
    else if (!m_Focused) m_PopupOpen = false;
    ImGui::PopFont();
    return m_Focused;
}

// ---------------------------------------------------------------- commands

void CodeEditor::Type(const std::string& text) {
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '\n') { NewLine(); i++; continue; }
        size_t j = i + 1;
        while (j < text.size() && IsCont((unsigned char)text[j])) j++;
        InsertText(text.substr(i, j - i), true);
        AutoDedent();
        i = j;
    }
}

void CodeEditor::Backspace() {
    if (HasSelection()) { Edit(2); DeleteSelection(); Changed(); return; }
    if (m_Caret.Col > 0) {
        const std::string& l = m_Lines[m_Caret.Line];
        int from = PrevCol(m_Caret.Line, m_Caret.Col);
        // in the indent: back to the previous tab stop
        if ((int)Leading(l).size() >= m_Caret.Col && l[m_Caret.Col - 1] == ' ') {
            from = m_Caret.Col - 1;
            while (from > 0 && l[from - 1] == ' ' && from % kTab != 0) from--;
        }
        Edit(1);
        Erase({ m_Caret.Line, from }, m_Caret);
        m_Caret.Col = from;
        m_Anchor = m_Caret;
        Changed();
    }
    else if (m_Caret.Line > 0) {
        const Pos p{ m_Caret.Line - 1, (int)m_Lines[m_Caret.Line - 1].size() };
        Edit(2);
        Erase(p, m_Caret);
        m_Caret = m_Anchor = p;
        Changed();
    }
}

bool CodeEditor::Find(const std::string& text, bool backwards, bool matchCase) {
    std::snprintf(m_Find, sizeof m_Find, "%s", text.c_str());
    m_FindCase = matchCase;
    return FindNext(backwards);
}

// ---------------------------------------------------------------- completion

bool CodeEditor::InCodeAt(int line, int col) const {
    if (line < 0 || line >= (int)m_Spans.size()) return true;
    const std::string& l = m_Lines[line];
    for (const Span& s : m_Spans[line]) {
        if (s.Kind == Tok::Comment && s.Start < col) { if (col <= s.End) return false; }
        if (s.Kind == Tok::String && s.Start < col) {
            if (col < s.End) return false;
            // an unclosed string runs to the line's end
            if (col == s.End && s.End == (int)l.size() && (s.End - s.Start < 2 || (l[s.End - 1] != '"' && l[s.End - 1] != '\'' && l[s.End - 1] != ']'))) return false;
        }
    }
    return true;
}

void CodeEditor::AskCompletion(bool explicitAsk) {
    if (!Completer || HasSelection() || !InCodeAt(m_Caret.Line, m_Caret.Col)) { m_PopupOpen = false; return; }
    const std::string keep = m_PopupOpen && m_PopupSel < (int)m_Popup.Items.size() ? m_Popup.Items[m_PopupSel].Label : std::string();
    m_Popup = Completer(m_Lines[m_Caret.Line], m_Caret.Col, explicitAsk, m_Lines);
    const std::string typed = m_Lines[m_Caret.Line].substr((size_t)std::clamp(m_Popup.StartCol, 0, m_Caret.Col), (size_t)std::max(0, m_Caret.Col - m_Popup.StartCol));
    // nothing to offer, or the one thing offered is what is already there
    if (m_Popup.Items.empty() || (m_Popup.Items.size() == 1 && m_Popup.Items[0].Label == typed && m_Popup.Items[0].Insert.empty() && !explicitAsk)) {
        m_PopupOpen = false;
        return;
    }
    m_PopupOpen = true;
    m_PopupSel = 0;
    for (int i = 0; i < (int)m_Popup.Items.size() && !keep.empty(); i++) if (m_Popup.Items[i].Label == keep) { m_PopupSel = i; break; }
    m_PopupTop = std::max(0, m_PopupSel - 4);
}

bool CodeEditor::AcceptCompletion() {
    if (!m_PopupOpen || m_PopupSel < 0 || m_PopupSel >= (int)m_Popup.Items.size()) { m_PopupOpen = false; return false; }
    const Completion& c = m_Popup.Items[m_PopupSel];
    const std::string text = c.Insert.empty() ? c.Label : c.Insert;
    const int start = std::clamp(m_Popup.StartCol, 0, m_Caret.Col);
    // the word's rest after the caret is replaced too (completing in the middle of a name)
    int end = m_Caret.Col;
    const std::string& l = m_Lines[m_Caret.Line];
    while (end < (int)l.size() && IsWordByte((unsigned char)l[end])) end++;
    Edit(2);
    Erase({ m_Caret.Line, start }, { m_Caret.Line, end });
    Pos at{ m_Caret.Line, start };
    InsertAt(at, text);
    m_Caret = m_Anchor = at;
    Changed();
    m_PopupOpen = false;
    m_EnsureVisible = true;
    m_BlinkStart = ImGui::GetTime();
    return true;
}

void CodeEditor::DrawPopups(const ImVec2& caret, float lineH) {
    ImDrawList* fg = nullptr;
    const float fontSize = ImGui::GetFontSize();
    const ImU32 kindCol[] = { IM_COL32(220, 220, 170, 255), IM_COL32(156, 220, 254, 255), IM_COL32(78, 201, 176, 255),
                              IM_COL32(197, 134, 192, 255), IM_COL32(190, 190, 195, 255) };
    const ImGuiWindowFlags flags = ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    const ImGuiViewport* vp = ImGui::GetWindowViewport();
    const float screenBottom = vp->WorkPos.y + vp->WorkSize.y;

    // signature help: above the caret's line
    if (SignatureHelp && !HasSelection()) {
        const Signature sig = SignatureHelp(m_Lines[m_Caret.Line], m_Caret.Col);
        if (!sig.Text.empty()) {
            const float wrap = std::min(640.0f, vp->WorkSize.x * 0.6f);
            const ImVec2 textSize = ImGui::CalcTextSize(sig.Text.c_str(), nullptr, false, wrap);
            float docH = 0.0f;
            for (const std::string& d : sig.Doc) docH += ImGui::CalcTextSize(d.c_str(), nullptr, false, wrap).y;
            const float h = textSize.y + (sig.Doc.empty() ? 0.0f : docH + 6.0f) + 10.0f;
            ImGui::SetNextWindowPos(ImVec2(caret.x - 8.0f, std::max(vp->WorkPos.y, caret.y - h - 2.0f)));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
            ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(37, 37, 42, 245));
            if (ImGui::Begin("##mdb_signature", nullptr, flags)) {
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
                // the text with the current parameter bright, the rest dimmed
                const ImVec2 p = ImGui::GetCursorScreenPos();
                fg = ImGui::GetWindowDrawList();
                const char* s = sig.Text.c_str();
                float x = p.x;
                auto part = [&](int a, int b, ImU32 col) {
                    if (b <= a) return;
                    fg->AddText(ImGui::GetFont(), fontSize, ImVec2(x, p.y), col, s + a, s + b);
                    x += ImGui::CalcTextSize(s + a, s + b).x;
                };
                const int hs = std::clamp(sig.HiStart, 0, (int)sig.Text.size()), he = std::clamp(sig.HiEnd, hs, (int)sig.Text.size());
                part(0, hs, IM_COL32(200, 200, 205, 255));
                part(hs, he, IM_COL32(255, 210, 90, 255));
                part(he, (int)sig.Text.size(), IM_COL32(200, 200, 205, 255));
                ImGui::Dummy(ImVec2(x - p.x, ImGui::GetTextLineHeight()));
                if (!sig.Doc.empty()) {
                    ImGui::Separator();
                    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(160, 165, 175, 255));
                    for (const std::string& d : sig.Doc) ImGui::TextUnformatted(d.c_str());
                    ImGui::PopStyleColor();
                }
                ImGui::PopTextWrapPos();
            }
            ImGui::End();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
        }
    }

    if (!m_PopupOpen || m_Popup.Items.empty()) { m_PopupRowH = 0.0f; return; }
    const int n = (int)m_Popup.Items.size();
    const int rows = std::min(n, 10);
    m_PopupSel = std::clamp(m_PopupSel, 0, n - 1);
    if (m_PopupSel < m_PopupTop) m_PopupTop = m_PopupSel;
    if (m_PopupSel >= m_PopupTop + rows) m_PopupTop = m_PopupSel - rows + 1;
    m_PopupTop = std::clamp(m_PopupTop, 0, std::max(0, n - rows));

    // widths of what is shown (labels, details cut to a reasonable length)
    float labelW = 0.0f, detailW = 0.0f;
    auto detailOf = [](const std::string& d) { return d.size() > 70 ? d.substr(0, 67) + "..." : d; };
    for (int i = m_PopupTop; i < m_PopupTop + rows; i++) {
        labelW = std::max(labelW, ImGui::CalcTextSize(m_Popup.Items[i].Label.c_str()).x);
        detailW = std::max(detailW, ImGui::CalcTextSize(detailOf(m_Popup.Items[i].Detail).c_str()).x);
    }
    const float rowH = lineH;
    const float listW = std::max(220.0f, labelW + detailW + lineH * 2.0f + 24.0f);
    const Completion& sel = m_Popup.Items[m_PopupSel];
    float docH = 0.0f;
    const float docW = listW - 12.0f;
    for (size_t i = 0; i < sel.Doc.size() && i < 8; i++) docH += ImGui::CalcTextSize(sel.Doc[i].c_str(), nullptr, false, docW).y;
    const float listH = rowH * rows + 4.0f;
    const float totalH = listH + (docH > 0.0f ? docH + 10.0f : 0.0f) + 8.0f;
    // below the caret's line, or above it near the screen's bottom
    float y = caret.y + lineH + 2.0f;
    if (y + totalH > screenBottom) y = caret.y - totalH - 2.0f;
    ImGui::SetNextWindowPos(ImVec2(caret.x - lineH * 1.2f, y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 4.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(37, 37, 42, 250));
    if (ImGui::Begin("##mdb_complete", nullptr, flags)) {
        fg = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        m_PopupMin = ImVec2(p.x - 4.0f, p.y - 2.0f);
        m_PopupMax = ImVec2(p.x + listW + 4.0f, p.y + listH);
        m_PopupRowH = rowH;
        for (int r = 0; r < rows; r++) {
            const int i = m_PopupTop + r;
            const Completion& c = m_Popup.Items[i];
            const float ry = p.y + 2.0f + r * rowH;
            if (i == m_PopupSel) fg->AddRectFilled(ImVec2(p.x, ry), ImVec2(p.x + listW, ry + rowH), IM_COL32(4, 57, 94, 255), 2.0f);
            const ImU32 col = kindCol[std::clamp(c.Kind, 0, 4)];
            // a small kind mark: a square for functions, a circle for fields, a diamond for tables
            const ImVec2 m(p.x + rowH * 0.5f, ry + rowH * 0.5f);
            const float r2 = rowH * 0.2f;
            if (c.Kind == 0) fg->AddRectFilled(ImVec2(m.x - r2, m.y - r2), ImVec2(m.x + r2, m.y + r2), col, 1.0f);
            else if (c.Kind == 1) fg->AddCircleFilled(m, r2, col);
            else if (c.Kind == 2) fg->AddQuadFilled(ImVec2(m.x, m.y - r2 * 1.3f), ImVec2(m.x + r2 * 1.3f, m.y), ImVec2(m.x, m.y + r2 * 1.3f), ImVec2(m.x - r2 * 1.3f, m.y), col);
            else fg->AddRect(ImVec2(m.x - r2, m.y - r2), ImVec2(m.x + r2, m.y + r2), col, 1.0f);
            fg->AddText(ImGui::GetFont(), fontSize, ImVec2(p.x + rowH * 1.1f, ry), col, c.Label.c_str());
            const std::string d = detailOf(c.Detail);
            if (!d.empty()) {
                const float dw = ImGui::CalcTextSize(d.c_str()).x;
                fg->AddText(ImGui::GetFont(), fontSize, ImVec2(p.x + listW - dw - 6.0f, ry), IM_COL32(125, 130, 140, 255), d.c_str());
            }
        }
        if (n > rows) {   // where the window into the list is
            const float bh = listH * rows / n, by = p.y + (listH - bh) * m_PopupTop / std::max(1, n - rows);
            fg->AddRectFilled(ImVec2(p.x + listW + 1.0f, by), ImVec2(p.x + listW + 3.0f, by + bh), IM_COL32(110, 110, 120, 200));
        }
        ImGui::Dummy(ImVec2(listW, listH));
        if (docH > 0.0f) {
            ImGui::Separator();
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + docW);
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(170, 175, 185, 255));
            for (size_t i = 0; i < sel.Doc.size() && i < 8; i++) ImGui::TextUnformatted(sel.Doc[i].c_str());
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// ---------------------------------------------------------------- self test (MDB_SCRIPT_EDITOR_TEST, Scripts/script_editor_test.lua)

void CodeEditor::SelfTest(const std::function<void(bool, const std::string&, const std::string&)>& check) {
    auto kindAt = [](const std::string& line, int state, int col) {
        std::vector<Span> spans;
        Highlight(line, state, spans);
        for (const Span& s : spans) if (col >= s.Start && col < s.End) return s.Kind;
        return Tok::Text;
    };
    auto stateAfter = [](const std::string& line, int state) { std::vector<Span> s; Highlight(line, state, s); return state; };

    // text in and out as the file had it
    {
        CodeEditor e;
        const std::string crlf = "local a = 1\r\n\tif a then\r\n\t\tlog(a)\r\n\tend\r\n";
        e.SetText(crlf);
        check(e.Text() == crlf, "CRLF, tabs and the final newline come back as they were", std::to_string(e.Lines().size()) + " lines");
        e.SetText("x = 1\ny = 2");
        check(e.Text() == "x = 1\ny = 2" && e.Lines().size() == 2, "no final newline stays so", e.Text());
        check(!e.Dirty(), "a fresh text isn't dirty", "");
    }
    // colours
    {
        const std::string l = "local s = \"a--b\" -- note";
        check(kindAt(l, 0, 0) == Tok::Keyword, "local is a keyword", "");
        check(kindAt(l, 0, 12) == Tok::String, "-- inside a string is string", "");
        check(kindAt(l, 0, 18) == Tok::Comment, "the comment after it", "");
        check(kindAt("if x then return end", 0, 0) == Tok::Control && kindAt("if x then return end", 0, 10) == Tok::Control, "control words", "");
        check(kindAt("x = nil", 0, 4) == Tok::Constant, "nil is a constant", "");
        check(kindAt("n = 0x1F + 1e5", 0, 4) == Tok::Number && kindAt("n = 0x1F + 1e5", 0, 11) == Tok::Number, "hex and exponent numbers", "");
        check(kindAt("scene.spawn(\"x\")", 0, 0) == Tok::Engine && kindAt("scene.spawn(\"x\")", 0, 7) == Tok::Function, "engine table and its function", "");
        check(kindAt("self.position = p", 0, 0) == Tok::Self && kindAt("self.position = p", 0, 6) == Tok::Field, "self and a field", "");
        check(kindAt("function M.foo(a)", 0, 9) == Tok::Text && kindAt("function M.foo(a)", 0, 12) == Tok::Function, "a defined function's name", "");
        check(kindAt("local t = math.floor(x)", 0, 11) == Tok::Builtin, "Lua's own tables", "");
        check(kindAt("s = a .. b", 0, 9) == Tok::Text, "a name after .. isn't a field", "");
        const int st = stateAfter("x = 1 --[[ a long", 0);
        check(st > 0 && kindAt("still ]] y = 2", st, 2) == Tok::Comment && kindAt("still ]] y = 2", st, 9) == Tok::Text, "a long comment over lines", std::to_string(st));
        const int ss = stateAfter("s = [==[ text", 0);
        check(ss < 0 && kindAt("more ]==] z", ss, 1) == Tok::String && stateAfter("more ]==] z", ss) == 0, "a long string with a level", std::to_string(ss));
    }
    // typing
    {
        CodeEditor e;
        e.SetText("");
        e.Type("if x then\n");
        check(e.Lines().size() == 2 && e.Lines()[1] == "    ", "Enter after then indents", "'" + e.Lines()[1] + "'");
        e.Type("log(x)\nend");
        check(e.Lines()[2] == "end", "end lines up with its if", "'" + e.Lines()[2] + "'");
        check(e.Dirty(), "typing makes it dirty", "");
        e.Type("\nfunction f(a)\nreturn a\nend");
        check(e.Lines()[4] == "    return a" && e.Lines()[5] == "end", "function(...) opens a block", "'" + e.Lines()[4] + "' / '" + e.Lines()[5] + "'");
        e.SetText("    ");
        e.SetCaret({ 0, 4 });
        e.Backspace();
        check(e.Lines()[0].empty(), "Backspace in the indent goes back a tab stop", "'" + e.Lines()[0] + "'");
        e.SetText("ab");
        e.SetCaret({ 0, 2 });
        e.Type("\xC5\xBE");              // z with caron: 2 bytes, one character
        e.Backspace();
        check(e.Lines()[0] == "ab", "Backspace takes a whole UTF-8 character", e.Lines()[0]);
    }
    // undo / redo
    {
        CodeEditor e;
        e.SetText("x");
        e.SetCaret({ 0, 1 });
        e.Type("abc");
        e.UndoStep();
        check(e.Lines()[0] == "x" && !e.Dirty(), "typing is one undo step; undone back to the saved text is clean", e.Lines()[0]);
        e.RedoStep();
        check(e.Lines()[0] == "xabc" && e.Dirty(), "redo", e.Lines()[0]);
        e.MarkSaved();
        check(!e.Dirty(), "saved: clean", "");
        e.SetCaret({ 0, 0 }, { 0, 4 });
        e.Paste("one\ntwo");
        check(e.Lines().size() == 2 && e.Lines()[0] == "one" && e.Lines()[1] == "two", "paste over a selection, two lines", e.Text());
        e.UndoStep();
        check(e.Lines().size() == 1 && e.Lines()[0] == "xabc", "undo the paste", e.Text());
    }
    // blocks
    {
        CodeEditor e;
        e.SetText("a()\nb()\n");
        e.SetCaret({ 1, 3 }, { 0, 0 });
        e.Indent(false);
        check(e.Lines()[0] == "    a()" && e.Lines()[1] == "    b()", "Tab indents the selected lines", e.Text());
        e.Indent(true);
        check(e.Lines()[0] == "a()" && e.Lines()[1] == "b()", "Shift+Tab takes it back", e.Text());
        e.Comment();
        check(e.Lines()[0] == "-- a()" && e.Lines()[1] == "-- b()", "comment the lines", e.Text());
        e.Comment();
        check(e.Lines()[0] == "a()" && e.Lines()[1] == "b()", "and uncomment them", e.Text());
    }
    // find
    {
        CodeEditor e;
        e.SetText("Alpha beta\ngamma ALPHA\n");
        e.SetCaret({ 0, 0 });
        check(e.Find("alpha") && e.SelectedText() == "Alpha" && e.Caret().Line == 0, "find (any case)", e.SelectedText());
        check(e.Find("alpha") && e.Caret().Line == 1 && e.SelectedText() == "ALPHA", "find the next", std::to_string(e.Caret().Line));
        check(e.Find("alpha") && e.Caret().Line == 0, "it wraps round", std::to_string(e.Caret().Line));
        e.SetCaret({ 1, 0 });
        check(e.Find("ALPHA", false, true) && e.Caret().Line == 1, "match case finds only that spelling", std::to_string(e.Caret().Line));
        check(!e.Find("zeta"), "not there: false", "");
    }
}
