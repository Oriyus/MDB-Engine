// Lua bindings: input.* (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindInputApi() {
        sol::state& lua = *Lua;
        (void)lua;
        // ---- input (sampled once per frame, so pressed/released are exact frame edges)
        sol::table input = lua.create_named_table("input");
        auto keyIndex = [](int key) {
            if (key < kKeyFirst || key >= kKeyCount) throw std::runtime_error("invalid key code " + std::to_string(key));
            return key;
        };
        auto mouseIndex = [](int b) {
            if (b < 0 || b >= kMouseCount) throw std::runtime_error("invalid mouse button " + std::to_string(b));
            return b;
        };
        input.set_function("key_down", [this, keyIndex](int k) { return KeyNow[keyIndex(k)]; });
        input.set_function("key_pressed", [this, keyIndex](int k) { int i = keyIndex(k); return KeyNow[i] && !KeyPrev[i]; });
        input.set_function("key_released", [this, keyIndex](int k) { int i = keyIndex(k); return !KeyNow[i] && KeyPrev[i]; });
        input.set_function("mouse_down", [this, mouseIndex](int b) { return MouseNow[mouseIndex(b)]; });
        input.set_function("mouse_pressed", [this, mouseIndex](int b) { int i = mouseIndex(b); return MouseNow[i] && !MousePrev[i]; });
        input.set_function("mouse_position", []() { auto [x, y] = Input::GetMousePosition(); return std::make_tuple(x, y); });
        input.set_function("mouse_released", [this, mouseIndex](int b) { int i = mouseIndex(b); return !MouseNow[i] && MousePrev[i]; });
        input.set_function("wheel", [this]() { return PtrInside ? PtrWheel : 0.0f; });   // this frame's mouse wheel over the view (notches, + = away)
        // Mouse look: hide and hold the cursor (while the app allows it), and read how far the mouse moved this frame
        input.set_function("lock_mouse", [this](bool on) { MouseLockWanted = on; ApplyMouseLock(); });
        input.set_function("mouse_locked", [this]() { return MouseLockApplied; });
        input.set_function("mouse_delta", [this]() { return std::make_tuple(MouseDX, MouseDY); });
        input.set_function("simulate_mouse_delta", [this](sol::optional<float> dx, sol::optional<float> dy) {
            SimMouse = dx.has_value();                     // no arguments: the real mouse again
            SimMouseDX = dx.value_or(0.0f);
            SimMouseDY = dy.value_or(0.0f);
        });

        // Actions (Assets/Data/input.json): an unknown name is a script error, so typos show at once
        auto action = [this](const std::string& name) -> const InputAction& {
            if (const InputAction* a = Actions.Find(name)) return *a;
            if (!Actions.HasFile())
                throw std::runtime_error("unknown input action '" + name + "': the project has no Assets/" + InputMap::kPath);
            throw std::runtime_error("unknown input action '" + name + "' (" + InputMap::kPath + " has: " + Actions.Names() + ")");
        };
        input.set_function("action", [action](const std::string& n) { return action(n).Down; });
        input.set_function("pressed", [action](const std::string& n) { const auto& a = action(n); return a.Down && !a.WasDown; });
        input.set_function("released", [action](const std::string& n) { const auto& a = action(n); return !a.Down && a.WasDown; });
        input.set_function("value", [action](const std::string& n) {
            const auto& a = action(n);
            return a.Type == InputActionType::Vector ? a.Strength : a.X;
        });
        input.set_function("vector", [action](const std::string& n) { const auto& a = action(n); return std::make_tuple(a.X, a.Y); });
        input.set_function("actions", [this](sol::this_state ts) {
            sol::state_view lv(ts);
            sol::table t = lv.create_table();
            int i = 1;
            for (const auto& a : Actions.Actions()) t[i++] = a.Name;
            return t;
        });
        input.set_function("action_type", [action](const std::string& n) { return std::string(InputActionTypeName(action(n).Type)); });
        auto bindingsTable = [](const InputAction& a, sol::this_state ts) {
            sol::state_view lv(ts);
            auto list = [&](int slot) {
                sol::table t = lv.create_table();
                int i = 1;
                for (const auto& s : a.Slots[slot]) t[i++] = InputSourceName(s);
                return t;
            };
            if (a.Type == InputActionType::Button) return list(0);
            sol::table t = lv.create_table();
            if (a.Type == InputActionType::Axis) { t["positive"] = list(0); t["negative"] = list(1); }
            else { t["up"] = list(0); t["down"] = list(1); t["left"] = list(2); t["right"] = list(3); }
            return t;
        };
        input.set_function("bindings", [action, bindingsTable](const std::string& n, sol::this_state ts) { return bindingsTable(action(n), ts); });
        input.set_function("device", [this]() { return LastDevice; });

        // The player's bindings (overrides on top of input.json; the Game saves them in its settings file)
        input.set_function("label", [action](const std::string& n) { return action(n).DisplayLabel(); });
        input.set_function("rebindable", [action](const std::string& n) { return action(n).Rebind; });
        input.set_function("default_bindings", [this, action, bindingsTable](const std::string& n, sol::this_state ts) {
            action(n);
            const InputAction* a = BaseActions.Find(n);
            return bindingsTable(a ? *a : action(n), ts);
        });
        input.set_function("set_bindings", [this, action](const std::string& n, sol::table t) {
            const InputAction& a = action(n);
            auto toList = [&](const sol::table& list, const std::string& slot) {
                nlohmann::json out = nlohmann::json::array();
                for (size_t i = 1; i <= list.size(); i++) {
                    sol::optional<std::string> s = list[i];
                    InputSource src;
                    if (!s || !ParseInputSource(*s, src))
                        throw std::runtime_error("set_bindings('" + n + "'): " + slot + "[" + std::to_string(i) + "] is not a binding like \"key:Space\" or \"pad:A\"");
                    out.push_back(*s);
                }
                return out;
            };
            // Everything is checked before anything changes
            nlohmann::json slots = nlohmann::json::object();
            if (a.Type == InputActionType::Button) slots["bindings"] = toList(t, "bindings");
            else {
                for (auto& [k, v] : t) {
                    if (!k.is<std::string>() || InputSlotFromKey(a.Type, k.as<std::string>()) < 0)
                        throw std::runtime_error("set_bindings('" + n + "'): a " + InputActionTypeName(a.Type) + " action has no slot " +
                            (k.is<std::string>() ? "'" + k.as<std::string>() + "'" : std::string("of that key")));
                    if (!v.is<sol::table>())
                        throw std::runtime_error("set_bindings('" + n + "'): " + k.as<std::string>() + " must be a list");
                }
                for (int s = 0; s < InputSlotCount(a.Type); s++) {
                    const char* key = InputSlotKey(a.Type, s);
                    sol::optional<sol::table> list = t[key];
                    if (list) slots[key] = toList(*list, key);
                }
            }
            nlohmann::json& entry = InputOverrides[n];
            if (!entry.is_object()) entry = nlohmann::json::object();
            for (auto& [k, v] : slots.items()) entry[k] = v;
            ApplyInputOverrides();
        });
        input.set_function("reset_bindings", [this, action](sol::optional<std::string> n) {
            if (n) { action(*n); InputOverrides.erase(*n); }
            else InputOverrides = nlohmann::json::object();
            ApplyInputOverrides();
        });

        // The gamepad itself (the active one; dead zones applied). Buttons and axes by name: A B X Y LB RB Back
        // Start Guide LS RS DPadUp DPadRight DPadDown DPadLeft; LeftX LeftY RightX RightY (Y up) LT RT (0..1)
        auto padButton = [](const std::string& n) {
            const int b = PadButtonFromName(n);
            if (b < 0) throw std::runtime_error("unknown gamepad button '" + n + "' (A B X Y LB RB Back Start Guide LS RS DPadUp DPadRight DPadDown DPadLeft)");
            return b;
        };
        input.set_function("gamepad", [this]() {
            return std::make_tuple(PadNow.Connected, PadNow.Connected ? sol::make_object(*Lua, PadNow.Name) : sol::make_object(*Lua, sol::lua_nil));
        });
        input.set_function("pad_down", [this, padButton](const std::string& n) { return PadNow.Buttons[padButton(n)]; });
        input.set_function("pad_pressed", [this, padButton](const std::string& n) { const int b = padButton(n); return PadNow.Buttons[b] && !PadPrev.Buttons[b]; });
        input.set_function("pad_released", [this, padButton](const std::string& n) { const int b = padButton(n); return !PadNow.Buttons[b] && PadPrev.Buttons[b]; });
        input.set_function("pad_axis", [this](const std::string& n) {
            const int a = PadAxisFromName(n);
            if (a < 0) throw std::runtime_error("unknown gamepad axis '" + n + "' (LeftX LeftY RightX RightY LT RT)");
            return PadNow.Axes[a];
        });

        // Tests: hold a key / replace the gamepad until changed (both seen from the next frame). simulate_gamepad
        // takes button names = true and axis names = values before dead zones (stick Y up, triggers 0..1); nil
        // gives the real pad back
        input.set_function("simulate_key", [this, keyIndex](int k, bool down) { SimKeys[keyIndex(k)] = down; });
        // Rumble on the active gamepad (Core/Rumble): input.rumble(strength, seconds) both motors, or
        // input.rumble{ low, high, seconds }; returns an id for stop_rumble (nil = all). Stopped when Play stops.
        input.set_function("rumble", [](sol::object a, sol::optional<float> secs) -> int {
            if (a.is<sol::table>()) {
                const sol::table t = a.as<sol::table>();
                for (const auto& [k, v] : t) {
                    const std::string key = k.as<std::string>();
                    if (key != "low" && key != "high" && key != "seconds")
                        throw std::runtime_error("input.rumble: unknown key '" + key + "' (low, high, seconds)");
                }
                return Rumble::Play(t.get<sol::optional<float>>("low").value_or(0.0f), t.get<sol::optional<float>>("high").value_or(0.0f),
                                    t.get<sol::optional<float>>("seconds").value_or(0.2f));
            }
            if (!a.is<float>()) throw std::runtime_error("input.rumble(strength, seconds) or input.rumble{ low, high, seconds }");
            const float s = a.as<float>();
            return Rumble::Play(s, s, secs.value_or(0.2f));
        });
        input.set_function("stop_rumble", [](sol::optional<int> id) { Rumble::Stop(id.value_or(0)); });
        input.set_function("rumbling", []() { float l, h; Rumble::Current(l, h); return std::make_tuple(l, h); });   // the motors now
        input.set_function("rumble_enabled", [](sol::optional<bool> on) { if (on) Rumble::SetEnabled(*on); return Rumble::Enabled(); });
        input.set_function("can_rumble", []() { return Rumble::Supported(); });
        input.set_function("simulate_gamepad", [this](sol::optional<sol::table> t) {
            if (!t) { SimPad = false; return; }
            GamepadState p;
            p.Connected = t->get<sol::optional<bool>>("connected").value_or(true);
            p.Id = 0;
            p.Name = t->get<sol::optional<std::string>>("name").value_or("Simulated gamepad");
            for (int b = 0; b < Pad::ButtonCount; b++) p.Buttons[b] = t->get<sol::optional<bool>>(PadButtonName(b)).value_or(false);
            for (int a = 0; a < Pad::AxisCount; a++) p.Axes[a] = t->get<sol::optional<float>>(PadAxisName(a)).value_or(0.0f);
            SimPad = true;
            SimPadState = p;
        });

        sol::table key = lua.create_named_table("Key",
            "Space", 32, "Enter", 257, "Escape", 256, "Tab", 258, "Backspace", 259, "Delete", 261,
            "Right", 262, "Left", 263, "Down", 264, "Up", 265,
            "LeftShift", 340, "LeftCtrl", 341, "LeftAlt", 342, "RightShift", 344, "RightCtrl", 345);
        for (char c = 'A'; c <= 'Z'; c++) key[std::string(1, c)] = (int)c;
        for (int i = 0; i <= 9; i++)      key["Num" + std::to_string(i)] = 48 + i;
        for (int i = 1; i <= 12; i++)     key["F" + std::to_string(i)] = 289 + i;
        lua.create_named_table("Mouse", "Left", Mouse::Left, "Right", Mouse::Right, "Middle", Mouse::Middle);

    }

} // namespace Engine
