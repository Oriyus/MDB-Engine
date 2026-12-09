// Lua bindings: ui.* (positional and laid-out UI) (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindUIApi() {
        sol::state& lua = *Lua;
        (void)lua;
        // ---- ui: drawn over the game view this frame, in call order. x, y, w, h are 0..1 of the view
        sol::table ui = lua.create_named_table("ui");
        auto push = [this](ScriptUIItem item) { if (UI.size() < 1024) UI.push_back(std::move(item)); };
        auto style = [](const sol::optional<sol::table>& opts, ScriptUIItem& it) {
            if (!opts) return;
            it.Color = opts->get_or<glm::vec3>("color", it.Color);
            it.Alpha = opts->get_or<float>("alpha", it.Alpha);
            it.Rounding = opts->get_or<float>("rounding", it.Rounding);
            it.Size = opts->get_or<float>("size", it.Size);
            it.TextColor = opts->get_or<glm::vec3>("text_color", it.TextColor);
        };

        ui.set_function("text", [push, style](const std::string& text, float x, float y, sol::optional<sol::table> opts) {
            ScriptUIItem t;
            t.Text = text;
            t.X = x;
            t.Y = y;
            style(opts, t);
            if (opts) {
                const std::string align = opts->get_or<std::string>("align", "left");
                t.Align = align == "center" ? 1 : align == "right" ? 2 : 0;
                t.Regular = opts->get<sol::optional<bool>>("regular").value_or(t.Regular);   // the regular font
                t.Shadow = opts->get<sol::optional<bool>>("shadow").value_or(t.Shadow);
            }
            push(std::move(t));
        });
        ui.set_function("rect", [push, style](float x, float y, float w, float h, sol::optional<sol::table> opts) {
            ScriptUIItem r;
            r.Kind = ScriptUIItem::Type::Rect;
            r.X = x; r.Y = y; r.W = w; r.H = h;
            style(opts, r);
            push(std::move(r));
        });
        // ---- option readers for the laid-out widgets
        auto optF = [](const sol::optional<sol::table>& t, const char* k, float d) { return t ? t->get<sol::optional<float>>(k).value_or(d) : d; };
        auto optB = [](const sol::optional<sol::table>& t, const char* k, bool d) { return t ? t->get<sol::optional<bool>>(k).value_or(d) : d; };
        auto optS = [](const sol::optional<sol::table>& t, const char* k, const std::string& d) {
            return t ? t->get<sol::optional<std::string>>(k).value_or(d) : d;
        };
        auto optV = [](const sol::optional<sol::table>& t, const char* k, glm::vec3& out) {
            if (!t) return false;
            auto v = t->get<sol::optional<glm::vec3>>(k);
            if (v) out = *v;
            return (bool)v;
        };
        auto tableAt = [](const sol::variadic_args& va, size_t i) -> sol::optional<sol::table> {
            if (i < va.size() && va[i].get_type() == sol::type::table) return va[i].as<sol::table>();
            return sol::nullopt;
        };
        auto isPlaced = [](const sol::variadic_args& va, size_t minArgs) {   // the older form: positions first
            return va.size() >= minArgs && va[0].get_type() == sol::type::number;
        };

        // A filled bar. Laid out: ui.bar(fraction [, opts]). Placed: ui.bar(x, y, w, h, fraction [, opts]):
        // the back over the whole rect, the colour over `fraction` of it (from the left)
        ui.set_function("bar", [this, push, style, optF, optS, optV, tableAt, isPlaced](sol::variadic_args va) {
            if (isPlaced(va, 5)) {
                const float x = va[0].as<float>(), y = va[1].as<float>(), w = va[2].as<float>(), h = va[3].as<float>();
                const float fraction = va[4].as<float>();
                const sol::optional<sol::table> opts = tableAt(va, 5);
                ScriptUIItem back;
                back.Kind = ScriptUIItem::Type::Rect;
                back.X = x; back.Y = y; back.W = w; back.H = h;
                back.Color = glm::vec3(0.1f);
                back.Alpha = 0.6f;
                if (opts) {
                    back.Color = opts->get_or<glm::vec3>("back", back.Color);
                    back.Rounding = opts->get_or<float>("rounding", back.Rounding);
                }
                ScriptUIItem fill = back;
                fill.Color = glm::vec3(0.3f, 0.85f, 0.4f);
                fill.Alpha = 1.0f;
                style(opts, fill);
                fill.W = w * std::clamp(fraction, 0.0f, 1.0f);
                push(std::move(back));
                if (fill.W > 0.0f) push(std::move(fill));
                return;
            }
            const float fraction = va.size() > 0 ? va[0].as<float>() : 0.0f;
            const sol::optional<sol::table> opts = tableAt(va, 1);
            glm::vec3 color(0.3f, 0.85f, 0.4f), back(0.1f);
            optV(opts, "color", color);
            optV(opts, "back", back);
            UIC.Bar(fraction, optF(opts, "w", 0.0f), optF(opts, "h", 0.0f), color, back, optS(opts, "text", ""));
        });
        // Laid out: ui.image(path [, opts]). Placed: ui.image(path, x, y, w [, h] [, opts])
        // ui.map(image, x, y, size [, { center = { u, v }, span, rotation, circle, width, explored, color, alpha }]): a part of
        // a map picture in a disc (or square) size px across round x, y: center = the picture's point in the middle, span =
        // the share of the picture across (its height for a rectangle), rotation = radians the picture turns (clockwise);
        // width = px: a rectangle that wide and size tall (not a disc); explored = true: what the player hasn't explored
        // (minimap.reveal) is covered over
        ui.set_function("map", [push, optF, optB, optV](const std::string& image, float x, float y, float size, sol::optional<sol::table> opts) {
            ScriptUIItem m;
            m.Kind = ScriptUIItem::Type::Map;
            m.Text = image;
            m.X = x; m.Y = y; m.Size = size;
            if (opts) {
                if (sol::optional<sol::table> c = (*opts)["center"]; c) m.MapView = glm::vec3(c->get<sol::optional<float>>(1).value_or(0.5f), c->get<sol::optional<float>>(2).value_or(0.5f), m.MapView.z);
                m.MapView.z = std::max(optF(opts, "span", 1.0f), 1e-4f);
                m.Rotation = optF(opts, "rotation", 0.0f);
                m.W = std::max(optF(opts, "width", 0.0f), 0.0f);
                m.Circle = m.W > 0.0f ? false : optB(opts, "circle", true);
                optV(opts, "color", m.Color);
                m.Alpha = optF(opts, "alpha", 1.0f);
            }
            const bool explored = opts && optB(opts, "explored", false);
            ScriptUIItem fog = m;
            push(std::move(m));
            if (explored) {                               // the fog: unexplored cells dark over the picture
                fog.Text = "dyn:explored:" + image.substr(0, image.find('?'));
                fog.Color = glm::vec3(1.0f);
                push(std::move(fog));
            }
        });
        // ui.shape(name, x, y, size [, { color, alpha, rotation, outline }]): an icon size px tall round x, y: dot, ring,
        // diamond, square, triangle, arrow, star, exclaim, question, or an image path; rotation radians clockwise
        ui.set_function("shape", [push, optF, optV](const std::string& name, float x, float y, float size, sol::optional<sol::table> opts) {
            ScriptUIItem s;
            s.Kind = ScriptUIItem::Type::Shape;
            s.Text = name;
            s.X = x; s.Y = y; s.Size = size;
            optV(opts, "color", s.Color);
            s.Alpha = optF(opts, "alpha", 1.0f);
            s.Rotation = optF(opts, "rotation", 0.0f);
            s.Thickness = optF(opts, "outline", name == "ring" ? 0.0f : 1.5f);   // a ring: its width (0 = a quarter of its size)
            push(std::move(s));
        });
        ui.set_function("image", [this, push, style, optF, optV, tableAt, isPlaced](const std::string& path, sol::variadic_args va) {
            if (isPlaced(va, 3)) {
                ScriptUIItem img;
                img.Kind = ScriptUIItem::Type::Image;
                img.Text = path;
                img.X = va[0].as<float>(); img.Y = va[1].as<float>(); img.W = va[2].as<float>();
                sol::optional<sol::table> opts;
                if (va.size() > 3) {
                    if (va[3].get_type() == sol::type::number) img.H = va[3].as<float>();
                    else opts = tableAt(va, 3);
                }
                if (!opts) opts = tableAt(va, 4);
                style(opts, img);
                img.Slice = optF(opts, "slice", 0.0f);   // a 9-slice frame: this many texture pixels kept on each side
                push(std::move(img));
                return;
            }
            const sol::optional<sol::table> opts = tableAt(va, 0);
            glm::vec3 color(1.0f);
            optV(opts, "color", color);
            UIC.Image(path, optF(opts, "w", 64.0f), optF(opts, "h", 0.0f), color, optF(opts, "alpha", 1.0f));
        });
        // Laid out: ui.button(label [, opts]) -> clicked (on release). Placed: ui.button(label, x, y, w, h [, opts])
        // -> clicked (on press), drawn where it is told
        ui.set_function("button", [this, push, style, optF, optB, optS, optV, tableAt, isPlaced](const std::string& label, sol::variadic_args va) {
            if (isPlaced(va, 4)) {
                const float x = va[0].as<float>(), y = va[1].as<float>(), w = va[2].as<float>(), h = va[3].as<float>();
                ScriptUIItem b;
                b.Kind = ScriptUIItem::Type::Button;
                b.Text = label;
                b.X = x; b.Y = y; b.W = w; b.H = h;
                b.Color = glm::vec3(0.16f, 0.2f, 0.3f);
                b.Alpha = 0.92f;
                b.Rounding = 10.0f;
                b.Size = 28.0f;
                style(tableAt(va, 4), b);
                b.Image = optS(tableAt(va, 4), "image", "");   // a 9-slice frame tinted by color, instead of the rounded face
                b.Slice = optF(tableAt(va, 4), "slice", 0.0f);
                b.Hovered = PtrInside && PtrX >= x && PtrX <= x + w && PtrY >= y && PtrY <= y + h;
                b.Pressed = b.Hovered && PtrDown;
                const bool clicked = b.Hovered && PtrClicked;
                push(std::move(b));
                UIC.AddBlocker(x, y, w, h);          // ui.wants_mouse() over it
                return clicked;
            }
            const sol::optional<sol::table> opts = tableAt(va, 0);
            UIButtonOptions o;
            o.Id = optS(opts, "id", "");
            o.W = optF(opts, "w", 0.0f);
            o.H = optF(opts, "h", 0.0f);
            o.Fill = optB(opts, "fill", false);
            o.Size = optF(opts, "size", 0.0f);
            o.HasColor = optV(opts, "color", o.Color);
            o.Disabled = optB(opts, "disabled", false);
            o.Selected = optB(opts, "selected", false);
            o.Tooltip = optS(opts, "tooltip", "");
            o.DefaultFocus = optB(opts, "default_focus", false);
            return UIC.Button(label, o);
        });
        ui.set_function("mouse", [this]() { return std::make_tuple(PtrX, PtrY, PtrInside); });
        // ui.pointer() -> { x, y, inside, down, right_down, clicked (pressed this frame), wheel (notches, + = away) }:
        // the pointer over the view this frame, as the UI sees it (simulated in tests)
        ui.set_function("pointer", [this]() {
            return Lua->create_table_with("x", PtrX, "y", PtrY, "inside", PtrInside, "down", PtrDown,
                "right_down", PtrRightDown, "clicked", PtrClicked, "wheel", PtrInside ? PtrWheel : 0.0f);
        });

        // ---- laid-out UI: panels, rows, scroll regions and the widgets inside them (Runtime/UILayout.h)
        ui.set_function("begin_panel", [this, optF, optB, optS, optV](const std::string& id, sol::optional<sol::table> opts) {
            static const std::unordered_map<std::string, glm::vec2> anchors = {
                { "center", { 0.5f, 0.5f } }, { "top", { 0.5f, 0.0f } }, { "bottom", { 0.5f, 1.0f } },
                { "left", { 0.0f, 0.5f } }, { "right", { 1.0f, 0.5f } }, { "topleft", { 0.0f, 0.0f } },
                { "topright", { 1.0f, 0.0f } }, { "bottomleft", { 0.0f, 1.0f } }, { "bottomright", { 1.0f, 1.0f } } };
            UIPanelOptions o;
            o.X = optF(opts, "x", 0.5f);
            o.Y = optF(opts, "y", 0.5f);
            o.W = optF(opts, "w", 400.0f);
            o.H = optF(opts, "h", 0.0f);
            const std::string anchor = optS(opts, "anchor", "center");
            const auto it = anchors.find(anchor);
            if (it == anchors.end()) throw std::runtime_error("ui.begin_panel: unknown anchor '" + anchor + "'");
            o.Pivot = it->second;
            o.Title = optS(opts, "title", "");
            o.Close = optB(opts, "close", false);
            o.Padding = optF(opts, "padding", -1.0f);
            o.HasColor = optV(opts, "color", o.Color);
            o.Alpha = optF(opts, "alpha", -1.0f);
            o.Image = optS(opts, "image", "");
            o.Slice = optF(opts, "slice", -1.0f);
            o.Open = optB(opts, "open", true);
            o.Anim = optS(opts, "anim", "");
            o.AnimTime = optF(opts, "anim_time", 0.2f);
            o.Ease = optS(opts, "ease", "");
            o.Dir = optS(opts, "dir", "");
            o.MirrorPlace = optB(opts, "mirror_position", true);
            if (!UIDirKnown(o.Dir)) throw std::runtime_error("ui.begin_panel: unknown dir '" + o.Dir + "' (auto, ltr, rtl)");
            float probe = 0.0f;
            if (!o.Ease.empty() && !UIEase(o.Ease, 0.5f, probe)) throw std::runtime_error("ui.begin_panel: unknown ease '" + o.Ease + "'");
            if (!UIPanelAnimKnown(o.Anim)) throw std::runtime_error("ui.begin_panel: unknown anim '" + o.Anim + "'");
            return UIC.BeginPanel(id, o);
        });
        ui.set_function("panel_anim", [this](const std::string& id) -> sol::optional<float> {
            const float t = UIC.PanelAnimation(id);
            if (t < 0.0f) return sol::nullopt;
            return t;
        });
        ui.set_function("tween", [this](const std::string& id, float target, sol::optional<float> seconds, sol::optional<std::string> ease,
                                        sol::optional<float> from) {
            const std::string e = ease.value_or("out");
            float probe = 0.0f;
            if (!UIEase(e, 0.5f, probe)) throw std::runtime_error("ui.tween: unknown ease '" + e + "'");
            const float f = from.value_or(0.0f);
            return UIC.TweenTo(id, target, seconds.value_or(0.25f), e, from ? &f : nullptr);
        });
        // Tests: the items drawn so far this frame, from `first` (1-based) on: { kind, text, x, y, w, h, alpha, size }
        ui.set_function("drawn_items", [this](sol::optional<int> first, sol::this_state ts) {
            static const char* kinds[] = { "text", "rect", "image", "button", "border", "clip_push", "clip_pop", "map", "shape" };
            sol::state_view lua(ts);
            sol::table out = lua.create_table();
            for (size_t i = (size_t)std::max(first.value_or(1) - 1, 0); i < UI.size(); i++) {
                const ScriptUIItem& it = UI[i];
                sol::table t = lua.create_table();
                t["kind"] = kinds[(int)it.Kind];
                t["text"] = it.Text;
                t["x"] = it.X; t["y"] = it.Y; t["w"] = it.W; t["h"] = it.H;
                t["alpha"] = it.Alpha;
                t["size"] = it.Size;
                t["align"] = it.Align;
                out.add(t);
            }
            return out;
        });
        ui.set_function("drawn_count", [this]() { return (int)UI.size(); });
        ui.set_function("ease", [](const std::string& name, float t) {
            float out = 0.0f;
            if (!UIEase(name, t, out)) throw std::runtime_error("ui.ease: unknown ease '" + name + "'");
            return out;
        });
        ui.set_function("end_panel", [this]() { UIC.EndPanel(); });
        ui.set_function("begin_row", [this](sol::optional<float> spacing) { UIC.BeginRow(spacing.value_or(-1.0f)); });
        ui.set_function("end_row", [this]() { UIC.EndRow(); });
        ui.set_function("begin_scroll", [this](const std::string& id, float height) { UIC.BeginScroll(id, height); });
        ui.set_function("end_scroll", [this]() { UIC.EndScroll(); });
        ui.set_function("begin_column", [this](sol::optional<float> width) { UIC.BeginColumn(width.value_or(0.0f)); });
        ui.set_function("end_column", [this]() { UIC.EndColumn(); });
        ui.set_function("label", [this, optF, optB, optS, optV](const std::string& text, sol::optional<sol::table> opts) {
            UITextOptions o;
            o.Size = optF(opts, "size", 0.0f);
            o.HasColor = optV(opts, "color", o.Color);
            o.Alpha = optF(opts, "alpha", 1.0f);
            const std::string align = optS(opts, "align", "left");
            o.Align = align == "center" ? 1 : align == "right" ? 2 : 0;
            o.Bold = optB(opts, "bold", false);
            o.Muted = optB(opts, "muted", false);
            o.Wrap = optB(opts, "wrap", true);
            o.Shadow = optB(opts, "shadow", false);
            o.Width = optF(opts, "width", 0.0f);
            UIC.Label(text, o);
        });
        ui.set_function("slot", [this, optF, optB, optS, optV](const std::string& id, sol::optional<sol::table> opts) {
            UISlotOptions o;
            o.Icon = optS(opts, "icon", "");
            o.Count = (int)optF(opts, "count", 0.0f);
            o.Size = optF(opts, "size", 0.0f);
            o.Tooltip = optS(opts, "tooltip", "");
            const sol::object drag = opts ? opts->get<sol::object>("drag") : sol::object();
            o.Draggable = drag.valid() && drag.get_type() != sol::type::lua_nil && drag.get_type() != sol::type::none;
            o.Accept = optB(opts, "accept", true);
            o.Highlight = optB(opts, "highlight", false);
            o.HasColor = optV(opts, "color", o.Color);
            o.IconAlpha = optF(opts, "icon_alpha", 1.0f);
            o.DefaultFocus = optB(opts, "default_focus", false);
            const UISlotResult r = UIC.Slot(id, o);
            if (r.DragStarted) DragPayload = drag;
            sol::object dropped = sol::make_object(*Lua, sol::lua_nil);
            if (r.Dropped) dropped = DragPayload.valid() ? DragPayload : sol::make_object(*Lua, true);
            return std::make_tuple(r.Clicked, dropped, r.RightClicked, r.Hovered);
        });
        ui.set_function("tabs", [this](const std::string& id, sol::table labels, int current) {
            std::vector<std::string> list;
            for (size_t i = 1; i <= labels.size(); i++) list.push_back(labels.get<std::string>(i));
            return UIC.Tabs(id, list, current - 1) + 1;
        });
        ui.set_function("space", [this](sol::optional<float> h) { UIC.Space(h.value_or(UIC.Theme.Spacing)); });
        ui.set_function("separator", [this]() { UIC.Separator(); });
        ui.set_function("tooltip", [this](const std::string& text) { UIC.Tooltip(text); });
        // input(id, text, { w, h, size, hint, max, password, filter = "integer"|"decimal"|"name", disabled, focus,
        //   select_all, keep_focus, tooltip, multiline, lines, wrap, keyboard = "auto"|"always"|"never" }) -> text, submitted, focused
        ui.set_function("input", [this, optF, optB, optS](const std::string& id, sol::optional<std::string> text, sol::optional<sol::table> opts) {
            UIInputOptions o;
            o.W = optF(opts, "w", 0.0f);
            o.H = optF(opts, "h", 0.0f);
            o.Size = optF(opts, "size", 0.0f);
            o.Hint = optS(opts, "hint", "");
            o.MaxLength = std::max(0, (int)optF(opts, "max", 0.0f));
            o.Password = optB(opts, "password", false);
            const std::string filter = optS(opts, "filter", "");
            if (filter == "integer") o.Filter = UIInputFilter::Integer;
            else if (filter == "decimal") o.Filter = UIInputFilter::Decimal;
            else if (filter == "name") o.Filter = UIInputFilter::Name;
            else if (!filter.empty()) throw std::runtime_error("ui.input filter must be \"integer\", \"decimal\" or \"name\"");
            o.Disabled = optB(opts, "disabled", false);
            o.Focus = optB(opts, "focus", false);
            o.SelectAll = optB(opts, "select_all", true);
            o.KeepFocus = optB(opts, "keep_focus", false);
            o.Tooltip = optS(opts, "tooltip", "");
            o.DefaultFocus = optB(opts, "default_focus", false);
            o.Multiline = optB(opts, "multiline", false);
            o.Lines = std::max(1, (int)optF(opts, "lines", 4.0f));
            o.Wrap = optB(opts, "wrap", true);
            const std::string kb = optS(opts, "keyboard", "auto");
            if (kb == "auto") o.Keyboard = 0; else if (kb == "always") o.Keyboard = 1; else if (kb == "never") o.Keyboard = 2;
            else throw std::runtime_error("ui.input keyboard must be \"auto\", \"always\" or \"never\"");
            const UIInputResult r = UIC.Input(id, text.value_or(std::string()), o);
            return std::make_tuple(r.Text, r.Submitted, r.Focused);
        });
        // slider(id, value, { min = 0, max = 1, step, w, h, text, color, disabled, tooltip, default_focus }) -> value, changed
        ui.set_function("slider", [this, optF, optB, optS, optV](const std::string& id, float value, sol::optional<sol::table> opts) {
            UISliderOptions o;
            o.Min = optF(opts, "min", 0.0f);
            o.Max = optF(opts, "max", 1.0f);
            o.Step = std::max(0.0f, optF(opts, "step", 0.0f));
            o.W = optF(opts, "w", 0.0f);
            o.H = optF(opts, "h", 0.0f);
            o.Text = optS(opts, "text", "");
            o.HasColor = optV(opts, "color", o.Color);
            o.Disabled = optB(opts, "disabled", false);
            o.Tooltip = optS(opts, "tooltip", "");
            o.DefaultFocus = optB(opts, "default_focus", false);
            const UISliderResult r = UIC.Slider(id, value, o);
            return std::make_tuple(r.Value, r.Changed);
        });
        // Gamepad / keyboard navigation (the ui_* input actions)
        ui.set_function("back", [this]() { return UIC.ConsumeBack(); });          // Back pressed and not used by the UI
        ui.set_function("navigating", [this]() { return UIC.NavVisible(); });     // the focus ring is showing
        ui.set_function("nav_focused", [this]() { return UIC.NavFocusedLast(); }); // the widget just placed has it
        ui.set_function("focus_default", [this]() { UIC.FocusDefault(); });       // back to the topmost panel's default
        ui.set_function("typing", [this]() { return UIC.KeyboardFocused(); });
        // Right to left: ui.direction([ "auto" | "ltr" | "rtl" ]) -> the setting, and whether panels mirror now
        ui.set_function("direction", [this](sol::optional<std::string> d) {
            if (d) UIC.SetDirection(*d);
            return std::make_tuple(UIC.Direction(), UIC.RightToLeft() ? std::string("rtl") : std::string("ltr"));
        });
        ui.set_function("mirrored", [this]() { return UIC.Mirrored(); });   // inside a mirrored panel
        // Tests: an IME composition (text, cursor in code points; "" or nil ends it), as the window would report it
        ui.set_function("simulate_preedit", [this](sol::optional<std::string> text, sol::optional<int> cursor) {
            SimPreedit = text.value_or("");
            SimPreeditCursor = cursor.value_or((int)TextShaping::Decode(SimPreedit).size());
            SimPreeditOn = !SimPreedit.empty();
        });
        ui.set_function("preedit", [this]() { return UIC.Preedit(); });
        // ime_caret() -> x, y, h (0..1 of the view) where the focused field's caret was drawn, else nil
        ui.set_function("ime_caret", [this]() -> sol::object {
            float x, y, h;
            if (!UIC.ImeCaret(x, y, h)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Lua->create_table_with(1, x, 2, y, 3, h));
        });
        ui.set_function("unfocus", [this]() { UIC.Unfocus(); });
        // Tests: type text / press keys ("backspace", "ctrl+a", "shift+left" ...) as if on the next frame
        ui.set_function("simulate_type", [this](const std::string& s) {
            for (size_t i = 0; i < s.size();) {
                const unsigned char c = (unsigned char)s[i];
                const size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
                uint32_t cp = n == 1 ? c : c & (n == 2 ? 0x1F : n == 3 ? 0x0F : 0x07);
                for (size_t k = 1; k < n && i + k < s.size(); k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
                SimText.push_back(TextEvent{ cp, 0, 0 });
                i += n;
            }
        });
        ui.set_function("simulate_key", [this](const std::string& spec) {
            static const std::unordered_map<std::string, int> keys = {
                { "backspace", 259 }, { "delete", 261 }, { "left", 263 }, { "right", 262 }, { "home", 268 }, { "end", 269 }, { "up", 265 }, { "down", 264 },
                { "enter", 257 }, { "escape", 256 }, { "tab", 258 }, { "a", 65 }, { "c", 67 }, { "v", 86 }, { "x", 88 } };
            int mods = 0;
            std::string rest = spec;
            for (size_t p; (p = rest.find('+')) != std::string::npos; rest = rest.substr(p + 1)) {
                const std::string m = rest.substr(0, p);
                if (m == "ctrl") mods |= Mod::Control;
                else if (m == "shift") mods |= Mod::Shift;
                else if (m == "alt") mods |= Mod::Alt;
                else throw std::runtime_error("ui.simulate_key: unknown modifier \"" + m + "\"");
            }
            const auto it = keys.find(rest);
            if (it == keys.end()) throw std::runtime_error("ui.simulate_key: unknown key \"" + rest + "\"");
            SimText.push_back(TextEvent{ 0, it->second, mods });
        });
        ui.set_function("wants_mouse", [this]() { return UIC.WantsMouse(); });
        // on_screen_keyboard() -> x, y, w, h (0..1 of the view) while the focused field has its on-screen keyboard open, else nil
        ui.set_function("on_screen_keyboard", [this]() -> sol::object {
            float x, y, w, h;
            if (!UIC.OnScreenKeyboard(x, y, w, h)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Lua->create_table_with(1, x, 2, y, 3, w, 4, h));
        });
        ui.set_function("dragging", [this]() -> sol::object {
            return UIC.Dragging() && DragPayload.valid() ? DragPayload : sol::make_object(*Lua, sol::lua_nil);
        });
        ui.set_function("last_rect", [this]() {
            float x, y, w, h;
            UIC.LastRect(x, y, w, h);
            return std::make_tuple(x, y, w, h);
        });
        ui.set_function("text_width", [this](const std::string& text, sol::optional<float> size, sol::optional<bool> bold) {
            return UIC.TextWidth(text, size.value_or(UIC.Theme.TextSize), bold.value_or(false));
        });
        ui.set_function("text_size", [this](const std::string& text, sol::optional<float> width, sol::optional<float> size, sol::optional<bool> bold) {
            const glm::vec2 s = UIC.TextSize(text, width.value_or(0.0f), size.value_or(UIC.Theme.TextSize), bold.value_or(false));
            return std::make_tuple(s.x, s.y);
        });
        ui.set_function("has_glyphs", [this](const std::string& text, sol::optional<bool> bold) { return UIC.HasGlyphs(text, bold.value_or(false)); });
        // Right-to-left text (Runtime/TextShaping): ui.visual(text [, "ltr" | "rtl"]) = what is drawn (Arabic letters
        // joined, every line in display order); ui.text_direction(text) = its first strong letter's ("ltr" / "rtl" /
        // "neutral")
        auto dirArg = [](const sol::optional<std::string>& d) {
            if (!d || *d == "auto") return TextShaping::Direction::Neutral;
            if (*d == "ltr") return TextShaping::Direction::LeftToRight;
            if (*d == "rtl") return TextShaping::Direction::RightToLeft;
            throw std::runtime_error("unknown direction '" + *d + "' (ltr, rtl, auto)");
        };
        ui.set_function("visual", [dirArg](const std::string& text, sol::optional<std::string> dir) {
            const std::string& s = Localization::NeedsExpand(text) ? Localization::Get().Expand(text) : text;
            return TextShaping::Visual(s, dirArg(dir));
        });
        ui.set_function("shape_arabic", [](const std::string& text) { return TextShaping::ShapeArabic(text); });
        ui.set_function("text_direction", [](const std::string& text) {
            const TextShaping::Direction d = TextShaping::FirstStrong(Localization::NeedsExpand(text) ? Localization::Get().Expand(text) : text);
            return std::string(d == TextShaping::Direction::RightToLeft ? "rtl" : d == TextShaping::Direction::LeftToRight ? "ltr" : "neutral");
        });
        ui.set_function("simulate_pointer", [this](sol::optional<float> x, sol::optional<float> y, sol::optional<bool> down,
            sol::optional<float> wheel, sol::optional<bool> right) {
            if (!x) { SimPointer = false; return; }
            SimPointer = true;
            Sim = UIPointerState{ *x, y.value_or(0.0f), true, down.value_or(false), right.value_or(false), wheel.value_or(0.0f) };
        });
        ui.set_function("theme", [this](sol::table t) {
            UITheme& th = UIC.Theme;
            auto f = [&](const char* k, float& v) { v = t.get<sol::optional<float>>(k).value_or(v); };
            auto c = [&](const char* k, glm::vec3& v) { v = t.get<sol::optional<glm::vec3>>(k).value_or(v); };
            auto s = [&](const char* k, std::string& v) { v = t.get<sol::optional<std::string>>(k).value_or(v); };
            c("panel_color", th.PanelColor); f("panel_alpha", th.PanelAlpha); s("panel_image", th.PanelImage); f("panel_slice", th.PanelSlice);
            c("border_color", th.BorderColor); f("border_alpha", th.BorderAlpha);
            c("title_color", th.TitleColor); f("title_size", th.TitleSize);
            c("text_color", th.TextColor); f("text_size", th.TextSize); c("muted_color", th.MutedColor);
            c("button_color", th.ButtonColor); c("accent_color", th.AccentColor);
            f("button_text_size", th.ButtonTextSize); f("button_height", th.ButtonHeight);
            f("padding", th.Padding); f("spacing", th.Spacing); f("rounding", th.Rounding);
            c("slot_color", th.SlotColor); f("slot_size", th.SlotSize); s("slot_image", th.SlotImage); f("slot_slice", th.SlotSlice);
            s("button_image", th.ButtonImage); f("button_slice", th.ButtonSlice);
            f("tooltip_width", th.TooltipWidth);
        });

    }

} // namespace Engine
