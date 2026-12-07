#pragma once
// A text editor for Lua scripts, drawn with ImGui's draw list (the Script Editor window). Lines of UTF-8 text with a
// caret and selection (byte offsets on code-point boundaries), typing, clipboard, undo / redo, auto-indent, block
// indent, comment toggling, find, go to line, mouse selection, Lua syntax colours (comments and long strings spanning
// lines included) and a gutter (line numbers, breakpoints, a paused-line arrow) the owner fills through Gutter.
// Tabs stay tabs (drawn to 4-column stops); line endings are kept as the file had them (a last newline = an empty last line).

#include <imgui.h>
#include <functional>
#include <string>
#include <vector>

class CodeEditor {
public:
    struct Pos {
        int Line = 0, Col = 0;                   // Col: a byte offset into the line
        bool operator==(const Pos& o) const { return Line == o.Line && Col == o.Col; }
        bool operator!=(const Pos& o) const { return !(*this == o); }
        bool operator<(const Pos& o) const { return Line < o.Line || (Line == o.Line && Col < o.Col); }
    };
    // What the owner draws in the gutter and does with clicks there (1-based lines)
    struct Gutter {
        std::function<bool(int)> HasBreakpoint;
        std::function<void(int)> ToggleBreakpoint;
        // optional: how a breakpoint looks (1 plain, 2 with a condition / hit count, 3 a logpoint, 4 off) and a right-click
        // on the gutter (edit the line's breakpoint)
        std::function<int(int)> BreakpointKind;
        std::function<void(int)> EditBreakpoint;
        int Current = 0;                         // the paused line (an arrow and a band), 0 = none
    };
    // Colours of the token kinds (the scheme)
    enum class Tok { Text, Keyword, Control, Constant, String, Number, Comment, Builtin, Engine, Self, Function, Field, Count };

    // Completion (the owner fills Completer: LuaApi): items replace [StartCol, caret) of the caret's line
    struct Completion {
        std::string Label, Detail;               // Detail: a signature or a type, shown beside it
        std::string Insert;                      // what goes in ("" = Label)
        std::vector<std::string> Doc;
        int Kind = 0;                            // colour: 0 function, 1 field, 2 table / global, 3 keyword, 4 word
    };
    struct CompletionList { int StartCol = 0; std::vector<Completion> Items; };
    struct Signature { std::string Text; int HiStart = 0, HiEnd = 0; std::vector<std::string> Doc; };   // Hi: the current argument
    std::function<CompletionList(const std::string& line, int col, bool explicitAsk, const std::vector<std::string>& lines)> Completer;
    std::function<Signature(const std::string& line, int col)> SignatureHelp;
    bool CompletionOpen() const { return m_PopupOpen; }
    const std::vector<Completion>& CompletionItems() const { return m_Popup.Items; }
    void AskCompletion(bool explicitAsk);        // Ctrl+Space, and after typing (the Completer decides)
    bool AcceptCompletion();                     // Enter / Tab with the list open

    void SetText(const std::string& text);       // replaces everything, clears undo, marks it saved
    std::string Text() const;                    // as the file should be written (its line endings)
    const std::vector<std::string>& Lines() const { return m_Lines; }
    bool Dirty() const { return m_Revision != m_SavedRevision; }
    void MarkSaved() { m_SavedRevision = m_Revision; }
    int Revision() const { return m_Revision; }

    // Draws it filling `size` (0 = the rest of the window). Returns true while it has the keyboard focus.
    bool Draw(const char* id, ImVec2 size, const Gutter& gutter, ImFont* font);
    void GoToLine(int line, bool select = false);   // 1-based; scrolls it into view
    void Focus() { m_WantFocus = true; }
    void OpenFind() { m_FindOpen = true; m_FocusFind = true; }
    // The name under the mouse last frame (letters, digits, _ and . for fields), its line (1-based), or "" / 0
    const std::string& HoverWord() const { return m_HoverWord; }
    int HoverLine() const { return m_HoverLine; }
    Pos Caret() const { return m_Caret; }
    bool HasSelection() const { return m_Caret != m_Anchor; }

    // Commands (the keys run these; tests too)
    void SetCaret(Pos caret, Pos anchor) { m_Caret = Clamp(caret); m_Anchor = Clamp(anchor); }
    void SetCaret(Pos caret) { SetCaret(caret, caret); }
    void Type(const std::string& text);         // as typed: "\n" = Enter (auto-indent), others one character at a time (auto-dedent)
    void Paste(const std::string& text) { InsertText(text); }
    void Backspace();
    void Indent(bool out) { IndentLines(out); }
    void Comment() { ToggleComment(); }
    bool Find(const std::string& text, bool backwards = false, bool matchCase = false);
    void UndoStep() { Undo(); }
    void RedoStep() { Redo(); }
    std::string SelectedText() const { return Selected(); }
    static void SelfTest(const std::function<void(bool, const std::string&, const std::string&)>& check);

    // The engine's script tables (scene, ui, audio ...): coloured as Engine
    static std::vector<std::string>& EngineNames();
    // Colours one line from the state the line before left (0 = plain code; >0 inside a long comment, <0 inside a
    // long string; the long-bracket level is encoded): spans of [start, end) bytes and their kind
    struct Span { int Start, End; Tok Kind; };
    static void Highlight(const std::string& line, int& state, std::vector<Span>& out);

private:
    struct Snapshot { std::vector<std::string> Lines; Pos Caret, Anchor; int Revision = 0; };
    void Edit(int kind);                         // before a change: an undo step (kind 1 = typing, coalesced)
    void Changed();                              // after: revision, colours
    void InsertAt(Pos& at, const std::string& text);
    void Erase(Pos a, Pos b);
    void DeleteSelection();
    void InsertText(const std::string& text, bool typing = false);
    std::string Selected() const;
    void Restore(const Snapshot& s);
    void Undo();
    void Redo();
    void HandleKeys();
    void HandleMouse(const ImVec2& origin, float gutterW, float lineH, const Gutter& gutter);
    void IndentLines(bool out);
    void ToggleComment();
    void NewLine();
    void AutoDedent();
    bool FindNext(bool backwards);
    void EnsureVisible();
    void Recolor();

    float XOf(int line, int col) const;          // pixels from the text's left edge
    int ColAt(int line, float x) const;          // the boundary nearest x
    Pos Clamp(Pos p) const;
    int NextCol(int line, int col) const;        // the next / previous code point boundary
    int PrevCol(int line, int col) const;
    Pos WordLeft(Pos p) const;
    Pos WordRight(Pos p) const;
    std::pair<Pos, Pos> WordAt(Pos p) const;

    std::vector<std::string> m_Lines{ std::string() };
    std::vector<int> m_LineState;                // the highlighter's state at the start of each line
    std::vector<std::vector<Span>> m_Spans;
    bool m_Crlf = false;
    Pos m_Caret, m_Anchor;
    float m_WantX = -1.0f;                       // up / down keep this column
    int m_Revision = 0, m_SavedRevision = 0, m_RevCounter = 0;   // undoing back to the saved text is clean again
    std::vector<Snapshot> m_Undo, m_Redo;
    int m_LastEditKind = 0;
    double m_LastEditTime = 0.0;
    bool m_Selecting = false, m_WordSelect = false;
    bool m_EnsureVisible = false, m_WantFocus = false, m_Focused = false;
    int m_ScrollToLine = 0;
    float m_CharW = 7.0f, m_LineH = 16.0f, m_Scale = 1.0f;
    ImFont* m_Font = nullptr;
    std::string m_HoverWord;
    int m_HoverLine = 0;
    double m_BlinkStart = 0.0;
    float m_MaxWidth = 0.0f;

    bool m_PopupOpen = false;
    CompletionList m_Popup;
    int m_PopupSel = 0, m_PopupTop = 0;
    void DrawPopups(const ImVec2& caret, float lineH);   // caret: its top-left on screen
    ImVec2 m_PopupMin{ 0, 0 }, m_PopupMax{ 0, 0 };   // the list as drawn last frame (clicks on it pick an item)
    float m_PopupRowH = 0.0f;
    bool InCodeAt(int line, int col) const;      // not inside a comment or string (no completion there)

    bool m_FindOpen = false, m_FocusFind = false, m_FindCase = false;
    char m_Find[128] = {};
    bool m_GotoOpen = false;
    char m_Goto[16] = {};
};
