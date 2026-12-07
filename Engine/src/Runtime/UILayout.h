#pragma once
#include "Scripting/ScriptEngine.h"     // ScriptUIItem
#include "Core/Input.h"                 // TextEvent

#include <glm/glm.hpp>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

struct ImFont;

namespace Engine {

    // How laid-out UI looks. Sizes are in "units": pixels at a 720 px tall view (they scale with it).
    struct UITheme {
        glm::vec3 PanelColor{ 0.055f, 0.065f, 0.09f };  float PanelAlpha = 0.9f;
        std::string PanelImage;                         float PanelSlice = 0.0f;   // a 9-slice frame instead of a flat panel
        glm::vec3 BorderColor{ 1.0f };                  float BorderAlpha = 0.14f;
        glm::vec3 TitleColor{ 1.0f, 0.85f, 0.4f };      float TitleSize = 24.0f;
        glm::vec3 TextColor{ 0.93f, 0.94f, 0.96f };     float TextSize = 18.0f;
        glm::vec3 MutedColor{ 0.62f, 0.67f, 0.75f };
        glm::vec3 ButtonColor{ 0.16f, 0.2f, 0.3f };     glm::vec3 AccentColor{ 0.25f, 0.45f, 0.85f };
        float ButtonTextSize = 19.0f, ButtonHeight = 36.0f;
        float Padding = 14.0f, Spacing = 8.0f, Rounding = 8.0f;
        glm::vec3 SlotColor{ 0.1f, 0.12f, 0.16f };      float SlotSize = 64.0f;
        std::string SlotImage;                          float SlotSlice = 0.0f;
        std::string ButtonImage;                        float ButtonSlice = 0.0f;  // a 9-slice frame for buttons and tabs, tinted by their face colour
        float TooltipWidth = 320.0f;
    };

    // The pointer over the view (0..1, top left origin) and its buttons this frame
    struct UIPointerState {
        float X = 0.0f, Y = 0.0f;
        bool Inside = false, Down = false, RightDown = false;
        float Wheel = 0.0f;                      // notches this frame, + = away from the user (scroll up)
    };

    // Gamepad / keyboard navigation this frame: which UI controls are held (edges and repeats are worked out
    // inside). ScriptEngine fills it from the input actions ui_up / ui_down / ui_left / ui_right / ui_confirm /
    // ui_back / ui_secondary; the Game's pause menu from the devices directly (UINavFromDevices).
    struct UINavInput {
        bool Up = false, Down = false, Left = false, Right = false;
        bool Confirm = false, Back = false, Secondary = false;
        bool Gamepad = false;                    // the device used last is a gamepad (the focus shows at once)
    };
    // Arrows / Enter / Escape and the pad's D-pad, left stick, A / B / X, read straight from Core/Input
    UINavInput UINavFromDevices(bool withBack = true);

    struct UITextOptions {
        float Size = 0.0f;                       // 0: the theme's text size
        bool HasColor = false; glm::vec3 Color{ 1.0f };
        float Alpha = 1.0f;
        int Align = 0;                           // 0 left, 1 centre, 2 right (within the width)
        bool Bold = false, Wrap = true, Shadow = false, Muted = false;
        float Width = 0.0f;                      // 0: what the container has left
    };

    struct UIPanelOptions {
        float X = 0.5f, Y = 0.5f;                // anchor point, 0..1 of the view
        glm::vec2 Pivot{ 0.5f };                 // which point of the panel sits there (0,0 top left, 1,1 bottom right)
        float W = 400.0f, H = 0.0f;              // units; 0 = as wide / tall as the content (an auto-width panel doesn't wrap text)
        std::string Title;
        bool Close = false;                      // an x in the corner
        float Padding = -1.0f;                   // < 0: the theme's
        bool HasColor = false; glm::vec3 Color{ 0.0f };
        float Alpha = -1.0f;
        std::string Image; float Slice = -1.0f;
        // Transitions: with Anim set, the panel plays it in when it appears (it wasn't drawn last frame) and out
        // when Open turns false: it keeps drawing while it goes (taking no input), then draws nothing until Open
        // is true again. Anim: "fade", "slide_up" / "slide_down" / "slide_left" / "slide_right" (from 40 units away,
        // fading), "pop" (from 80% size). Ease: a UIEase name ("" = "back" for pop, "out" for the rest).
        bool Open = true;
        std::string Anim;
        float AnimTime = 0.2f;
        std::string Ease;
        // Right to left: "" / "auto" = the context's direction (UIContext::SetDirection: auto = the language's), "rtl"
        // mirrors the panel (rows run right to left, text lines up on the right, bars fill from the right, the close
        // button and scroll bars go left; text fields and their text stay as typed), "ltr" never. MirrorPlace: a
        // mirrored panel's anchor is mirrored too (X -> 1 - X, pivot likewise), so a HUD on the left moves right.
        std::string Dir;
        bool MirrorPlace = true;
    };
    bool UIDirKnown(const std::string& dir);     // "", "auto", "ltr", "rtl"

    // Easing curves for UI motion, t 0..1 -> 0..1 (back and elastic overshoot): linear, in, out, in_out (cubic),
    // smooth, back, elastic, bounce. False for an unknown name.
    bool UIEase(const std::string& name, float t, float& out);
    bool UIPanelAnimKnown(const std::string& name);   // "", "none" or one of the panel animations

    struct UIButtonOptions {
        std::string Id;                          // default: the label (repeats in one panel are told apart by order)
        float W = 0.0f, H = 0.0f;                // 0: fit the label / the theme's height
        bool Fill = false;                       // as wide as the container has left
        float Size = 0.0f;
        bool HasColor = false; glm::vec3 Color{ 0.0f };
        bool Disabled = false, Selected = false;
        std::string Tooltip;
        bool DefaultFocus = false;               // gamepad / keyboard navigation starts here in its panel
    };

    struct UISlotOptions {
        std::string Icon;                        // image path, empty = an empty slot
        int Count = 0;                           // shown in the corner when > 1
        float Size = 0.0f;
        std::string Tooltip;
        bool Draggable = false;                  // the icon can be dragged to another slot
        bool Accept = true;                      // things can be dropped here
        bool Highlight = false;
        bool HasColor = false; glm::vec3 Color{ 0.0f };
        float IconAlpha = 1.0f;
        bool DefaultFocus = false;
    };

    // A horizontal slider (ui.slider): drag it, or Left / Right while it has the navigation focus
    struct UISliderOptions {
        float Min = 0.0f, Max = 1.0f;
        float Step = 0.0f;                       // values snap to it; 0: free (Left / Right then move a 20th)
        float W = 0.0f, H = 0.0f;                // 0: as wide as the container has left / 24
        bool Disabled = false;
        std::string Text;                        // drawn over the track (e.g. "75%")
        bool HasColor = false; glm::vec3 Color{ 0.0f };
        std::string Tooltip;
        bool DefaultFocus = false;
    };
    struct UISliderResult {
        float Value = 0.0f;
        bool Changed = false;
    };

    // A one-line text field (ui.input)
    enum class UIInputFilter : int { Any = 0, Integer = 1, Decimal = 2, Name = 3 };   // Name: letters, digits, _ and -
    struct UIInputOptions {
        float W = 0.0f;                          // 0: as wide as the container has left
        float H = 0.0f;                          // 0: the theme's button height
        float Size = 0.0f;                       // text size; 0: the theme's
        std::string Hint;                        // shown greyed while the field is empty
        int MaxLength = 0;                       // characters; 0: no limit
        bool Password = false;                   // shown as *
        UIInputFilter Filter = UIInputFilter::Any;
        bool Disabled = false;
        bool Focus = false;                      // take the keyboard focus when this turns true
        bool SelectAll = true;                   // focus by Tab or Focus selects the whole text
        bool KeepFocus = false;                  // Enter submits and keeps typing (a chat line)
        std::string Tooltip;
        bool DefaultFocus = false;
        // Multi-line: Enter starts a new line (Ctrl+Enter submits), Up / Down move by line, the text wraps at the width
        // (Wrap) and scrolls (wheel, caret); H defaults to Lines lines. Not with Password.
        bool Multiline = false;
        int Lines = 4;
        bool Wrap = true;
        // The on-screen keyboard (for gamepads): 0 = when the field is opened with the pad, 1 = always, 2 = never
        int Keyboard = 0;
    };
    struct UIInputResult {
        std::string Text;                        // the text now (edits included)
        bool Changed = false;                    // differs from what was passed in
        bool Submitted = false;                  // Enter was pressed this frame
        bool Cancelled = false;                  // Escape: the text went back to what it was when focused
        bool Focused = false;                    // has the keyboard focus after this frame's keys
    };

    struct UISlotResult {
        bool Clicked = false, RightClicked = false, Hovered = false;
        bool Dropped = false;                    // a drag from another slot ended here this frame
        bool DragStarted = false;                // a drag from this slot began this frame
    };

    // Immediate-mode laid-out UI (ui.begin_panel, ui.label, ui.slot ... in Lua). Every frame the script
    // calls the widgets again; this places them (panels, rows, scroll regions), answers hover / click /
    // drag questions from the pointer, and writes ScriptUIItems, which the app draws over the view.
    // Positions inside panels are in units (see UITheme); items go out in 0..1 of the view.
    // Hover goes only to the topmost panel under the pointer (as of the last frame, since later panels
    // are drawn on top). Buttons click on release. Tooltips appear after a short hover.
    class UIContext {
    public:
        UITheme Theme;

        void SetFonts(ImFont* bold, ImFont* regular) { m_Bold = bold; m_Regular = regular; }
        void Reset();                            // forget panels, scroll, drags (a new game)

        void BeginFrame(std::vector<ScriptUIItem>& out, float aspect, const UIPointerState& pointer, float dt);
        // Tooltips and the dragged icon go on top; containers left open are closed (returns their count)
        int EndFrame();

        // ---- containers (each Begin needs its End)
        bool BeginPanel(const std::string& id, const UIPanelOptions& o);   // returns false when its x was clicked
        float PanelAnimation(const std::string& id) const;   // a transition's progress 0 (gone) .. 1 (in); -1: none seen
        // A value easing towards `target` over `seconds` (UI time, so it pauses with the game); a new target starts
        // from where it is now. The first call returns the target (or `from` if given).
        float TweenTo(const std::string& id, float target, float seconds, const std::string& ease, const float* from = nullptr);
        void EndPanel();
        void BeginRow(float spacing = -1.0f);    // children side by side, centred vertically
        void EndRow();
        void BeginScroll(const std::string& id, float height);   // wheel / bar scrolling, contents clipped
        void BeginColumn(float width);           // children stacked, `width` wide (e.g. side by side in a row)
        void EndColumn();
        void EndScroll();
        bool InContainer() const { return !m_Stack.empty(); }

        // ---- widgets (inside a container)
        void Label(const std::string& text, const UITextOptions& o);
        bool Button(const std::string& label, const UIButtonOptions& o);
        void Image(const std::string& path, float w, float h, const glm::vec3& color, float alpha);
        void Bar(float fraction, float w, float h, const glm::vec3& color, const glm::vec3& back, const std::string& text);
        UISlotResult Slot(const std::string& id, const UISlotOptions& o);
        int Tabs(const std::string& id, const std::vector<std::string>& labels, int current);
        void Space(float h);
        void Separator();
        void Tooltip(const std::string& text);   // for the widget just placed, when it is hovered
        UIInputResult Input(const std::string& id, const std::string& text, const UIInputOptions& o);
        UISliderResult Slider(const std::string& id, float value, const UISliderOptions& o);

        // ---- gamepad / keyboard navigation. One widget (button, slot, text field, slider) has the navigation
        // focus; directions move it to the nearest widget that way (in its panel first), Tab / Shift+Tab through
        // the draw order, Confirm presses it (a text field starts typing, a draggable slot is picked up and put
        // down on another), Secondary right-clicks a slot, Back closes the panel it is in (if it has close), or
        // is left for ui.back(). The focus ring shows only after a navigation input (or when the pad was used
        // last) and hides when the pointer moves. A panel that appears takes the focus (its default widget).
        void SetNav(const UINavInput& n) { m_NavIn = n; }    // before BeginFrame
        // Accessibility: panels open and close at once (no slide / pop / fade)
        void SetReduceMotion(bool on) { m_ReduceMotion = on; }
        bool ReduceMotion() const { return m_ReduceMotion; }
        bool NavVisible() const { return m_NavVisible; }
        bool NavFocusedLast() const { return m_NavVisible && !m_LastId.empty() && m_LastId == m_NavId; }  // the widget just placed
        bool ConsumeBack();                      // ui.back(): Back was pressed this frame and nothing used it yet
        bool WantsBack() const { return m_WantsBack; }   // last frame a closable panel was up or a script asked for Back
        void FocusDefault() { m_NavId.clear(); m_NavPickDefault = true; }

        // ---- typing. This frame's key presses and characters, in order (before BeginFrame). While a text field
        // has the focus, games should ignore the keyboard (ScriptEngine masks its keys and actions).
        void SetTextEvents(const std::vector<TextEvent>& events) { m_TextEvents = events; }
        // IME composition (before BeginFrame): the text being composed and its cursor (code points), drawn underlined
        // at the focused field's caret until the IME commits it (as characters) or drops it. "" = none.
        void SetPreedit(const std::string& text, int cursor) { m_Preedit = text; m_PreeditCursor = cursor; }
        const std::string& Preedit() const { return m_Preedit; }
        // Where the focused field's caret was drawn (0..1 of the view; h = its height): the IME puts its candidate
        // list there. False when no field has the focus.
        bool ImeCaret(float& x, float& y, float& h) const;
        // Right-to-left layouts: "auto" (the current language's direction, Localization), "ltr" or "rtl"
        void SetDirection(const std::string& dir);
        const std::string& Direction() const { return m_Dir; }
        bool RightToLeft() const;                // what "auto" panels do now
        bool Mirrored() const { return m_MirrorNow; }   // inside a mirrored panel
        bool KeyboardFocused() const { return !m_FocusId.empty(); }
        // A field has the focus now, or had it when this frame began (its Escape or Enter is the field's, not the game's)
        bool WantsKeyboard() const { return !m_FocusId.empty() || m_FocusAtBegin; }
        void Unfocus() { m_FocusId.clear(); }
        void SetHot(const std::string& id) { if (!m_HotFromNav) m_HotId = id; }

        // ---- queries
        void LastRect(float& x, float& y, float& w, float& h) const;   // the widget just placed, 0..1 of the view
        bool WantsMouse() const;                 // the pointer is over UI (or dragging): the game should ignore it
        bool Dragging() const { return m_Dragging; }
        bool DragEndedLastFrame() const { return m_DragEndedLast; }
        void AddBlocker(float x, float y, float w, float h);   // 0..1 of the view: a ui.button outside the layout
        float TextWidth(const std::string& text, float size, bool bold);   // units, one line, markup removed
        glm::vec2 TextSize(const std::string& text, float width, float size, bool bold);   // wrapped at width (0: line breaks only)
        bool HasGlyphs(const std::string& text, bool bold);   // every character (but spaces) is in the font: no stand-ins

    private:
        struct Rect {
            float X = 0, Y = 0, W = 0, H = 0;
            bool Contains(float px, float py) const { return px >= X && px <= X + W && py >= Y && py <= Y + H; }
        };
        struct Rigid { size_t First = 0, End = 0; float X = 0, W = 0; };   // items moved as one when mirrored
        struct Box {
            enum class Kind { Panel, Row, Scroll, Column } K = Kind::Panel;
            std::string Id;
            float X = 0, Y = 0, W = 0;           // content area (top left, width)
            float CurX = 0, CurY = 0;            // where the next child goes
            float LineH = 0;                     // rows: the tallest child so far
            float Spacing = 8;
            float StartY = 0;                    // panels / scroll: where the content began
            Rect Outer;                          // the panel or scroll region on screen
            std::vector<size_t> Patch;           // panels: background items whose height is set at End
            std::vector<std::tuple<size_t, float>> Children;   // rows: (first item, height) per child, centred at End
            std::string RowKey;                  // rows: which row this is (its panel and its place in it), to remember its centring
            std::vector<float> Pre;              // rows: the centring each child was placed with (last frame's)
            size_t ClipItem = 0;
            float Padding = 0;
            float Scroll = 0;
            std::string ScrollId;                // scroll regions: the key of their offset
            size_t ItemStart = 0;                // rows: the first item of the row
            bool AutoH = false;                  // panels: as tall as their content
            bool AutoW = false;                  // panels: as wide as their content
            float MaxRight = 0;                  // the right edge of the widest child (auto width)
            // panels with a transition: what EndPanel does to their items
            size_t FirstItem = 0;
            bool Animated = false, Discard = false;
            float FxAlpha = 1.0f, FxDx = 0.0f, FxDy = 0.0f, FxScale = 1.0f;
            // right to left (panels): mirrored, and what was in effect outside it
            bool Mirror = false, OuterMirror = false;
            float OuterAxis = 0.0f, OuterPX = 0.0f;
            std::vector<Rigid> OuterRigid;
        };
        struct PanelAnim { float T = 0.0f; };
        std::unordered_map<std::string, PanelAnim> m_PanelAnims;
        std::unordered_set<std::string> m_AnimDrawn, m_PrevAnimDrawn;   // animated panels drawn this / last frame
        bool m_Inert = false;                    // inside a closing panel: no hover, focus or closing
        struct Tween { float From = 0, To = 0, Start = 0, Duration = 0; std::string Ease; };
        std::unordered_map<std::string, Tween> m_Tweens;

        // Emitting items (units in, 0..1 of the view out)
        ScriptUIItem& Emit(ScriptUIItem::Type type, float x, float y, float w, float h);
        void EmitText(const std::string& text, float x, float y, float size, const glm::vec3& color, float alpha, bool bold, bool shadow, int align = 0);
        void EmitImage(const std::string& path, float x, float y, float w, float h, const glm::vec3& color, float alpha, float slice);
        void EmitFrame(const Rect& r, const glm::vec3& color, float alpha, const std::string& image, float slice, float rounding);

        Rect Place(float w, float h);            // the next slot in the current container
        float Avail() const;                     // width the current container has left
        bool Hover(const Rect& r) const;
        std::string MakeId(const std::string& base);
        const std::string& CurrentPanel() const;
        Rect Clip() const;
        ImFont* FontFor(bool bold);
        float Measure(const std::string& text, float size, bool bold);
        bool m_RawText = false;                  // a text field draws what was typed: no {@key} expansion (Localization)
        // Right to left: panels lay out as usual with the pointer mirrored into them (m_PX), and EndPanel mirrors their
        // items about the panel's middle; groups that must not be reflected (text fields) are moved as a whole
        std::string m_Dir = "auto";
        bool m_MirrorNow = false;                // inside a mirrored panel
        float m_MirrorAxis = 0.0f;               // its left + right (units): x -> axis - x
        float m_RawPX = 0.0f;                    // the pointer as it is on screen (m_PX is mirrored inside such panels)
        std::vector<Rigid> m_Rigid;              // this panel's groups moved, not reflected
        std::string m_Preedit;
        int m_PreeditCursor = 0;
        bool m_ImeWanted = false;
        float m_ImeX = 0, m_ImeY = 0, m_ImeH = 0;
        // One line of a text field as shown when it holds right-to-left text (or its paragraph is right to left):
        // shaped and in display order, with each logical code point's leading / trailing edge (units from the line's
        // left), for the caret, clicks and the selection
        struct BidiLine {
            bool Active = false, Rtl = false;
            std::string Visual;
            std::vector<float> Lead, Trail;      // per logical code point
            std::vector<size_t> Bytes;           // per boundary 0..n: byte offset in the line
            float Width = 0.0f;
            float CaretX(size_t byteInLine) const;
            size_t Nearest(float x) const;       // the byte offset of the boundary nearest x
        };
        BidiLine MapLine(const std::string& line, float size, bool paragraphRtl);
        void MirrorItems(size_t first, float axis, const std::vector<Rigid>& rigid);
        void PanelFx(const Box& b);
        float Advance(uint32_t cp, float size, bool bold);
        glm::vec2 LayoutText(const std::string& text, float x, float y, float width, const UITextOptions& o, bool emit);

        ImFont* m_Bold = nullptr;
        ImFont* m_Regular = nullptr;
        std::vector<ScriptUIItem>* m_Out = nullptr;
        float m_VW = 1280.0f;                    // view width in units (the height is 720)
        float m_Dt = 0.0f;

        // pointer, in units
        float m_PX = 0, m_PY = 0, m_Wheel = 0;
        bool m_Inside = false, m_Down = false, m_PrevDown = false, m_Pressed = false, m_Released = false;
        bool m_RightDown = false, m_PrevRightDown = false, m_RightPressed = false;

        std::vector<Box> m_Stack;
        std::vector<Rect> m_Clips;
        Rect m_Last;
        std::string m_LastId;
        std::unordered_map<std::string, int> m_IdCount;          // this frame: repeats of an id
        // Rows centre shorter children vertically, which is only known at end_row. Each row keeps the offsets it ended
        // with last frame and places its children there at once, so what the pointer is tested against is where they
        // are drawn (a layout that changes is a frame late, like panel hovering)
        std::unordered_map<std::string, std::vector<float>> m_RowDy, m_PrevRowDy;
        std::unordered_map<std::string, int> m_RowCount;          // this frame: rows begun per panel
        float RowPre(const Box& row) const;      // the centring offset for the next child of a row

        // panels: last frame's (in draw order) and this frame's; their measured heights
        std::vector<std::pair<std::string, Rect>> m_Panels, m_PrevPanels;
        std::vector<Rect> m_Blockers, m_PrevBlockers;
        std::unordered_map<std::string, float> m_PanelHeight, m_PanelWidth;
        void CloseTop();                         // end whatever container is innermost
        void ChildDone(float x, float y, float w, float h, size_t firstItem);   // a nested container ended: advance its parent
        std::string m_HoverPanel;
        std::unordered_map<std::string, float> m_ScrollOffset, m_ScrollContent;

        // interaction
        std::string m_ActiveId;                  // pressed on this widget, button still down
        std::string m_RightActiveId;
        float m_PressX = 0, m_PressY = 0;
        bool m_Dragging = false, m_DragEnded = false, m_DragEndedLast = false;
        std::string m_DragId, m_DragIcon;
        std::string m_HotId, m_PrevHotId;        // hovered widget (tooltips)
        float m_HotTime = 0.0f;
        std::string m_TooltipText, m_PendingTooltip;

        // text fields: the one with the keyboard focus edits its own copy until it lets go
        std::vector<TextEvent> m_TextEvents;
        std::string m_FocusId, m_FocusRequest;   // request: Tab moved here (taken when that field is drawn)
        std::string m_EditText, m_EditOriginal, m_EditReturned;
        size_t m_Caret = 0, m_Anchor = 0;        // byte offsets on code point boundaries
        float m_ScrollX = 0.0f, m_Blink = 0.0f;
        bool m_FocusSeen = false, m_FocusAtBegin = false, m_PressOnFocus = false;
        int m_TabMove = 0;
        std::vector<std::string> m_InputOrder;   // fields this frame, in order (Tab)
        std::unordered_set<std::string> m_FocusAsks, m_PrevFocusAsks;
        void TakeFocus(const std::string& id, const std::string& text, bool selectAll);
        std::unordered_map<std::string, float> m_InputScrollY;   // multi-line fields: how far each is scrolled
        float m_CaretPx = -1.0f;                 // Up / Down keep this x (-1: take the caret's)
        float m_Time = 0.0f;                     // since the context began (double-clicks)
        std::string m_LastClickId;
        float m_LastClickTime = -10.0f, m_LastClickX = 0.0f, m_LastClickY = 0.0f;
        bool m_WordDrag = false;                 // a double-click selected a word: dragging doesn't move the caret

        // the on-screen keyboard of the focused field (gamepads): drawn on top at EndFrame, moved by the pad's
        // directions, A presses the key under the cursor, X = Backspace, B cancels
        std::string m_OskId;                     // the field it types into ("" = closed)
        int m_OskRow = 1, m_OskCol = 0;          // the cursor
        bool m_OskShift = false, m_OskNav = false, m_OskConfirm = false;
        Rect m_OskPanel;
        void OpenOsk(const std::string& id, bool byPad) { m_OskId = id; m_OskNav = byPad; m_OskShift = false; m_OskRow = 1; m_OskCol = 0; }
        Rect OskKeyRect(int key) const;
        void OskMove(int dx, int dy);
        void OskPress(int key, bool multiline, std::vector<TextEvent>& out);
        void DrawOsk();
    public:
        // The on-screen keyboard while it is open (0..1 of the view)
        bool OnScreenKeyboard(float& x, float& y, float& w, float& h) const;
    private:

        // navigation: last frame's focusable widgets (in draw order) decide where a move goes
        enum class NavKind : uint8_t { Button, Slot, Input, Slider };
        struct NavItem {
            std::string Id;
            Rect R;                              // on screen (rows' centring applied)
            int Panel = -1;                      // index into that frame's m_Panels
            NavKind Kind = NavKind::Button;
            bool Default = false, Disabled = false;
            std::string ScrollId;                // the innermost scroll region holding it
            float ContentY = 0.0f;               // its top inside that region's content (unscrolled)
            size_t OutIndex = 0;                 // the first item written for it (rows shift it)
            bool Mirrored = false;               // in a mirrored panel (a slider's Left / Right swap)
        };
        // Registers the widget just placed; true if it has the navigation focus and the ring is showing
        bool NavItemHere(const std::string& id, const Rect& r, NavKind kind, bool isDefault, bool disabled = false);
        void NavRing(const Rect& r);             // the focus ring round a widget
        void NavBegin();                         // BeginFrame: edges, repeats, moves
        void NavEnd();                           // EndFrame: what the next frame starts from
        const NavItem* PrevNavItem(const std::string& id) const;
        std::string NavDefaultId() const;        // in the topmost panel of last frame with focusable widgets
        std::string NavMove(int dx, int dy) const;

        UINavInput m_NavIn, m_NavPrev;
        bool m_ReduceMotion = false;
        float m_NavRepeat[4] = {};               // up, down, left, right: time to the next repeat
        std::vector<NavItem> m_NavItems, m_PrevNavItems;
        std::string m_NavId;                     // the focused widget
        std::string m_NavActivate, m_NavSecondary;   // pressed this frame (that widget acts when drawn)
        int m_NavAdjust = 0;                     // Left / Right on a slider: -1 / +1 this frame
        std::string m_NavScrollTo;               // bring it into view (its scroll region, when drawn)
        bool m_NavVisible = false, m_NavPickDefault = false;
        bool m_BackPressed = false, m_BackUsed = false, m_WantsBack = false, m_BackAsked = false;
        std::string m_BackPanel;                 // the panel Back closes this frame
        std::vector<std::string> m_ClosablePanels;
        bool m_NavCarry = false;                 // a slot's icon picked up by Confirm (put down by Confirm on another)
        Rect m_NavRect;                          // the focused widget this frame (the carried icon goes there)
        bool m_NavSeen = false;
        float m_PrevPX = -1e6f, m_PrevPY = -1e6f;
        bool m_HotFromNav = false;               // m_HotId is the navigation focus (tooltips go by the widget)
        bool m_PtrMoved = false;
        std::string m_NavPreferPanel;            // a panel that just appeared: the default focus goes in it
    };

} // namespace Engine
