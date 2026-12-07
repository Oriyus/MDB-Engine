#include "Runtime/UILayout.h"
#include "Core/Input.h"
#include "Core/Log.h"
#include "Runtime/Localization.h"
#include "Runtime/TextShaping.h"

#include <imgui.h>
#include <algorithm>
#include <cctype>
#include <iterator>
#include <cfloat>
#include <cmath>
#include <stdexcept>

namespace Engine {

    namespace {
        constexpr float kUnitH = 720.0f;            // the view is 720 units tall
        constexpr size_t kMaxItems = 8192;
        constexpr float kLineSpacing = 1.25f;       // line height = text size * this
        constexpr float kDragThreshold = 6.0f;      // units the pointer moves before a press becomes a drag
        constexpr float kTooltipDelay = 0.35f;

        bool ParseHex(const std::string& s, glm::vec3& out) {
            if (s.size() != 6) return false;
            unsigned v = 0;
            for (char c : s) {
                v <<= 4;
                if (c >= '0' && c <= '9') v |= unsigned(c - '0');
                else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10);
                else return false;
            }
            out = glm::vec3(((v >> 16) & 255) / 255.0f, ((v >> 8) & 255) / 255.0f, (v & 255) / 255.0f);
            return true;
        }

        // A run of text with one style. SpaceBefore: a space separates it from the piece before.
        struct Piece {
            std::string Text;
            glm::vec3 Color{ 1.0f };
            bool Bold = false;
            bool SpaceBefore = false;
            bool Newline = false;           // a line break (Text empty)
            bool BreakBefore = false;       // a line may break here though there is no space (between CJK characters)
            float Width = 0.0f;
        };

        // Markup: {#rrggbb} colour, {/} back to the default colour, {b} ... {/b} bold. Anything else in
        // braces is kept as text.
        std::vector<Piece> ParseMarkup(const std::string& text, const glm::vec3& color, bool bold) {
            std::vector<Piece> out;
            Piece cur;
            cur.Color = color;
            cur.Bold = bold;
            bool space = false;
            auto flush = [&]() {
                if (cur.Text.empty()) return;
                cur.SpaceBefore = space;
                space = false;
                out.push_back(cur);
                cur.Text.clear();
            };
            for (size_t i = 0; i < text.size(); i++) {
                const char c = text[i];
                if (c == ' ' || c == '\t') { flush(); space = true; continue; }
                if (c == '\n') {
                    flush();
                    Piece nl;
                    nl.Newline = true;
                    out.push_back(nl);
                    space = false;
                    continue;
                }
                if (c == '{') {
                    const size_t end = text.find('}', i);
                    if (end != std::string::npos && end - i <= 8) {
                        const std::string tag = text.substr(i + 1, end - i - 1);
                        glm::vec3 col;
                        bool known = true;
                        if (tag == "/") { flush(); cur.Color = color; }
                        else if (tag == "b") { flush(); cur.Bold = true; }
                        else if (tag == "/b") { flush(); cur.Bold = bold; }
                        else if (!tag.empty() && tag[0] == '#' && ParseHex(tag.substr(1), col)) { flush(); cur.Color = col; }
                        else known = false;
                        if (known) {
                            i = end;
                            continue;
                        }
                    }
                }
                cur.Text += c;
            }
            flush();
            return out;
        }

        // ---- Line breaks without spaces: Chinese, Japanese and Korean text may break between any two characters,
        // except before closing punctuation (and small kana, the long-vowel mark) or after an opening bracket (the
        // basic kinsoku rules)
        uint32_t ReadCp(const std::string& s, size_t& i) {
            const unsigned char c = (unsigned char)s[i++];
            int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            uint32_t cp = extra == 3 ? (c & 0x07) : extra == 2 ? (c & 0x0F) : extra == 1 ? (c & 0x1F) : c;
            while (extra-- > 0 && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) cp = (cp << 6) | ((unsigned char)s[i++] & 0x3F);
            return cp;
        }
        bool IsWideCp(uint32_t c) {
            return (c >= 0x1100 && c <= 0x11FF) || (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xA960 && c <= 0xA97F) ||
                   (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) ||
                   (c >= 0xFF00 && c <= 0xFFEF) || c >= 0x20000;
        }
        bool NoBreakBefore(uint32_t c) {
            static const uint32_t k[] = { 0x3001, 0x3002, 0x30FB, 0x30FC, 0x3005, 0x3009, 0x300B, 0x300D, 0x300F, 0x3011, 0x3015,
                0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3063, 0x3083, 0x3085, 0x3087, 0x308E, 0x30A1, 0x30A3, 0x30A5, 0x30A7,
                0x30A9, 0x30C3, 0x30E3, 0x30E5, 0x30E7, 0x30EE, 0x30F5, 0x30F6, 0xFF01, 0xFF09, 0xFF0C, 0xFF0E, 0xFF1A, 0xFF1B,
                0xFF1F, 0xFF3D, 0xFF5D, 0x2019, 0x201D, 0x2026, '!', '?', ',', '.', ')', ':', ';' };
            for (uint32_t x : k) if (x == c) return true;
            return false;
        }
        bool NoBreakAfter(uint32_t c) {
            return c == 0x3008 || c == 0x300A || c == 0x300C || c == 0x300E || c == 0x3010 || c == 0x3014 || c == 0xFF08 ||
                   c == 0xFF3B || c == 0xFF5B || c == 0x2018 || c == 0x201C || c == '(';
        }
        // Splits pieces holding wide characters at every place a line may break there (BreakBefore, no space)
        std::vector<Piece> SplitWide(std::vector<Piece> in) {
            bool anyWide = false;
            for (const Piece& p : in) {
                for (unsigned char c : p.Text) if (c >= 0xE1) { anyWide = true; break; }
                if (anyWide) break;
            }
            if (!anyWide) return in;
            std::vector<Piece> out;
            uint32_t prev = 0;                       // the last character before this one (0 = a space or line start)
            for (Piece& p : in) {
                if (p.Newline) { out.push_back(p); prev = 0; continue; }
                if (p.SpaceBefore) prev = 0;
                Piece seg = p;
                seg.Text.clear();
                for (size_t i = 0; i < p.Text.size();) {
                    const size_t at = i;
                    const uint32_t cp = ReadCp(p.Text, i);
                    const bool breakHere = prev != 0 && (IsWideCp(cp) || IsWideCp(prev)) && !NoBreakBefore(cp) && !NoBreakAfter(prev);
                    if (breakHere) {
                        if (!seg.Text.empty()) out.push_back(seg);
                        seg.Text.clear();
                        seg.SpaceBefore = false;
                        seg.BreakBefore = true;
                    }
                    seg.Text.append(p.Text, at, i - at);
                    prev = cp;
                }
                if (!seg.Text.empty()) out.push_back(seg);
            }
            return out;
        }

        // ---- UTF-8 for text fields: offsets are bytes, always on a code point's first byte
        bool IsCont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }
        size_t NextCp(const std::string& s, size_t i) {
            if (i >= s.size()) return s.size();
            i++;
            while (i < s.size() && IsCont(s[i])) i++;
            return i;
        }
        size_t PrevCp(const std::string& s, size_t i) {
            if (i == 0) return 0;
            i = std::min(i, s.size()) - 1;
            while (i > 0 && IsCont(s[i])) i--;
            return i;
        }
        size_t CountCp(const std::string& s) {
            size_t n = 0;
            for (char c : s) if (!IsCont(c)) n++;
            return n;
        }
        std::string EncodeCp(uint32_t cp) {
            std::string o;
            if (cp < 0x80) o += (char)cp;
            else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
            else if (cp < 0x110000) {
                o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F));
                o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
            }
            return o;
        }
        // Decodes the code point at i (bad bytes count as themselves)
        uint32_t DecodeCp(const std::string& s, size_t i) {
            const unsigned char c = (unsigned char)s[i];
            const size_t end = NextCp(s, i);
            if (c < 0x80 || end - i < 2) return c;
            uint32_t cp = c & (end - i == 2 ? 0x1F : end - i == 3 ? 0x0F : 0x07);
            for (size_t k = i + 1; k < end; k++) cp = (cp << 6) | ((unsigned char)s[k] & 0x3F);
            return cp;
        }
        bool IsSpaceCp(const std::string& s, size_t i) { return i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n'); }
        // Ctrl+Left / Ctrl+Right: to the start of this or the previous word / past the end of this or the next one
        size_t WordLeft(const std::string& s, size_t i) {
            while (i > 0 && IsSpaceCp(s, PrevCp(s, i))) i = PrevCp(s, i);
            while (i > 0 && !IsSpaceCp(s, PrevCp(s, i))) i = PrevCp(s, i);
            return i;
        }
        size_t WordRight(const std::string& s, size_t i) {
            while (i < s.size() && !IsSpaceCp(s, i)) i = NextCp(s, i);
            while (i < s.size() && IsSpaceCp(s, i)) i = NextCp(s, i);
            return i;
        }
        bool FilterAllows(UIInputFilter f, uint32_t cp) {
            const bool digit = cp >= '0' && cp <= '9';
            switch (f) {
            case UIInputFilter::Integer: return digit || cp == '-' || cp == '+';
            case UIInputFilter::Decimal: return digit || cp == '-' || cp == '+' || cp == '.' || cp == ',';
            case UIInputFilter::Name:    return digit || cp == '_' || cp == '-' || cp > 127 ||
                                                (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
            default:                     return cp >= 32 && cp != 127;
            }
        }
        // GLFW key codes the text field handles
        namespace K {
            constexpr int A = 65, C = 67, V = 86, X = 88;
            constexpr int Escape = 256, Enter = 257, Tab = 258, Backspace = 259, Delete = 261;
            constexpr int Right = 262, Left = 263, Down = 264, Up = 265, Home = 268, End = 269, KeypadEnter = 335;
        }
    }

    // ------------------------------------------------------------------ frame
    void UIContext::Reset() {
        m_Panels.clear(); m_PrevPanels.clear();
        m_Blockers.clear(); m_PrevBlockers.clear();
        m_PanelHeight.clear();
        m_ScrollOffset.clear(); m_ScrollContent.clear();
        m_ActiveId.clear(); m_RightActiveId.clear();
        m_Dragging = m_DragEnded = m_DragEndedLast = false;
        m_DragId.clear(); m_DragIcon.clear();
        m_HotId.clear(); m_PrevHotId.clear();
        m_HotTime = 0.0f;
        m_PrevDown = m_PrevRightDown = false;
        m_FocusId.clear(); m_FocusRequest.clear();
        m_FocusAtBegin = false;
        m_TabMove = 0;
        m_InputOrder.clear();
        m_FocusAsks.clear(); m_PrevFocusAsks.clear();
        m_TextEvents.clear();
        m_NavIn = m_NavPrev = UINavInput{};
        for (float& t : m_NavRepeat) t = 0.0f;
        m_NavItems.clear(); m_PrevNavItems.clear();
        m_NavId.clear(); m_NavActivate.clear(); m_NavSecondary.clear(); m_NavScrollTo.clear(); m_NavPreferPanel.clear();
        m_NavAdjust = 0;
        m_NavVisible = m_NavPickDefault = m_NavCarry = m_NavSeen = m_HotFromNav = m_PtrMoved = false;
        m_BackPressed = m_BackUsed = m_WantsBack = m_BackAsked = false;
        m_BackPanel.clear();
        m_ClosablePanels.clear();
        m_PrevPX = m_PrevPY = -1e6f;
        Theme = UITheme{};
    }

    // ------------------------------------------------------------------ motion
    bool UIEase(const std::string& name, float t, float& out) {
        t = std::clamp(t, 0.0f, 1.0f);
        if (name == "linear") out = t;
        else if (name == "in") out = t * t * t;
        else if (name == "out" || name.empty()) out = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
        else if (name == "in_out") out = t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f;
        else if (name == "smooth") out = t * t * (3.0f - 2.0f * t);
        else if (name == "back") {
            const float c1 = 1.70158f, c3 = c1 + 1.0f, u = t - 1.0f;
            out = 1.0f + c3 * u * u * u + c1 * u * u;
        }
        else if (name == "elastic") {
            out = t <= 0.0f ? 0.0f : t >= 1.0f ? 1.0f
                : std::pow(2.0f, -10.0f * t) * std::sin((t * 10.0f - 0.75f) * (2.0f * 3.14159265f / 3.0f)) + 1.0f;
        }
        else if (name == "bounce") {
            const float n1 = 7.5625f, d1 = 2.75f;
            float u = t;
            if (u < 1.0f / d1) out = n1 * u * u;
            else if (u < 2.0f / d1) { u -= 1.5f / d1; out = n1 * u * u + 0.75f; }
            else if (u < 2.5f / d1) { u -= 2.25f / d1; out = n1 * u * u + 0.9375f; }
            else { u -= 2.625f / d1; out = n1 * u * u + 0.984375f; }
        }
        else return false;
        return true;
    }

    bool UIPanelAnimKnown(const std::string& a) {
        return a.empty() || a == "none" || a == "fade" || a == "slide_up" || a == "slide_down" || a == "slide_left" ||
               a == "slide_right" || a == "pop";
    }

    float UIContext::PanelAnimation(const std::string& id) const {
        auto it = m_PanelAnims.find(id);
        return it == m_PanelAnims.end() ? -1.0f : it->second.T;
    }

    float UIContext::TweenTo(const std::string& id, float target, float seconds, const std::string& ease, const float* from) {
        auto [it, made] = m_Tweens.try_emplace(id);
        Tween& tw = it->second;
        auto now = [&]() {
            if (tw.Duration <= 0.0f || m_Time - tw.Start >= tw.Duration) return tw.To;
            float e = 0.0f;
            UIEase(tw.Ease, (m_Time - tw.Start) / tw.Duration, e);
            return tw.From + (tw.To - tw.From) * e;
        };
        if (made) {
            tw.To = target;
            tw.Ease = ease;
            if (from) { tw.From = *from; tw.Start = m_Time; tw.Duration = seconds; }
            return now();
        }
        if (target != tw.To) {                   // a new target: from where it is now
            tw.From = now();
            tw.To = target;
            tw.Start = m_Time;
            tw.Duration = seconds;
            tw.Ease = ease;
        }
        return now();
    }

    void UIContext::BeginFrame(std::vector<ScriptUIItem>& out, float aspect, const UIPointerState& p, float dt) {
        m_Out = &out;
        m_VW = kUnitH * std::max(aspect, 0.1f);
        m_Dt = dt;
        m_Time += dt;
        m_PX = m_RawPX = p.X * m_VW;
        m_PY = p.Y * kUnitH;
        m_MirrorNow = false;
        m_MirrorAxis = 0.0f;
        m_Rigid.clear();
        m_ImeWanted = false;
        m_Inside = p.Inside;
        m_Wheel = p.Inside ? p.Wheel : 0.0f;
        m_Pressed = p.Down && !m_PrevDown && p.Inside;
        m_Released = !p.Down && m_PrevDown;
        m_Down = p.Down;
        m_PrevDown = p.Down;
        m_RightPressed = p.RightDown && !m_PrevRightDown && p.Inside;
        m_RightDown = p.RightDown;
        m_PrevRightDown = p.RightDown;

        m_PrevPanels = std::move(m_Panels);
        m_Panels.clear();
        m_PrevAnimDrawn = std::move(m_AnimDrawn);
        m_AnimDrawn.clear();
        m_Inert = false;
        m_PrevRowDy = std::move(m_RowDy);
        m_RowDy.clear();
        m_RowCount.clear();
        m_PrevBlockers = std::move(m_Blockers);
        m_Blockers.clear();
        m_HoverPanel.clear();
        if (m_Inside)
            for (auto it = m_PrevPanels.rbegin(); it != m_PrevPanels.rend(); ++it)
                if (it->second.Contains(m_PX, m_PY)) { m_HoverPanel = it->first; break; }

        m_Stack.clear();
        m_Clips.clear();
        m_IdCount.clear();
        m_HotId.clear();
        m_PendingTooltip.clear();
        m_Last = Rect{};
        m_LastId.clear();
        m_DragEndedLast = m_DragEnded;
        m_DragEnded = false;

        m_FocusAtBegin = !m_FocusId.empty();
        m_FocusSeen = false;
        m_PressOnFocus = false;
        m_TabMove = 0;
        m_InputOrder.clear();
        m_PrevFocusAsks.swap(m_FocusAsks);
        m_FocusAsks.clear();
        if (!m_FocusId.empty()) m_Blink += dt;
        m_HotFromNav = false;
        NavBegin();
    }

    int UIContext::EndFrame() {
        int open = 0;
        while (!m_Stack.empty()) {
            open++;
            CloseTop();
        }

        // Tooltip: after the pointer rested on the same widget for a moment, on top of everything
        if (!m_HotId.empty() && m_HotId == m_PrevHotId) m_HotTime += m_Dt;
        else m_HotTime = 0.0f;
        m_PrevHotId = m_HotId;
        if (!m_PendingTooltip.empty() && m_HotTime >= kTooltipDelay && !m_Dragging && m_Out) {
            const float pad = 10.0f, size = Theme.TextSize * 0.9f;
            UITextOptions o;
            o.Size = size;
            const float natural = LayoutText(m_PendingTooltip, 0, 0, 0, o, false).x;
            const float textW = std::min(natural, Theme.TooltipWidth - 2 * pad);
            const glm::vec2 m = LayoutText(m_PendingTooltip, 0, 0, textW, o, false);
            // At the pointer, or below the widget with the navigation focus
            const float ax = m_HotFromNav ? m_NavRect.X + m_NavRect.W * 0.5f - 18.0f : m_PX;
            const float ay = m_HotFromNav ? m_NavRect.Y + m_NavRect.H - 14.0f : m_PY;
            Rect r{ ax + 18.0f, ay + 22.0f, textW + 2 * pad, m.y + 2 * pad };
            if (r.X + r.W > m_VW - 4) r.X = ax - r.W - 8;
            if (r.Y + r.H > kUnitH - 4) r.Y = (m_HotFromNav ? m_NavRect.Y : ay) - r.H - 8;
            r.X = std::max(4.0f, r.X);
            // the panel frame image if the theme has one (tinted darker, nearly opaque), else a flat rounded box
            if (!Theme.PanelImage.empty()) EmitFrame(r, glm::vec3(0.85f), 0.98f, Theme.PanelImage, Theme.PanelSlice, 0.0f);
            else EmitFrame(r, Theme.PanelColor * 0.8f, 0.97f, std::string(), 0.0f, std::min(6.0f, Theme.Rounding));
            LayoutText(m_PendingTooltip, r.X + pad, r.Y + pad, textW, o, true);
        }
        // Text fields: the focused one wasn't drawn (its panel closed) or a press landed elsewhere: it lets go.
        // Tab / Shift+Tab: the next / previous field drawn this frame takes the focus next frame.
        if (!m_FocusId.empty() && (!m_FocusSeen || (m_Pressed && !m_PressOnFocus))) m_FocusId.clear();
        m_FocusRequest.clear();                  // a Tab target that wasn't drawn this frame is forgotten
        if (m_TabMove != 0 && !m_InputOrder.empty()) {
            const auto it = std::find(m_InputOrder.begin(), m_InputOrder.end(), m_FocusId);
            const int n = (int)m_InputOrder.size();
            int i = it == m_InputOrder.end() ? (m_TabMove > 0 ? -1 : 0) : (int)(it - m_InputOrder.begin());
            i = ((i + m_TabMove) % n + n) % n;
            m_FocusRequest = m_InputOrder[(size_t)i];
            m_FocusId.clear();
            m_NavId = m_FocusRequest;            // navigation goes on from there
        }
        m_TabMove = 0;
        m_TextEvents.clear();
        // The on-screen keyboard goes with its field's focus; drawn last, over everything
        if (m_OskId != m_FocusId) { m_OskId.clear(); m_OskShift = false; }
        DrawOsk();
        m_OskConfirm = false;

        // The dragged icon follows the pointer (carried by navigation: it sits on the focused widget's corner)
        if (m_Dragging && !m_DragIcon.empty() && m_Out) {
            if (m_NavCarry) EmitImage(m_DragIcon, m_NavRect.X + m_NavRect.W * 0.45f, m_NavRect.Y - 16.0f, 48.0f, 48.0f, glm::vec3(1.0f), 0.95f, 0.0f);
            else EmitImage(m_DragIcon, m_PX - 28.0f, m_PY - 28.0f, 56.0f, 56.0f, glm::vec3(1.0f), 0.9f, 0.0f);
        }

        if (m_Released) {
            if (m_Dragging) m_DragEnded = true;
            m_Dragging = m_NavCarry = false;
            m_DragId.clear();
            m_DragIcon.clear();
            m_ActiveId.clear();
        }
        NavEnd();
        m_Out = nullptr;
        return open;
    }

    // ------------------------------------------------------------------ right to left
    bool UIDirKnown(const std::string& d) { return d.empty() || d == "auto" || d == "ltr" || d == "rtl"; }

    void UIContext::SetDirection(const std::string& d) {
        if (!UIDirKnown(d)) throw std::runtime_error("unknown ui direction '" + d + "' (auto, ltr, rtl)");
        m_Dir = d.empty() ? "auto" : d;
    }

    bool UIContext::RightToLeft() const {
        if (m_Dir == "rtl") return true;
        if (m_Dir == "ltr") return false;
        return TextShaping::IsRtlLanguage(Localization::Get().Language());
    }

    bool UIContext::ImeCaret(float& x, float& y, float& h) const {
        if (!m_ImeWanted) return false;
        x = m_ImeX / m_VW; y = m_ImeY / kUnitH; h = m_ImeH / kUnitH;
        return true;
    }

    float UIContext::Advance(uint32_t cp, float size, bool bold) {
        ImFont* f = FontFor(bold);
        if (!f || f->FontSize <= 0.0f) return 0.5f * size;
        return f->GetCharAdvance((ImWchar)cp) * size / f->FontSize;   // (as CalcTextSizeA adds them up)
    }

    UIContext::BidiLine UIContext::MapLine(const std::string& line, float size, bool paragraphRtl) {
        BidiLine m;
        m.Rtl = paragraphRtl;
        for (size_t i = 0; i < line.size(); i = NextCp(line, i)) m.Bytes.push_back(i);
        m.Bytes.push_back(line.size());
        const size_t n = m.Bytes.size() - 1;
        if (!paragraphRtl && !TextShaping::HasRtl(line)) return m;
        m.Active = true;
        std::vector<int> src, order, level;
        const std::string shaped = TextShaping::ShapeArabic(line, &src);
        m.Visual = TextShaping::VisualLine(shaped, paragraphRtl ? TextShaping::Direction::RightToLeft
                                                                : TextShaping::Direction::LeftToRight, &order, &level);
        const std::u32string vis = TextShaping::Decode(m.Visual);
        m.Lead.assign(n, 0.0f);
        m.Trail.assign(n, 0.0f);
        std::vector<char> has(n, 0), rtl(n, 0);
        float x = 0.0f;
        for (size_t v = 0; v < vis.size() && v < order.size(); v++) {
            const int s = order[v];
            const float a = Advance(vis[v], size, false);
            if (s >= 0 && (size_t)s < src.size() && (size_t)src[(size_t)s] < n) {
                const size_t li = (size_t)src[(size_t)s];
                const bool r = (size_t)s < level.size() && (level[(size_t)s] & 1);
                m.Lead[li] = r ? x + a : x;
                m.Trail[li] = r ? x : x + a;
                has[li] = 1;
                rtl[li] = r;
            }
            x += a;
        }
        m.Width = x;
        // a code point with no glyph of its own (the alef of a lam + alef ligature) shares the one before it: halves
        for (size_t i = 1; i < n; i++) {
            if (has[i] || !has[i - 1]) continue;
            const float b0 = std::min(m.Lead[i - 1], m.Trail[i - 1]), b1 = std::max(m.Lead[i - 1], m.Trail[i - 1]), mid = (b0 + b1) * 0.5f;
            if (rtl[i - 1]) { m.Lead[i - 1] = b1; m.Trail[i - 1] = mid; m.Lead[i] = mid; m.Trail[i] = b0; }
            else { m.Lead[i - 1] = b0; m.Trail[i - 1] = mid; m.Lead[i] = mid; m.Trail[i] = b1; }
            has[i] = 1;
            rtl[i] = rtl[i - 1];
        }
        return m;
    }

    float UIContext::BidiLine::CaretX(size_t byteInLine) const {
        const size_t n = Lead.size();
        if (n == 0) return 0.0f;
        const size_t k = (size_t)(std::lower_bound(Bytes.begin(), Bytes.end(), byteInLine) - Bytes.begin());
        return k < n ? Lead[k] : Trail[n - 1];   // before a character: its leading edge; at the end: the last one's trailing
    }

    size_t UIContext::BidiLine::Nearest(float x) const {
        size_t best = 0;
        float bestD = FLT_MAX;
        for (size_t k = 0; k < Bytes.size(); k++) {
            const float d = std::abs(CaretX(Bytes[k]) - x);
            if (d < bestD) { bestD = d; best = Bytes[k]; }
        }
        return best;
    }

    // ------------------------------------------------------------------ emitting
    ScriptUIItem& UIContext::Emit(ScriptUIItem::Type type, float x, float y, float w, float h) {
        static ScriptUIItem overflow;
        if (!m_Out || m_Out->size() >= kMaxItems) { overflow = ScriptUIItem{}; return overflow; }
        ScriptUIItem it;
        it.Kind = type;
        it.X = x / m_VW;
        it.Y = y / kUnitH;
        it.W = w / m_VW;
        it.H = h / kUnitH;
        m_Out->push_back(std::move(it));
        return m_Out->back();
    }

    void UIContext::EmitText(const std::string& text, float x, float y, float size, const glm::vec3& color, float alpha,
        bool bold, bool shadow, int align) {
        ScriptUIItem& t = Emit(ScriptUIItem::Type::Text, x, y, 0, 0);
        t.Text = !m_RawText && Localization::NeedsExpand(text) ? Localization::Get().Expand(text) : text;
        t.Size = size;
        t.Color = color;
        t.Alpha = alpha;
        t.Regular = !bold;
        t.Shadow = shadow;
        t.Align = align;
        t.Raw = true;                        // laid out here: shaped and ordered already (text fields: as typed)
    }

    void UIContext::EmitImage(const std::string& path, float x, float y, float w, float h, const glm::vec3& color,
        float alpha, float slice) {
        ScriptUIItem& t = Emit(ScriptUIItem::Type::Image, x, y, w, h);
        t.Text = path;
        t.Color = color;
        t.Alpha = alpha;
        t.Slice = slice;
    }

    void UIContext::EmitFrame(const Rect& r, const glm::vec3& color, float alpha, const std::string& image, float slice, float rounding) {
        if (!image.empty()) {
            EmitImage(image, r.X, r.Y, r.W, r.H, color, alpha, slice);
            return;
        }
        ScriptUIItem& f = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, r.W, r.H);
        f.Color = color;
        f.Alpha = alpha;
        f.Rounding = rounding;
        ScriptUIItem& b = Emit(ScriptUIItem::Type::Border, r.X, r.Y, r.W, r.H);
        b.Color = Theme.BorderColor;
        b.Alpha = Theme.BorderAlpha * std::min(1.0f, alpha + 0.1f);
        b.Rounding = rounding;
    }

    // ------------------------------------------------------------------ layout helpers
    UIContext::Rect UIContext::Place(float w, float h) {
        if (m_Stack.empty()) throw std::runtime_error("call it between ui.begin_panel and ui.end_panel");
        Box& b = m_Stack.back();
        if (b.K == Box::Kind::Row) {
            const float pre = RowPre(b);         // where end_row centred this child last frame
            Rect r{ b.CurX, b.Y + pre, w, h };
            b.Pre.push_back(pre);
            b.Children.emplace_back(m_Out ? m_Out->size() : 0, h);
            b.CurX += w + b.Spacing;
            b.LineH = std::max(b.LineH, h);
            b.MaxRight = std::max(b.MaxRight, r.X + w);
            return r;
        }
        Rect r{ b.X, b.CurY, w, h };
        b.CurY += h + b.Spacing;
        b.MaxRight = std::max(b.MaxRight, r.X + w);
        return r;
    }

    float UIContext::RowPre(const Box& row) const {
        const auto it = m_PrevRowDy.find(row.RowKey);
        const size_t i = row.Pre.size();
        return (it != m_PrevRowDy.end() && i < it->second.size()) ? it->second[i] : 0.0f;
    }

    void UIContext::ChildDone(float x, float y, float w, float h, size_t firstItem) {
        if (m_Stack.empty()) return;
        Box& parent = m_Stack.back();
        if (parent.K == Box::Kind::Row) {
            parent.Children.emplace_back(firstItem, h);
            parent.CurX += w + parent.Spacing;
            parent.LineH = std::max(parent.LineH, h);
        }
        else {
            parent.CurY += h + parent.Spacing;
        }
        parent.MaxRight = std::max(parent.MaxRight, x + w);
        m_Last = Rect{ x, y, w, h };
    }

    void UIContext::CloseTop() {
        switch (m_Stack.back().K) {
        case Box::Kind::Panel:  EndPanel(); break;
        case Box::Kind::Row:    EndRow(); break;
        case Box::Kind::Scroll: EndScroll(); break;
        case Box::Kind::Column: EndColumn(); break;
        }
    }

    float UIContext::Avail() const {
        if (m_Stack.empty()) return 0.0f;
        const Box& b = m_Stack.back();
        if (b.K == Box::Kind::Row) return std::max(0.0f, b.X + b.W - b.CurX);
        return b.W;
    }

    UIContext::Rect UIContext::Clip() const {
        if (m_Clips.empty()) return Rect{ -1e6f, -1e6f, 2e6f, 2e6f };
        return m_Clips.back();
    }

    const std::string& UIContext::CurrentPanel() const {
        static const std::string none;
        for (auto it = m_Stack.rbegin(); it != m_Stack.rend(); ++it)
            if (it->K == Box::Kind::Panel) return it->Id;
        return none;
    }

    bool UIContext::Hover(const Rect& r) const {
        return m_Inside && !m_Inert && r.Contains(m_PX, m_PY) && Clip().Contains(m_PX, m_PY) && CurrentPanel() == m_HoverPanel;
    }

    std::string UIContext::MakeId(const std::string& base) {
        const std::string key = CurrentPanel() + "/" + base;
        const int n = m_IdCount[key]++;
        return n == 0 ? key : key + "#" + std::to_string(n);
    }

    ImFont* UIContext::FontFor(bool bold) {
        ImFont* f = bold ? (m_Bold ? m_Bold : m_Regular) : (m_Regular ? m_Regular : m_Bold);
        if (!f && ImGui::GetCurrentContext() && !ImGui::GetIO().Fonts->Fonts.empty()) f = ImGui::GetIO().Fonts->Fonts[0];
        // Scripts may run before the first ImGui frame has built the atlas: build it now
        if (f && f->ContainerAtlas && !f->ContainerAtlas->IsBuilt()) f->ContainerAtlas->Build();
        return f;
    }

    float UIContext::Measure(const std::string& text, float size, bool bold) {
        if (text.empty()) return 0.0f;
        if (!m_RawText && Localization::NeedsExpand(text)) return Measure(Localization::Get().Expand(text), size, bold);
        ImFont* f = FontFor(bold);
        if (!f) return 0.5f * size * (float)text.size();
        return f->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str()).x;
    }

    float UIContext::TextWidth(const std::string& text, float size, bool bold) {
        UITextOptions o;
        o.Size = size;
        o.Bold = bold;
        return LayoutText(text, 0, 0, 0, o, false).x;
    }

    glm::vec2 UIContext::TextSize(const std::string& text, float width, float size, bool bold) {
        UITextOptions o;
        o.Size = size;
        o.Bold = bold;
        return LayoutText(text, 0, 0, width, o, false);
    }

    bool UIContext::HasGlyphs(const std::string& source, bool bold) {
        ImFont* font = FontFor(bold);
        if (!font || !font->ContainerAtlas || !font->ContainerAtlas->IsBuilt()) return false;
        const std::string text = TextShaping::ShapeArabic(Localization::NeedsExpand(source) ? Localization::Get().Expand(source) : source);
        for (size_t i = 0; i < text.size();) {
            const uint32_t c = ReadCp(text, i);
            if (c == ' ' || c == '\n' || c == '\t') continue;
            if (!font->FindGlyphNoFallback((ImWchar)c)) return false;
        }
        return true;
    }

    // Lays text out from (x, y), wrapping at `width` (0: only at line breaks). Returns the widest
    // line and the height. emit: also write the text items (lines aligned within `width`).
    glm::vec2 UIContext::LayoutText(const std::string& source, float x, float y, float width, const UITextOptions& o, bool emit) {
        // {@key} -> the current language's text first, so it is measured and wrapped as itself (Localization)
        const std::string& text = Localization::NeedsExpand(source) ? Localization::Get().Expand(source) : source;
        const float size = o.Size > 0.0f ? o.Size : Theme.TextSize;
        const glm::vec3 base = o.HasColor ? o.Color : (o.Muted ? Theme.MutedColor : Theme.TextColor);
        std::vector<Piece> pieces = SplitWide(ParseMarkup(text, base, o.Bold));
        if (pieces.empty()) return glm::vec2(0.0f);
        // Right-to-left text (TextShaping): Arabic letters joined per word before measuring (the logical order is kept
        // for wrapping); each paragraph's direction from its first strong letter; lines reordered for display below
        const bool bidi = TextShaping::HasRtl(text);
        std::vector<TextShaping::Direction> paraDir;          // per piece: its paragraph's direction
        if (bidi) {
            for (Piece& p : pieces) if (!p.Newline) p.Text = TextShaping::ShapeArabic(p.Text);
            paraDir.resize(pieces.size());
            for (size_t i = 0; i < pieces.size();) {
                size_t j = i;
                std::string para;
                while (j < pieces.size() && !pieces[j].Newline) { para += pieces[j].Text; para += ' '; j++; }
                const TextShaping::Direction d = TextShaping::FirstStrong(para);
                for (size_t k = i; k <= j && k < pieces.size(); k++) paraDir[k] = d;
                i = j + 1;
            }
        }
        for (Piece& p : pieces) p.Width = p.Newline ? 0.0f : Measure(p.Text, size, p.Bold);
        const float space = Measure(" ", size, false);
        const float lineH = size * kLineSpacing;

        // Lines of piece indices; a "word" is a piece plus the pieces glued to it (no space between)
        std::vector<std::vector<size_t>> lines(1);
        std::vector<float> widths(1, 0.0f);
        for (size_t i = 0; i < pieces.size();) {
            if (pieces[i].Newline) { lines.emplace_back(); widths.push_back(0.0f); i++; continue; }
            size_t j = i + 1;
            float w = pieces[i].Width;
            while (j < pieces.size() && !pieces[j].Newline && !pieces[j].SpaceBefore && !pieces[j].BreakBefore) w += pieces[j++].Width;
            const float gap = lines.back().empty() || !pieces[i].SpaceBefore ? 0.0f : space;
            // (a hair of tolerance: Label lays text out at exactly its measured width, and float rounding must not
            // push the last word onto a line of its own)
            if (width > 0.0f && !lines.back().empty() && widths.back() + gap + w > width + 0.01f) {
                lines.emplace_back();
                widths.push_back(0.0f);
            }
            const bool first = lines.back().empty();
            for (size_t k = i; k < j; k++) {
                if (k == i && first) pieces[k].SpaceBefore = false;     // no space at the start of a line
                lines.back().push_back(k);
            }
            widths.back() += (first ? 0.0f : gap) + w;
            i = j;
        }

        float maxW = 0.0f;
        for (float w : widths) maxW = std::max(maxW, w);
        if (emit) {
            const float boxW = width > 0.0f ? width : maxW;
            for (size_t l = 0; l < lines.size(); l++) {
                const bool rtlLine = bidi && !lines[l].empty() && paraDir[lines[l][0]] == TextShaping::Direction::RightToLeft;
                // the start of a right-to-left line is its right (in a mirrored panel, mirroring does that)
                const int align = rtlLine && o.Align == 0 && !m_MirrorNow ? 2 : o.Align;
                float cx = x + (boxW - widths[l]) * 0.5f * (float)align;
                const float cy = y + lineH * (float)l + (lineH - size) * 0.5f;
                // in a mirrored panel a line moves as one (its runs keep their order)
                if (m_MirrorNow && m_Out) m_Rigid.push_back(Rigid{ m_Out->size(), SIZE_MAX, cx, widths[l] });
                struct LineEnd {
                    UIContext& U; bool On;
                    ~LineEnd() { if (On && U.m_Out) U.m_Rigid.back().End = U.m_Out->size(); }
                } lineEnd{ *this, m_MirrorNow && m_Out != nullptr };
                if (bidi) {
                    // the line's characters in display order, then runs of one style left to right
                    std::string logical;
                    std::vector<int> owner;                    // per code point: its piece
                    for (size_t k : lines[l]) {
                        const Piece& p = pieces[k];
                        if (p.SpaceBefore) { logical += ' '; owner.push_back((int)k); }
                        for (size_t i = 0; i < p.Text.size(); i++)
                            if (((unsigned char)p.Text[i] & 0xC0) != 0x80) owner.push_back((int)k);
                        logical += p.Text;
                    }
                    std::vector<int> order;
                    const std::u32string vis = TextShaping::Decode(TextShaping::VisualLine(logical,
                        lines[l].empty() ? TextShaping::Direction::Neutral : paraDir[lines[l][0]], &order));
                    std::u32string run;
                    const Piece* style = nullptr;
                    auto flush = [&]() {
                        if (!style || run.empty()) return;
                        const std::string s = TextShaping::Encode(run);
                        EmitText(s, cx, cy, size, style->Color, o.Alpha, style->Bold, o.Shadow);
                        cx += Measure(s, size, style->Bold);
                        run.clear();
                    };
                    for (size_t i = 0; i < vis.size() && i < order.size(); i++) {
                        const Piece* ps = &pieces[owner[order[i]]];
                        if (style && (style->Color != ps->Color || style->Bold != ps->Bold) && vis[i] != U' ') { flush(); style = ps; }
                        if (!style) style = ps;
                        run.push_back(vis[i]);
                    }
                    flush();
                    continue;
                }
                // Merge neighbours of one style into one item
                std::string run;
                float runX = cx;
                const Piece* style = nullptr;
                auto flushRun = [&]() {
                    if (style && !run.empty())
                        EmitText(run, runX, cy, size, style->Color, o.Alpha, style->Bold, o.Shadow);
                    run.clear();
                };
                for (size_t k : lines[l]) {
                    const Piece& p = pieces[k];
                    const float gap = p.SpaceBefore ? space : 0.0f;
                    if (style && style->Color == p.Color && style->Bold == p.Bold) {
                        if (p.SpaceBefore) run += ' ';
                        run += p.Text;
                    }
                    else {
                        flushRun();
                        style = &p;
                        runX = cx + gap;
                        run = p.Text;
                    }
                    cx += gap + p.Width;
                }
                flushRun();
            }
        }
        return glm::vec2(maxW, lineH * (float)lines.size());
    }

    // ------------------------------------------------------------------ containers
    bool UIContext::BeginPanel(const std::string& id, const UIPanelOptions& o) {
        const float pad = o.Padding >= 0.0f ? o.Padding : Theme.Padding;
        // Auto sizes: as big as last frame (they can't be known before the content is laid out)
        const bool autoH = o.H <= 0.0f, autoW = o.W <= 0.0f;
        float h = o.H, w = o.W;
        if (autoH) { auto it = m_PanelHeight.find(id); h = it != m_PanelHeight.end() ? it->second : 0.0f; }
        if (autoW) { auto it = m_PanelWidth.find(id); w = it != m_PanelWidth.end() ? it->second : 0.0f; }
        // right to left: mirrored (its anchor too, unless MirrorPlace is off)
        if (!UIDirKnown(o.Dir)) throw std::runtime_error("ui panel '" + id + "': unknown dir '" + o.Dir + "' (auto, ltr, rtl)");
        const bool mirror = o.Dir == "rtl" || (o.Dir != "ltr" && RightToLeft());
        const float ax = mirror && o.MirrorPlace ? 1.0f - o.X : o.X;
        const float pvx = mirror && o.MirrorPlace ? 1.0f - o.Pivot.x : o.Pivot.x;
        Rect r{ ax * m_VW - w * pvx, o.Y * kUnitH - h * o.Pivot.y, w, h };

        Box b;
        b.K = Box::Kind::Panel;
        b.Id = id;
        b.Outer = r;
        b.Padding = pad;
        b.AutoH = autoH;
        b.AutoW = autoW;
        b.X = r.X + pad;
        b.MaxRight = b.X;
        b.W = autoW ? m_VW : std::max(0.0f, w - 2.0f * pad);
        b.Y = b.CurY = b.StartY = r.Y + pad;
        b.Spacing = Theme.Spacing;
        const size_t before = m_Out ? m_Out->size() : 0;
        b.FirstItem = before;
        // transitions (UIPanelOptions::Anim)
        if (!o.Anim.empty() && o.Anim != "none") {
            if (!UIPanelAnimKnown(o.Anim)) throw std::runtime_error("ui panel '" + id + "': unknown anim '" + o.Anim + "'");
            PanelAnim& a = m_PanelAnims[id];
            if (!m_PrevAnimDrawn.count(id)) a.T = 0.0f;   // appearing: from the start
            m_AnimDrawn.insert(id);
            const float step = (o.AnimTime > 0.0f && !m_ReduceMotion) ? m_Dt / o.AnimTime : 1.0f;   // reduced motion: at once
            a.T = std::clamp(a.T + (o.Open ? step : -step), 0.0f, 1.0f);
            float e = 1.0f;
            const std::string ease = !o.Ease.empty() ? o.Ease : (o.Anim == "pop" ? "back" : "out");
            if (!UIEase(ease, a.T, e)) throw std::runtime_error("ui panel '" + id + "': unknown ease '" + ease + "'");
            b.Animated = a.T < 1.0f;
            b.Discard = !o.Open && a.T <= 0.0f;
            const float kSlide = 40.0f;
            b.FxAlpha = std::clamp(o.Anim == "pop" ? a.T * 2.0f : e, 0.0f, 1.0f);
            if (o.Anim == "slide_up") b.FxDy = (1.0f - e) * kSlide;
            else if (o.Anim == "slide_down") b.FxDy = -(1.0f - e) * kSlide;
            else if (o.Anim == "slide_left") b.FxDx = (1.0f - e) * kSlide;
            else if (o.Anim == "slide_right") b.FxDx = -(1.0f - e) * kSlide;
            else if (o.Anim == "pop") b.FxScale = 0.8f + 0.2f * e;
        }
        else if (!o.Open) b.Discard = true;
        m_Inert = !o.Open;
        const std::string& image = !o.Image.empty() ? o.Image : Theme.PanelImage;
        const float slice = o.Slice >= 0.0f ? o.Slice : Theme.PanelSlice;
        const glm::vec3 color = o.HasColor ? o.Color : (image.empty() ? Theme.PanelColor : glm::vec3(1.0f));
        const float alpha = o.Alpha >= 0.0f ? o.Alpha : (image.empty() ? Theme.PanelAlpha : 1.0f);   // framed: opaque
        EmitFrame(r, color, alpha, image, slice, Theme.Rounding);
        if (m_Out) for (size_t i = before; i < m_Out->size(); i++) b.Patch.push_back(i);
        b.Mirror = mirror;
        b.OuterMirror = m_MirrorNow;
        b.OuterAxis = m_MirrorAxis;
        b.OuterPX = m_PX;
        b.OuterRigid = std::move(m_Rigid);
        m_Rigid.clear();
        m_MirrorNow = mirror;
        m_MirrorAxis = mirror ? 2.0f * r.X + r.W : 0.0f;   // (an auto-width panel: last frame's width)
        m_PX = mirror ? m_MirrorAxis - m_RawPX : m_RawPX;    // the pointer as the panel lays out (unmirrored)
        m_Stack.push_back(std::move(b));
        if (!m_Inert) m_Panels.emplace_back(id, r);   // a closing panel takes no hover (what is under it gets it)

        bool open = true;
        Box& top = m_Stack.back();
        if (o.Close && !m_Inert) {
            m_ClosablePanels.push_back(id);
            if (m_BackPressed && !m_BackUsed && m_BackPanel == id) { open = false; m_BackUsed = true; }   // Back closes it
            const float s = 26.0f;
            const Rect cr{ r.X + r.W - pad - s + 4.0f, r.Y + pad - 4.0f, s, s };
            const std::string cid = MakeId("__close");
            const bool hovered = !m_Dragging && Hover(cr);
            if (hovered && m_Pressed) m_ActiveId = cid;
            if (hovered && m_Released && m_ActiveId == cid) open = false;
            EmitText("x", cr.X + s * 0.5f, cr.Y + (s - 22.0f) * 0.5f - 2.0f, 22.0f,
                hovered ? glm::vec3(1.0f) : Theme.MutedColor, 1.0f, true, false, 1);
        }
        if (!o.Title.empty()) {
            UITextOptions t;
            t.Size = Theme.TitleSize;
            t.Bold = true;
            t.HasColor = true;
            t.Color = Theme.TitleColor;
            const glm::vec2 tm = LayoutText(o.Title, top.X, top.CurY, autoW ? 0.0f : top.W - (o.Close ? 30.0f : 0.0f), t, true);
            top.MaxRight = std::max(top.MaxRight, top.X + tm.x + (o.Close ? 30.0f : 0.0f));
            top.CurY += tm.y + 2.0f;
            const float lineW = autoW ? std::max(0.0f, w - 2.0f * pad) : top.W;
            ScriptUIItem& line = Emit(ScriptUIItem::Type::Rect, top.X, top.CurY, lineW, 1.0f);
            line.Color = Theme.BorderColor;
            line.Alpha = Theme.BorderAlpha;
            top.CurY += 1.0f + Theme.Spacing + 2.0f;
        }
        else if (o.Close) {
            top.CurY += 22.0f;
        }
        return open;
    }

    void UIContext::EndPanel() {
        while (!m_Stack.empty() && m_Stack.back().K != Box::Kind::Panel) CloseTop();
        if (m_Stack.empty()) throw std::runtime_error("ui.end_panel without ui.begin_panel");
        Box b = std::move(m_Stack.back());
        m_Stack.pop_back();
        if (b.AutoH) {
            const float content = std::max(0.0f, b.CurY - b.StartY - (b.CurY > b.StartY ? b.Spacing : 0.0f));
            const float h = content + 2.0f * b.Padding;
            m_PanelHeight[b.Id] = h;
            if (m_Out) for (size_t i : b.Patch) if (i < m_Out->size()) (*m_Out)[i].H = h / kUnitH;
            for (auto& [id, r] : m_Panels) if (id == b.Id) r.H = h;
        }
        if (b.AutoW) {
            const float w = std::max(0.0f, b.MaxRight - b.X) + 2.0f * b.Padding;
            m_PanelWidth[b.Id] = w;
            if (m_Out) for (size_t i : b.Patch) if (i < m_Out->size()) (*m_Out)[i].W = w / m_VW;
            for (auto& [id, r] : m_Panels) if (id == b.Id) r.W = w;
        }
        for (auto& [id, r] : m_Panels) if (id == b.Id) m_Last = r;   // ui.last_rect() after end_panel: the panel
        m_LastId.clear();
        m_Inert = false;
        // right to left: back to what was in effect outside the panel
        const float axis = 2.0f * b.Outer.X + (b.AutoW ? m_PanelWidth[b.Id] : b.Outer.W);
        std::vector<Rigid> rigid = std::move(m_Rigid);
        m_Rigid = std::move(b.OuterRigid);
        m_MirrorNow = b.OuterMirror;
        m_MirrorAxis = b.OuterAxis;
        m_PX = b.OuterPX;
        if (!m_Out || b.FirstItem > m_Out->size()) return;
        if (b.Discard) { m_Out->resize(b.FirstItem); return; }   // closed: nothing drawn
        if (b.Mirror) MirrorItems(b.FirstItem, axis, rigid);   // (first: the rigid groups are in layout units)
        if (b.Animated) PanelFx(b);
    }

    void UIContext::MirrorItems(size_t first, float axis, const std::vector<Rigid>& rigid) {
        // Every item reflected about the panel's middle (axis = its left + right), except the rigid groups (text
        // lines, text fields), which move as a whole to where their box is reflected. Text items are anchored by
        // their alignment, so left becomes right.
        const float A = axis / m_VW;
        std::vector<float> shift(m_Out->size() - first, std::nanf(""));
        for (const Rigid& g : rigid)
            for (size_t i = std::max(g.First, first); i < g.End && i < m_Out->size(); i++)
                shift[i - first] = (axis - 2.0f * g.X - g.W) / m_VW;
        for (size_t i = first; i < m_Out->size(); i++) {
            ScriptUIItem& it = (*m_Out)[i];
            const float dx = shift[i - first];
            if (!std::isnan(dx)) { if (it.Kind != ScriptUIItem::Type::ClipPop) it.X += dx; continue; }
            switch (it.Kind) {
            case ScriptUIItem::Type::ClipPop: break;
            case ScriptUIItem::Type::Text: it.X = A - it.X; it.Align = 2 - it.Align; break;
            case ScriptUIItem::Type::Map:
            case ScriptUIItem::Type::Shape: it.X = A - it.X; break;
            default: it.X = A - it.X - it.W; break;
            }
        }
        for (NavItem& n : m_NavItems)            // the focusable widgets: where they are on screen
            if (n.OutIndex >= first) {
                n.R.X = axis - n.R.X - n.R.W;
                n.Mirrored = true;
                if (n.Id == m_NavId) m_NavRect = n.R;
            }
    }

    void UIContext::PanelFx(const Box& b) {
        // the transition: every item of the panel faded, moved and scaled about the panel's middle (0..1 of the view)
        const float w = b.AutoW ? m_PanelWidth[b.Id] : b.Outer.W, h = b.AutoH ? m_PanelHeight[b.Id] : b.Outer.H;
        const float cx = (b.Outer.X + w * 0.5f) / m_VW, cy = (b.Outer.Y + h * 0.5f) / kUnitH;
        const float dx = (b.Mirror ? -b.FxDx : b.FxDx) / m_VW, dy = b.FxDy / kUnitH, s = b.FxScale;
        for (size_t i = b.FirstItem; i < m_Out->size(); i++) {
            ScriptUIItem& it = (*m_Out)[i];
            it.Alpha *= b.FxAlpha;
            it.X = cx + (it.X - cx) * s + dx;
            it.Y = cy + (it.Y - cy) * s + dy;
            it.W *= s;
            it.H *= s;
            it.Size *= s;
            it.Rounding *= s;
            it.Thickness *= s;
        }
    }

    void UIContext::BeginColumn(float width) {
        if (m_Stack.empty()) throw std::runtime_error("ui.begin_column: call it inside a panel");
        const Box& parent = m_Stack.back();
        const bool inRow = parent.K == Box::Kind::Row;
        Box col;
        col.K = Box::Kind::Column;
        col.Id = parent.Id;
        col.X = inRow ? parent.CurX : parent.X;
        float pre = 0.0f;
        if (inRow) { pre = RowPre(parent); m_Stack.back().Pre.push_back(pre); }   // (parent is that back())
        col.Y = col.CurY = col.StartY = inRow ? parent.Y + pre : parent.CurY;
        col.W = width > 0.0f ? width : Avail();
        col.MaxRight = col.X;
        col.Spacing = Theme.Spacing;
        col.ItemStart = m_Out ? m_Out->size() : 0;
        m_Stack.push_back(std::move(col));
    }

    void UIContext::EndColumn() {
        if (m_Stack.empty() || m_Stack.back().K != Box::Kind::Column) throw std::runtime_error("ui.end_column without ui.begin_column");
        Box col = std::move(m_Stack.back());
        m_Stack.pop_back();
        const float h = std::max(0.0f, col.CurY - col.StartY - (col.CurY > col.StartY ? col.Spacing : 0.0f));
        ChildDone(col.X, col.Y, col.W, h, col.ItemStart);
    }

    void UIContext::BeginRow(float spacing) {
        if (m_Stack.empty()) throw std::runtime_error("ui.begin_row: call it inside a panel");
        const Box& parent = m_Stack.back();
        Box row;
        row.K = Box::Kind::Row;
        row.Id = parent.Id;
        row.X = parent.K == Box::Kind::Row ? parent.CurX : parent.X;
        float pre = 0.0f;
        if (parent.K == Box::Kind::Row) { pre = RowPre(parent); m_Stack.back().Pre.push_back(pre); }
        row.Y = parent.K == Box::Kind::Row ? parent.Y + pre : parent.CurY;
        {
            const std::string& panel = CurrentPanel();
            row.RowKey = panel + "#" + std::to_string(m_RowCount[panel]++);
        }
        row.W = Avail();
        row.CurX = row.X;
        row.MaxRight = row.X;
        row.Spacing = spacing >= 0.0f ? spacing : Theme.Spacing;
        row.ItemStart = m_Out ? m_Out->size() : 0;
        m_Stack.push_back(std::move(row));
    }

    void UIContext::EndRow() {
        if (m_Stack.empty() || m_Stack.back().K != Box::Kind::Row) throw std::runtime_error("ui.end_row without ui.begin_row");
        Box row = std::move(m_Stack.back());
        m_Stack.pop_back();
        // Centre each child vertically in the row. Each was placed at last frame's centring (what the pointer was
        // tested against); only what changed since is moved here, and the new centring is kept for next frame.
        std::vector<float>& keep = m_RowDy[row.RowKey];
        keep.assign(row.Children.size(), 0.0f);
        if (m_Out) {
            for (size_t c = 0; c < row.Children.size(); c++) {
                const auto [start, h] = row.Children[c];
                const size_t end = c + 1 < row.Children.size() ? std::get<0>(row.Children[c + 1]) : m_Out->size();
                const float want = std::max(0.0f, (row.LineH - h) * 0.5f);
                keep[c] = want;
                const float pre = c < row.Pre.size() ? row.Pre[c] : 0.0f;
                const float dy = (want - pre) / kUnitH;
                if (std::abs(dy) > 1e-6f) {
                    for (size_t i = start; i < end && i < m_Out->size(); i++) (*m_Out)[i].Y += dy;
                    for (NavItem& n : m_NavItems)    // the focusable widgets in it move down with it
                        if (n.OutIndex >= start && n.OutIndex < end) {
                            n.R.Y += dy * kUnitH;
                            n.ContentY += dy * kUnitH;
                            if (n.Id == m_NavId) m_NavRect = n.R;
                        }
                }
            }
        }
        const float used = std::max(0.0f, row.MaxRight - row.X);
        ChildDone(row.X, row.Y, used, row.LineH, row.ItemStart);
    }

    void UIContext::BeginScroll(const std::string& id, float height) {
        const std::string sid = MakeId(id);
        const float w = Avail();
        const Rect outer = Place(w, height);
        const float content = m_ScrollContent.count(sid) ? m_ScrollContent[sid] : 0.0f;
        const float maxOff = std::max(0.0f, content - height);
        float& off = m_ScrollOffset[sid];

        if (Hover(outer) && m_Wheel != 0.0f) off -= m_Wheel * 48.0f;
        // Dragging the thumb
        const float thumbH = content > height ? std::max(24.0f, height * height / content) : height;
        const Rect track{ outer.X + outer.W - 8.0f, outer.Y, 8.0f, height };
        const std::string bar = sid + "/bar";
        if (maxOff > 0.0f && Hover(track) && m_Pressed) { m_ActiveId = bar; m_PressY = m_PY; }
        if (m_ActiveId == bar && m_Down && maxOff > 0.0f)
            off = (m_PY - outer.Y - thumbH * 0.5f) / std::max(1.0f, height - thumbH) * maxOff;
        // Navigation moved the focus to a widget in here: scroll it into view
        if (!m_NavScrollTo.empty())
            if (const NavItem* t = PrevNavItem(m_NavScrollTo); t && t->ScrollId == sid) {
                const float margin = 6.0f;
                if (t->ContentY - margin < off) off = t->ContentY - margin;
                if (t->ContentY + t->R.H + margin > off + height) off = t->ContentY + t->R.H + margin - height;
                m_NavScrollTo.clear();
            }
        off = std::clamp(off, 0.0f, maxOff);

        const Rect clip = Clip();
        const float x0 = std::max(clip.X, outer.X), y0 = std::max(clip.Y, outer.Y);
        const float x1 = std::min(clip.X + clip.W, outer.X + outer.W), y1 = std::min(clip.Y + clip.H, outer.Y + outer.H);
        const Rect inner{ x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0) };
        Emit(ScriptUIItem::Type::ClipPush, inner.X, inner.Y, inner.W, inner.H);
        m_Clips.push_back(inner);

        Box b;
        b.K = Box::Kind::Scroll;
        b.Id = CurrentPanel();
        b.ScrollId = sid;
        b.Outer = outer;
        b.X = outer.X;
        b.W = std::max(0.0f, w - 12.0f);       // room for the scroll bar
        b.Y = b.CurY = b.StartY = outer.Y - off;
        b.Spacing = Theme.Spacing;
        b.Scroll = off;
        m_Stack.push_back(std::move(b));
    }

    void UIContext::EndScroll() {
        if (m_Stack.empty() || m_Stack.back().K != Box::Kind::Scroll) throw std::runtime_error("ui.end_scroll without ui.begin_scroll");
        Box b = std::move(m_Stack.back());
        m_Stack.pop_back();
        const float content = std::max(0.0f, b.CurY - b.StartY - (b.CurY > b.StartY ? b.Spacing : 0.0f));
        m_ScrollContent[b.ScrollId] = content;
        Emit(ScriptUIItem::Type::ClipPop, 0, 0, 0, 0);
        if (!m_Clips.empty()) m_Clips.pop_back();

        const float h = b.Outer.H;
        if (content > h + 0.5f) {
            const float thumbH = std::max(24.0f, h * h / content);
            const float t = b.Scroll / (content - h);
            const float x = b.Outer.X + b.Outer.W - 6.0f;
            ScriptUIItem& track = Emit(ScriptUIItem::Type::Rect, x, b.Outer.Y, 5.0f, h);
            track.Color = glm::vec3(1.0f);
            track.Alpha = 0.06f;
            track.Rounding = 2.5f;
            ScriptUIItem& thumb = Emit(ScriptUIItem::Type::Rect, x, b.Outer.Y + (h - thumbH) * t, 5.0f, thumbH);
            thumb.Color = glm::vec3(1.0f);
            thumb.Alpha = m_ActiveId == b.ScrollId + "/bar" ? 0.6f : 0.32f;
            thumb.Rounding = 2.5f;
        }
        m_Last = b.Outer;
    }

    // ------------------------------------------------------------------ widgets
    void UIContext::Label(const std::string& text, const UITextOptions& o) {
        const float avail = o.Width > 0.0f ? o.Width : Avail();
        const float natural = LayoutText(text, 0, 0, 0, o, false).x;
        // right-to-left text starts on the right: it takes the width it has (not in a row: there it stays its size)
        const bool rtl = o.Align == 0 && !m_Stack.empty() && m_Stack.back().K != Box::Kind::Row &&
            TextShaping::FirstStrong(Localization::NeedsExpand(text) ? Localization::Get().Expand(text) : text) == TextShaping::Direction::RightToLeft;
        float w = (o.Align != 0 || rtl || (o.Wrap && natural > avail)) ? avail : natural;
        const float h = LayoutText(text, 0, 0, o.Wrap ? w : 0.0f, o, false).y;
        const Rect r = Place(w, h);
        LayoutText(text, r.X, r.Y, o.Wrap || o.Align != 0 || rtl ? w : 0.0f, o, true);
        m_Last = r;
        m_LastId.clear();
    }

    bool UIContext::Button(const std::string& label, const UIButtonOptions& o) {
        const float size = o.Size > 0.0f ? o.Size : Theme.ButtonTextSize;
        const float tw = TextWidth(label, size, true);
        const float w = o.Fill ? Avail() : (o.W > 0.0f ? o.W : std::max(tw + 2.0f * Theme.Padding, 64.0f));
        const float h = o.H > 0.0f ? o.H : Theme.ButtonHeight;
        const Rect r = Place(w, h);
        const std::string id = MakeId(o.Id.empty() ? label : o.Id);

        const bool nav = NavItemHere(id, r, NavKind::Button, o.DefaultFocus, o.Disabled);
        const bool hovered = !o.Disabled && !m_Dragging && Hover(r);
        if (hovered) SetHot(id);
        if (hovered && m_Pressed) m_ActiveId = id;
        const bool clicked = (hovered && m_Released && m_ActiveId == id) || (nav && m_NavActivate == id);
        const bool held = (hovered && m_Down && m_ActiveId == id) || (nav && !o.Disabled && m_NavIn.Confirm);

        glm::vec3 face = o.HasColor ? o.Color : (o.Selected ? Theme.AccentColor : Theme.ButtonColor);
        float alpha = 0.95f;
        if (o.Disabled) { face *= 0.7f; alpha = 0.5f; }
        else if (held) face *= 0.75f;
        else if (hovered || nav) face = glm::mix(face, glm::vec3(1.0f), 0.16f);
        if (!Theme.ButtonImage.empty()) {
            // a 9-slice frame tinted by the face colour (draw it light grey, so the tint shows true)
            EmitImage(Theme.ButtonImage, r.X, r.Y, r.W, r.H, face, alpha, Theme.ButtonSlice);
        } else {
            ScriptUIItem& f = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, r.W, r.H);
            f.Color = face;
            f.Alpha = alpha;
            f.Rounding = Theme.Rounding;
            ScriptUIItem& b = Emit(ScriptUIItem::Type::Border, r.X, r.Y, r.W, r.H);
            b.Color = o.Selected ? glm::mix(Theme.AccentColor, glm::vec3(1.0f), 0.4f) : glm::vec3(1.0f);
            b.Alpha = (hovered ? 0.5f : 0.2f) * alpha;
            b.Rounding = Theme.Rounding;
            b.Thickness = 1.5f;
        }

        UITextOptions t;
        t.Size = size;
        t.Bold = true;
        t.Shadow = true;
        t.Align = 1;
        t.HasColor = true;
        t.Color = o.Disabled ? Theme.MutedColor : glm::vec3(1.0f);
        LayoutText(label, r.X, r.Y + (h - size * kLineSpacing) * 0.5f, r.W, t, true);
        if (nav) NavRing(r);

        m_Last = r;
        m_LastId = id;
        if (!o.Tooltip.empty()) Tooltip(o.Tooltip);
        return clicked && !o.Disabled;
    }

    void UIContext::Image(const std::string& path, float w, float h, const glm::vec3& color, float alpha) {
        if (w <= 0.0f) w = 64.0f;
        if (h <= 0.0f) h = w;
        const Rect r = Place(w, h);
        EmitImage(path, r.X, r.Y, r.W, r.H, color, alpha, 0.0f);
        m_Last = r;
        m_LastId.clear();
    }

    void UIContext::Bar(float fraction, float w, float h, const glm::vec3& color, const glm::vec3& back, const std::string& text) {
        if (w <= 0.0f) w = Avail();
        if (h <= 0.0f) h = 18.0f;
        const Rect r = Place(w, h);
        const float round = std::min(h * 0.5f, Theme.Rounding);
        ScriptUIItem& bg = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, r.W, r.H);
        bg.Color = back;
        bg.Alpha = 0.75f;
        bg.Rounding = round;
        const float f = std::clamp(fraction, 0.0f, 1.0f);
        if (f > 0.0f) {
            ScriptUIItem& fill = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, r.W * f, r.H);
            fill.Color = color;
            fill.Rounding = round;
        }
        if (!text.empty()) {
            UITextOptions t;
            t.Size = std::max(10.0f, h * 0.72f);
            t.Bold = true;
            t.Shadow = true;
            t.Align = 1;
            t.HasColor = true;
            t.Color = glm::vec3(1.0f);
            LayoutText(text, r.X, r.Y + (h - t.Size * kLineSpacing) * 0.5f, r.W, t, true);
        }
        m_Last = r;
        m_LastId.clear();
    }

    UISlotResult UIContext::Slot(const std::string& slotId, const UISlotOptions& o) {
        UISlotResult res;
        const float size = o.Size > 0.0f ? o.Size : Theme.SlotSize;
        const Rect r = Place(size, size);
        const std::string id = MakeId(slotId);

        const bool nav = NavItemHere(id, r, NavKind::Slot, o.DefaultFocus);
        const bool hovered = Hover(r);
        res.Hovered = hovered || nav;
        if (hovered) SetHot(id);
        // Navigation: Confirm picks a draggable slot's icon up, and puts it down on the next slot it confirms
        // (the same slot: put back); otherwise it clicks. Secondary right-clicks.
        if (nav && m_NavActivate == id) {
            if (m_NavCarry) {
                if (m_DragId != id && o.Accept) res.Dropped = true;
                m_Dragging = m_NavCarry = false;
                m_DragEnded = true;
                m_DragId.clear();
                m_DragIcon.clear();
            }
            else if (o.Draggable && !o.Icon.empty()) {
                m_Dragging = m_NavCarry = true;
                m_DragId = id;
                m_DragIcon = o.Icon;
                res.DragStarted = true;
            }
            else res.Clicked = true;
        }
        if (nav && m_NavSecondary == id && !m_NavCarry) res.RightClicked = true;
        if (hovered && m_Pressed) { m_ActiveId = id; m_PressX = m_PX; m_PressY = m_PY; }
        if (hovered && m_RightPressed) res.RightClicked = true;
        if (o.Draggable && !o.Icon.empty() && m_ActiveId == id && m_Down && !m_Dragging &&
            std::hypot(m_PX - m_PressX, m_PY - m_PressY) > kDragThreshold) {
            m_Dragging = true;
            m_DragId = id;
            m_DragIcon = o.Icon;
            res.DragStarted = true;
        }
        if (hovered && m_Released) {
            if (m_Dragging) res.Dropped = o.Accept && m_DragId != id;
            else if (m_ActiveId == id) res.Clicked = true;
        }

        const bool target = m_Dragging && (m_NavCarry ? nav : hovered) && o.Accept && m_DragId != id;
        const glm::vec3 bg = o.HasColor ? o.Color : Theme.SlotColor;
        if (!Theme.SlotImage.empty()) EmitImage(Theme.SlotImage, r.X, r.Y, r.W, r.H, glm::vec3(1.0f), 1.0f, Theme.SlotSlice);
        else {
            ScriptUIItem& f = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, r.W, r.H);
            f.Color = hovered && !m_Dragging ? glm::mix(bg, glm::vec3(1.0f), 0.08f) : bg;
            f.Alpha = 0.95f;
            f.Rounding = 6.0f;
        }
        ScriptUIItem& b = Emit(ScriptUIItem::Type::Border, r.X, r.Y, r.W, r.H);
        b.Rounding = 6.0f;
        if (target)            { b.Color = Theme.AccentColor; b.Alpha = 1.0f; b.Thickness = 2.5f; }
        else if (o.Highlight)  { b.Color = Theme.TitleColor;  b.Alpha = 0.9f; b.Thickness = 2.0f; }
        else if (hovered || nav) { b.Color = glm::vec3(1.0f); b.Alpha = 0.45f; b.Thickness = 1.5f; }
        else                   { b.Color = Theme.BorderColor; b.Alpha = Theme.BorderAlpha + 0.06f; }

        if (!o.Icon.empty()) {
            const float inset = size * 0.1f;
            const float alpha = (m_Dragging && m_DragId == id) ? 0.3f : o.IconAlpha;
            EmitImage(o.Icon, r.X + inset, r.Y + inset, size - 2 * inset, size - 2 * inset, glm::vec3(1.0f), alpha, 0.0f);
        }
        if (o.Count > 1) {
            const float ts = std::max(11.0f, size * 0.27f);
            EmitText(std::to_string(o.Count), r.X + size - 5.0f, r.Y + size - ts * 1.15f, ts, glm::vec3(1.0f), 1.0f, true, true, 2);
        }
        if (nav) NavRing(r);
        m_Last = r;
        m_LastId = id;
        if (!o.Tooltip.empty()) Tooltip(o.Tooltip);
        return res;
    }

    int UIContext::Tabs(const std::string& id, const std::vector<std::string>& labels, int current) {
        BeginRow(4.0f);
        for (size_t i = 0; i < labels.size(); i++) {
            UIButtonOptions b;
            b.Id = id + "/" + std::to_string(i);
            b.Selected = (int)i == current;
            if (Button(labels[i], b)) current = (int)i;
        }
        EndRow();
        return current;
    }

    void UIContext::Space(float h) {
        if (!m_Stack.empty() && m_Stack.back().K == Box::Kind::Row) Place(h, 0.0f);
        else Place(0.0f, h);
        m_LastId.clear();
    }

    void UIContext::Separator() {
        if (!m_Stack.empty() && m_Stack.back().K == Box::Kind::Row) { Space(Theme.Spacing); return; }
        const Rect r = Place(Avail(), 1.0f);
        ScriptUIItem& line = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, r.W, 1.0f);
        line.Color = Theme.BorderColor;
        line.Alpha = Theme.BorderAlpha;
        m_Last = r;
        m_LastId.clear();
    }

    void UIContext::Tooltip(const std::string& text) {
        if (text.empty() || m_Dragging) return;
        bool hovered;
        if (m_LastId.empty()) {
            hovered = Hover(m_Last) && !m_HotFromNav;   // (the navigation focus's tooltip wins)
            if (hovered) m_HotId = CurrentPanel() + "/tip:" + text;
        }
        else hovered = m_LastId == m_HotId;
        if (hovered) m_PendingTooltip = text;
    }

    // ------------------------------------------------------------------ text field
    void UIContext::TakeFocus(const std::string& id, const std::string& text, bool selectAll) {
        m_FocusId = id;
        m_EditText = m_EditOriginal = m_EditReturned = text;
        m_Caret = text.size();
        m_Anchor = selectAll ? 0 : m_Caret;
        m_ScrollX = 0.0f;
        m_CaretPx = -1.0f;
        m_Blink = 0.0f;
        m_NavId = id;                            // navigation goes on from the field being typed in
    }

    // ------------------------------------------------------------------ on-screen keyboard
    namespace {
        // Kind: 0 a character, 1 Backspace, 2 Enter, 3 Shift, 4 Space, 5 caret left, 6 caret right, 7 Done
        struct OskKey { const char* Lower; const char* Upper; int Row, Col, Span, Kind; };
        const OskKey kOskKeys[] = {
            { "1", "!", 0, 0, 1, 0 }, { "2", "@", 0, 1, 1, 0 }, { "3", "#", 0, 2, 1, 0 }, { "4", "$", 0, 3, 1, 0 }, { "5", "%", 0, 4, 1, 0 },
            { "6", "^", 0, 5, 1, 0 }, { "7", "&", 0, 6, 1, 0 }, { "8", "*", 0, 7, 1, 0 }, { "9", "(", 0, 8, 1, 0 }, { "0", ")", 0, 9, 1, 0 },
            { "Bksp", "Bksp", 0, 10, 1, 1 },
            { "q", "Q", 1, 0, 1, 0 }, { "w", "W", 1, 1, 1, 0 }, { "e", "E", 1, 2, 1, 0 }, { "r", "R", 1, 3, 1, 0 }, { "t", "T", 1, 4, 1, 0 },
            { "y", "Y", 1, 5, 1, 0 }, { "u", "U", 1, 6, 1, 0 }, { "i", "I", 1, 7, 1, 0 }, { "o", "O", 1, 8, 1, 0 }, { "p", "P", 1, 9, 1, 0 },
            { "-", "_", 1, 10, 1, 0 },
            { "a", "A", 2, 0, 1, 0 }, { "s", "S", 2, 1, 1, 0 }, { "d", "D", 2, 2, 1, 0 }, { "f", "F", 2, 3, 1, 0 }, { "g", "G", 2, 4, 1, 0 },
            { "h", "H", 2, 5, 1, 0 }, { "j", "J", 2, 6, 1, 0 }, { "k", "K", 2, 7, 1, 0 }, { "l", "L", 2, 8, 1, 0 }, { "'", "\"", 2, 9, 1, 0 },
            { "Enter", "Enter", 2, 10, 1, 2 },
            { "Shift", "Shift", 3, 0, 1, 3 }, { "z", "Z", 3, 1, 1, 0 }, { "x", "X", 3, 2, 1, 0 }, { "c", "C", 3, 3, 1, 0 }, { "v", "V", 3, 4, 1, 0 },
            { "b", "B", 3, 5, 1, 0 }, { "n", "N", 3, 6, 1, 0 }, { "m", "M", 3, 7, 1, 0 }, { ",", ";", 3, 8, 1, 0 }, { ".", ":", 3, 9, 1, 0 },
            { "?", "/", 3, 10, 1, 0 },
            { "<", "<", 4, 0, 1, 5 }, { ">", ">", 4, 1, 1, 6 }, { "Space", "Space", 4, 2, 7, 4 }, { "Done", "Done", 4, 9, 2, 7 },
        };
        constexpr int kOskCols = 11, kOskRows = 5;
        constexpr float kOskKeyW = 44.0f, kOskKeyH = 40.0f, kOskGap = 4.0f, kOskPad = 10.0f;
        constexpr float kOskW = kOskCols * (kOskKeyW + kOskGap) - kOskGap + 2 * kOskPad;
        constexpr float kOskH = kOskRows * (kOskKeyH + kOskGap) - kOskGap + 2 * kOskPad;
        // The key at a row covering a column (every row covers every column)
        int OskKeyAt(int row, int col) {
            for (int i = 0; i < (int)std::size(kOskKeys); i++) {
                const OskKey& k = kOskKeys[i];
                if (k.Row == row && col >= k.Col && col < k.Col + k.Span) return i;
            }
            return 0;
        }
    }

    UIContext::Rect UIContext::OskKeyRect(int key) const {
        const OskKey& k = kOskKeys[key];
        return Rect{ m_OskPanel.X + kOskPad + k.Col * (kOskKeyW + kOskGap), m_OskPanel.Y + kOskPad + k.Row * (kOskKeyH + kOskGap),
                     k.Span * (kOskKeyW + kOskGap) - kOskGap, kOskKeyH };
    }

    void UIContext::OskMove(int dx, int dy) {
        if (dy != 0) m_OskRow = std::clamp(m_OskRow + dy, 0, kOskRows - 1);
        if (dx != 0) {
            const OskKey& k = kOskKeys[OskKeyAt(m_OskRow, m_OskCol)];
            const int col = dx > 0 ? k.Col + k.Span : k.Col - 1;
            if (col >= 0 && col < kOskCols) m_OskCol = kOskKeys[OskKeyAt(m_OskRow, col)].Col;
        }
    }

    // What a key does, as text events for the focused field (Done in a multi-line field = Ctrl+Enter)
    void UIContext::OskPress(int key, bool multiline, std::vector<TextEvent>& out) {
        const OskKey& k = kOskKeys[key];
        switch (k.Kind) {
        case 0: {
            const std::string s = m_OskShift ? k.Upper : k.Lower;
            out.push_back(TextEvent{ DecodeCp(s, 0), 0, 0 });
            m_OskShift = false;
            break;
        }
        case 1: out.push_back(TextEvent{ 0, K::Backspace, 0 }); break;
        case 2: out.push_back(TextEvent{ 0, K::Enter, 0 }); break;
        case 3: m_OskShift = !m_OskShift; break;
        case 4: out.push_back(TextEvent{ ' ', 0, 0 }); break;
        case 5: out.push_back(TextEvent{ 0, K::Left, 0 }); break;
        case 6: out.push_back(TextEvent{ 0, K::Right, 0 }); break;
        case 7: out.push_back(TextEvent{ 0, K::Enter, multiline ? (int)Mod::Control : 0 }); break;
        }
    }

    bool UIContext::OnScreenKeyboard(float& x, float& y, float& w, float& h) const {
        if (m_OskId.empty() || m_OskId != m_FocusId) return false;
        x = m_OskPanel.X / m_VW; y = m_OskPanel.Y / kUnitH; w = m_OskPanel.W / m_VW; h = m_OskPanel.H / kUnitH;
        return true;
    }

    void UIContext::DrawOsk() {
        if (m_OskId.empty() || m_OskId != m_FocusId || !m_Out) return;
        const Rect& p = m_OskPanel;
        if (!Theme.PanelImage.empty()) EmitFrame(p, glm::vec3(0.85f), 0.98f, Theme.PanelImage, Theme.PanelSlice, 0.0f);
        else EmitFrame(p, Theme.PanelColor * 0.85f, 0.97f, std::string(), 0.0f, std::min(8.0f, Theme.Rounding));
        const int cursor = OskKeyAt(m_OskRow, m_OskCol);
        for (int i = 0; i < (int)std::size(kOskKeys); i++) {
            const OskKey& k = kOskKeys[i];
            const Rect r = OskKeyRect(i);
            const bool hot = (m_OskNav && i == cursor) || (m_Inside && m_HoverPanel == "#osk" && r.Contains(m_PX, m_PY));
            const bool on = k.Kind == 3 && m_OskShift;
            ScriptUIItem& bg = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, r.W, r.H);
            bg.Color = on ? Theme.AccentColor : hot ? glm::mix(Theme.SlotColor, glm::vec3(1.0f), 0.18f) : Theme.SlotColor;
            bg.Alpha = 0.97f;
            bg.Rounding = std::min(5.0f, Theme.Rounding);
            ScriptUIItem& b = Emit(ScriptUIItem::Type::Border, r.X, r.Y, r.W, r.H);
            b.Rounding = bg.Rounding;
            b.Color = hot ? Theme.AccentColor : Theme.BorderColor;
            b.Alpha = hot ? 1.0f : Theme.BorderAlpha + 0.1f;
            b.Thickness = hot ? 2.0f : 1.0f;
            const std::string label = m_OskShift ? k.Upper : k.Lower;
            const float size = k.Kind == 0 ? Theme.TextSize : Theme.TextSize * 0.8f;
            EmitText(label, r.X + r.W * 0.5f, r.Y + (r.H - size) * 0.5f, size, Theme.TextColor, 1.0f, k.Kind == 0, false, 1);
        }
        m_Panels.push_back({ "#osk", p });       // on top: hover goes to it next frame, not to what lies under it
    }

    UIInputResult UIContext::Input(const std::string& fieldId, const std::string& text, const UIInputOptions& oIn) {
        // What was typed is drawn and measured as it is (no {@key} expansion); the hint and tooltip are localized
        UIInputOptions o = oIn;
        o.Hint = Localization::Get().Expand(o.Hint);
        struct RawScope { bool& f; RawScope(bool& b) : f(b) { f = true; } ~RawScope() { f = false; } } raw(m_RawText);
        const bool multi = o.Multiline && !o.Password;
        const float size = o.Size > 0.0f ? o.Size : Theme.TextSize;
        const float lineH = size * 1.2f;
        const float w = o.W > 0.0f ? o.W : Avail();
        const float padY = multi ? 5.0f : 0.0f;
        const float h = o.H > 0.0f ? o.H : multi ? std::max(1, o.Lines) * lineH + 2.0f * padY : Theme.ButtonHeight;
        const Rect r = Place(w, h);
        const std::string id = MakeId(fieldId);
        if (!o.Disabled) m_InputOrder.push_back(id);
        const float padX = 8.0f;
        const Rect inner{ r.X + padX, r.Y + padY, std::max(0.0f, r.W - 2.0f * padX), std::max(0.0f, r.H - 2.0f * padY) };

        const bool nav = !o.Disabled && NavItemHere(id, r, NavKind::Input, o.DefaultFocus);
        const bool overOsk = m_HoverPanel == "#osk";
        const bool hovered = !o.Disabled && !m_Dragging && !overOsk && Hover(r);
        if (hovered) SetHot(id);
        UIInputResult res;

        // Taking the focus: Tab moved here, the script asked (Focus turned true), Confirm on it (navigation),
        // or a press on the field
        const bool ask = o.Focus && !m_PrevFocusAsks.count(id);
        if (o.Focus) m_FocusAsks.insert(id);
        bool focused = m_FocusId == id;
        bool byNav = false;
        if (o.Disabled && focused) { m_FocusId.clear(); focused = false; }
        if (!o.Disabled && !focused && (m_FocusRequest == id || ask || (nav && m_NavActivate == id))) {
            byNav = nav && m_NavActivate == id;   // (its Enter this frame was the Confirm: not a submit)
            TakeFocus(id, text, o.SelectAll);
            m_FocusRequest.clear();
            focused = true;
            // The on-screen keyboard: always, never, or when the focus came from the gamepad
            if (o.Keyboard == 1 || (o.Keyboard == 0 && byNav && m_NavIn.Gamepad)) OpenOsk(id, byNav && m_NavIn.Gamepad);
        }
        // The script changed the value under the field (cleared it after Enter, say): take its text
        if (focused && text != m_EditReturned) {
            m_EditText = m_EditReturned = text;
            m_Caret = m_Anchor = text.size();
        }

        std::string& s = m_EditText;
        const std::string& cur = focused ? s : text;
        auto display = [&](size_t upTo) {         // what is drawn for s[0, upTo)
            const std::string part = cur.substr(0, upTo);
            return o.Password ? std::string(CountCp(part), '*') : part;
        };

        // Lines (multi-line): byte ranges [first, second) of the text, split at newlines and, with Wrap, after the last
        // space that fits the width (a word longer than the width breaks anywhere)
        auto layoutLines = [&](const std::string& t) {
            std::vector<std::pair<size_t, size_t>> lines;
            if (!multi) { lines.push_back({ 0, t.size() }); return lines; }
            const float maxW = inner.W - 2.0f;
            size_t start = 0;
            for (;;) {
                const size_t nl = t.find('\n', start);
                const size_t end = nl == std::string::npos ? t.size() : nl;
                size_t ls = start;
                do {
                    size_t cut = end;
                    if (o.Wrap && maxW > 1.0f) {
                        size_t lastBreak = std::string::npos;
                        for (size_t j = ls; j < end;) {
                            const size_t nj = NextCp(t, j);
                            if (j > ls && Measure(t.substr(ls, nj - ls), size, false) > maxW) {
                                cut = lastBreak != std::string::npos ? lastBreak : j;
                                break;
                            }
                            if (t[j] == ' ') lastBreak = nj;
                            j = nj;
                        }
                    }
                    lines.push_back({ ls, cut });
                    ls = cut;
                } while (ls < end);
                if (nl == std::string::npos) break;
                start = nl + 1;
            }
            return lines;
        };
        auto lineOf = [](const std::vector<std::pair<size_t, size_t>>& lines, size_t c) {
            for (size_t i = 0; i < lines.size(); i++) {
                if (c < lines[i].first || c > lines[i].second) continue;
                if (c == lines[i].second && i + 1 < lines.size() && lines[i + 1].first == c) continue;   // a soft wrap: the next line
                return i;
            }
            return lines.empty() ? size_t(0) : lines.size() - 1;
        };
        // Right-to-left text (TextShaping): a line's paragraph direction is its first strong letter's, else the
        // panel's; such lines are shown shaped and in display order (BidiLine), right-aligned when right to left
        auto paraRtl = [&](const std::string& t, size_t a) {
            size_t ps = 0;
            if (a > 0) { const size_t nl = t.rfind('\n', a - 1); if (nl != std::string::npos) ps = nl + 1; }
            const size_t pe = t.find('\n', a);
            const TextShaping::Direction d = TextShaping::FirstStrong(t.substr(ps, (pe == std::string::npos ? t.size() : pe) - ps));
            return d == TextShaping::Direction::Neutral ? m_MirrorNow : d == TextShaping::Direction::RightToLeft;
        };
        auto mapOf = [&](const std::string& t, size_t a, size_t z) {
            if (o.Password) return BidiLine{};
            return MapLine(t.substr(a, z - a), size, paraRtl(t, a));
        };
        auto indent = [&](const BidiLine& m) { return m.Active && m.Rtl ? std::max(0.0f, inner.W - 2.0f - m.Width) : 0.0f; };
        // The caret's x at byte c of the line [a, z), from the text's left edge (a right-to-left line's indent included)
        auto xAt = [&](const std::string& t, size_t a, size_t z, size_t c) {
            const BidiLine m = mapOf(t, a, z);
            if (m.Active) return indent(m) + m.CaretX(c - a);
            return o.Password ? Measure(std::string(CountCp(t.substr(0, c)), '*'), size, false) : Measure(t.substr(a, c - a), size, false);
        };
        // The code point boundary of a line nearest to x (relative to the text's left edge)
        auto nearestIn = [&](const std::string& t, size_t from, size_t to, float x) {
            if (const BidiLine m = mapOf(t, from, to); m.Active) return from + m.Nearest(x - indent(m));
            size_t best = from;
            float bestD = FLT_MAX;
            for (size_t i = from;; i = NextCp(t, i)) {
                const float d = std::abs((o.Password ? Measure(std::string(CountCp(t.substr(0, i)), '*'), size, false)
                                                     : Measure(t.substr(from, i - from), size, false)) - x);
                if (d < bestD) { bestD = d; best = i; }
                if (i >= to) break;
            }
            return best;
        };
        float& scrollY = m_InputScrollY[id];
        auto caretAt = [&](float px, float py) {  // the boundary nearest to the pointer
            const std::string& t = focused ? s : text;
            if (!multi) return nearestIn(t, 0, t.size(), px - inner.X + m_ScrollX);
            const auto lines = layoutLines(t);
            const int li = std::clamp((int)std::floor((py - inner.Y + scrollY) / lineH), 0, (int)lines.size() - 1);
            return nearestIn(t, lines[(size_t)li].first, lines[(size_t)li].second, px - inner.X);
        };
        auto wordAround = [&](const std::string& t, size_t c, size_t& lo, size_t& hi) {
            auto isWord = [&](size_t i) {
                const uint32_t cp = DecodeCp(t, i);
                return cp == '_' || cp >= 128 || (cp < 128 && std::isalnum((int)cp));
            };
            lo = hi = std::min(c, t.size());
            if ((hi < t.size() && isWord(hi)) || (lo > 0 && isWord(PrevCp(t, lo)))) {
                while (lo > 0 && isWord(PrevCp(t, lo))) lo = PrevCp(t, lo);
                while (hi < t.size() && isWord(hi)) hi = NextCp(t, hi);
            }
            else if (hi < t.size()) hi = NextCp(t, hi);   // a space or a sign: just that one
        };
        // the pointer over the field's own content: a mirrored panel moves the field without reflecting it
        const float ipx = m_MirrorNow ? 2.0f * r.X + r.W - m_PX : m_PX;
        const Rect physical{ m_MirrorNow ? m_MirrorAxis - r.X - r.W : r.X, r.Y, r.W, r.H };   // where it is on screen
        if (hovered && m_Pressed) {
            const bool again = focused && m_LastClickId == id && m_Time - m_LastClickTime < 0.4f
                && std::abs(m_PX - m_LastClickX) < 5.0f && std::abs(m_PY - m_LastClickY) < 5.0f;
            if (!focused) { TakeFocus(id, text, false); focused = true; if (o.Keyboard == 1) OpenOsk(id, false); }
            m_PressOnFocus = true;
            m_ActiveId = id;
            m_Caret = m_Anchor = caretAt(ipx, m_PY);
            m_CaretPx = -1.0f;
            m_Blink = 0.0f;
            m_WordDrag = false;
            if (again && !o.Password) {          // double-click: the word under the pointer
                wordAround(s, m_Caret, m_Anchor, m_Caret);
                m_WordDrag = true;
                m_LastClickTime = -10.0f;         // a third click starts over
            }
            else { m_LastClickId = id; m_LastClickTime = m_Time; m_LastClickX = m_PX; m_LastClickY = m_PY; }
        }
        else if (focused && m_ActiveId == id && m_Down && !m_WordDrag) {   // dragging selects
            m_Caret = caretAt(ipx, m_PY);
        }

        // The on-screen keyboard: where it goes (under the field, else above it), presses by pointer and by pad
        std::vector<TextEvent> events = focused ? m_TextEvents : std::vector<TextEvent>();
        if (focused && m_OskId == id) {
            float y = r.Y + r.H + 8.0f;
            if (y + kOskH > kUnitH - 4.0f) y = std::max(4.0f, r.Y - kOskH - 8.0f);
            const float x = std::clamp(physical.X + r.W * 0.5f - kOskW * 0.5f, 4.0f, std::max(4.0f, m_VW - kOskW - 4.0f));
            m_OskPanel = Rect{ x, y, kOskW, kOskH };   // (drawn by EndFrame, on screen: never mirrored)
            if (m_Pressed && m_Inside && m_OskPanel.Contains(m_RawPX, m_PY)) {
                m_PressOnFocus = true;            // a press on the keyboard keeps the field typing
                m_OskNav = false;
                for (int i = 0; i < (int)std::size(kOskKeys); i++)
                    if (OskKeyRect(i).Contains(m_RawPX, m_PY)) { OskPress(i, multi, events); break; }
            }
            if (m_OskConfirm) { m_OskNav = true; OskPress(OskKeyAt(m_OskRow, m_OskCol), multi, events); }
            m_OskConfirm = false;
        }

        bool wasFocused = focused;
        if (focused) {
            m_FocusSeen = true;
            const size_t maxLen = o.MaxLength > 0 ? (size_t)o.MaxLength : (size_t)-1;
            auto selLo = [&]() { return std::min(m_Caret, m_Anchor); };
            auto selHi = [&]() { return std::max(m_Caret, m_Anchor); };
            auto deleteSel = [&]() {
                if (m_Caret == m_Anchor) return false;
                s.erase(selLo(), selHi() - selLo());
                m_Caret = m_Anchor = selLo();
                return true;
            };
            auto insert = [&](const std::string& in) {   // filtered, newlines only in multi-line fields, up to MaxLength
                deleteSel();
                std::string add;
                size_t count = CountCp(s);
                for (size_t i = 0; i < in.size() && count < maxLen; i = NextCp(in, i)) {
                    const uint32_t cp = DecodeCp(in, i);
                    if (cp == '\r') continue;
                    if (cp == '\n') { if (!multi) continue; add += '\n'; count++; continue; }
                    if (!FilterAllows(o.Filter, cp)) continue;
                    add += cp == '\t' ? std::string(" ") : in.substr(i, NextCp(in, i) - i);
                    count++;
                }
                s.insert(m_Caret, add);
                m_Caret = m_Anchor = m_Caret + add.size();
            };
            auto moveTo = [&](size_t to, bool extend) { m_Caret = to; if (!extend) m_Anchor = to; m_CaretPx = -1.0f; };
            // Up / Down in a multi-line field: the same x (kept across moves) on the line above / below
            auto moveLine = [&](int dir, bool extend) {
                const auto lines = layoutLines(s);
                const size_t li = lineOf(lines, m_Caret);
                if (m_CaretPx < 0.0f) m_CaretPx = xAt(s, lines[li].first, lines[li].second, m_Caret);
                const float keep = m_CaretPx;
                if (dir < 0 && li == 0) moveTo(0, extend);
                else if (dir > 0 && li + 1 >= lines.size()) moveTo(s.size(), extend);
                else {
                    const auto& to = lines[li + dir];
                    moveTo(nearestIn(s, to.first, to.second, keep), extend);
                }
                m_CaretPx = keep;
            };

            for (const TextEvent& e : events) {
                if (m_FocusId != id) break;           // Enter / Escape / Tab let go: the rest isn't ours
                if (!m_Preedit.empty() && e.Char == 0) continue;   // keys the IME is using for its composition
                m_Blink = 0.0f;
                if (e.Char != 0) {
                    if (!(e.Mods & (Mod::Control | Mod::Super))) { insert(EncodeCp(e.Char)); m_CaretPx = -1.0f; }
                    continue;
                }
                const bool shift = (e.Mods & Mod::Shift) != 0, ctrl = (e.Mods & Mod::Control) != 0;
                int key = e.Key;                      // in right-to-left text Left goes on (forwards) and Right back
                if ((key == K::Left || key == K::Right) && !o.Password && paraRtl(s, m_Caret)) key = key == K::Left ? K::Right : K::Left;
                switch (key) {
                case K::Backspace:
                    if (!deleteSel() && m_Caret > 0) {
                        const size_t from = ctrl ? WordLeft(s, m_Caret) : PrevCp(s, m_Caret);
                        s.erase(from, m_Caret - from);
                        m_Caret = m_Anchor = from;
                    }
                    m_CaretPx = -1.0f;
                    break;
                case K::Delete:
                    if (!deleteSel() && m_Caret < s.size()) {
                        const size_t to = ctrl ? WordRight(s, m_Caret) : NextCp(s, m_Caret);
                        s.erase(m_Caret, to - m_Caret);
                    }
                    m_CaretPx = -1.0f;
                    break;
                case K::Left:
                    if (!shift && m_Caret != m_Anchor && !ctrl) moveTo(selLo(), false);
                    else moveTo(ctrl ? WordLeft(s, m_Caret) : PrevCp(s, m_Caret), shift);
                    break;
                case K::Right:
                    if (!shift && m_Caret != m_Anchor && !ctrl) moveTo(selHi(), false);
                    else moveTo(ctrl ? WordRight(s, m_Caret) : NextCp(s, m_Caret), shift);
                    break;
                case K::Up:   if (multi) moveLine(-1, shift); break;
                case K::Down: if (multi) moveLine(1, shift); break;
                case K::Home:
                    if (multi && !ctrl) { const auto lines = layoutLines(s); moveTo(lines[lineOf(lines, m_Caret)].first, shift); }
                    else moveTo(0, shift);
                    break;
                case K::End:
                    if (multi && !ctrl) { const auto lines = layoutLines(s); moveTo(lines[lineOf(lines, m_Caret)].second, shift); }
                    else moveTo(s.size(), shift);
                    break;
                case K::A: if (ctrl) { m_Anchor = 0; m_Caret = s.size(); } break;
                case K::C:
                case K::X:
                    if (ctrl && m_Caret != m_Anchor && !o.Password && ImGui::GetCurrentContext()) {
                        ImGui::SetClipboardText(s.substr(selLo(), selHi() - selLo()).c_str());
                        if (e.Key == K::X) deleteSel();
                    }
                    break;
                case K::V:
                    if (ctrl && ImGui::GetCurrentContext())
                        if (const char* clip = ImGui::GetClipboardText()) insert(clip);
                    break;
                case K::Enter:
                case K::KeypadEnter:
                    if (byNav) break;
                    if (multi && !ctrl) { insert("\n"); m_CaretPx = -1.0f; break; }   // Ctrl+Enter submits a multi-line field
                    res.Submitted = true;
                    if (!o.KeepFocus) m_FocusId.clear();
                    break;
                case K::Escape:
                    res.Cancelled = true;
                    s = m_EditOriginal;
                    m_FocusId.clear();
                    break;
                case K::Tab:
                    m_TabMove = shift ? -1 : 1;           // EndFrame moves the focus (the field order is known then)
                    break;
                default: break;
                }
            }
            focused = m_FocusId == id;
        }
        res.Text = wasFocused ? s : text;
        res.Changed = res.Text != text;
        res.Focused = focused;
        if (focused) m_EditReturned = res.Text;

        // Drawing: box, then (clipped to the inside) the selection, the text or hint, the caret
        const size_t firstItem = m_Out ? m_Out->size() : 0;   // (a mirrored panel moves all of it as one)
        const float alpha = o.Disabled ? 0.5f : 0.95f;
        ScriptUIItem& f = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, r.W, r.H);
        f.Color = hovered && !focused ? glm::mix(Theme.SlotColor, glm::vec3(1.0f), 0.05f) : Theme.SlotColor;
        f.Alpha = alpha;
        f.Rounding = std::min(6.0f, Theme.Rounding);
        ScriptUIItem& b = Emit(ScriptUIItem::Type::Border, r.X, r.Y, r.W, r.H);
        b.Rounding = f.Rounding;
        if (focused)      { b.Color = Theme.AccentColor; b.Alpha = 1.0f; b.Thickness = 2.0f; }
        else if (hovered) { b.Color = glm::vec3(1.0f);   b.Alpha = 0.4f; b.Thickness = 1.5f; }
        else              { b.Color = Theme.BorderColor; b.Alpha = (Theme.BorderAlpha + 0.08f) * alpha; }

        // What is shown: the text, with an IME composition at the caret (underlined; the caret at its cursor)
        std::string shown = focused ? s : res.Text;
        size_t dCaret = 0, dAnchor = 0, preA = 0, preZ = 0;
        if (focused) {
            m_Caret = std::min(m_Caret, s.size());
            m_Anchor = std::min(m_Anchor, s.size());
            dCaret = m_Caret;
            dAnchor = m_Anchor;
            if (!m_Preedit.empty() && !o.Password) {
                shown.insert(m_Caret, m_Preedit);
                preA = m_Caret;
                preZ = m_Caret + m_Preedit.size();
                size_t c = preA;
                for (int k = 0; k < m_PreeditCursor && c < preZ; k++) c = NextCp(shown, c);
                dCaret = dAnchor = c;
            }
        }
        const Rect clip = Clip();
        const float x0 = std::max(clip.X, inner.X), y0 = std::max(clip.Y, inner.Y);
        const float x1 = std::min(clip.X + clip.W, inner.X + inner.W), y1 = std::min(clip.Y + clip.H, inner.Y + inner.H);
        const Rect in{ x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0) };
        const bool blink = focused && std::fmod(m_Blink, 1.06f) < 0.53f;
        const size_t lo = focused ? std::min(dCaret, dAnchor) : 0, hi = focused ? std::max(dCaret, dAnchor) : 0;
        // The spans (x from, x to; from the text's left edge) of the bytes [from, to) of the line [a, z): one, or
        // several where right-to-left and left-to-right runs meet
        std::vector<std::pair<float, float>> spans;
        auto spansOf = [&](size_t a, size_t z, size_t from, size_t to) {
            spans.clear();
            from = std::max(from, a);
            to = std::min(to, z);
            if (from >= to) return;
            const BidiLine m = mapOf(shown, a, z);
            if (!m.Active) { spans.push_back({ xAt(shown, a, z, from), xAt(shown, a, z, to) }); return; }
            const float off = indent(m);
            for (size_t k = 0; k + 1 < m.Bytes.size(); k++) {
                const size_t at = a + m.Bytes[k];
                if (at < from || at >= to) continue;
                const float s0 = off + std::min(m.Lead[k], m.Trail[k]), s1 = off + std::max(m.Lead[k], m.Trail[k]);
                bool merged = false;
                for (auto& sp : spans) {
                    if (std::abs(sp.second - s0) < 0.5f) { sp.second = s1; merged = true; break; }
                    if (std::abs(sp.first - s1) < 0.5f) { sp.first = s0; merged = true; break; }
                }
                if (!merged) spans.push_back({ s0, s1 });
            }
        };
        // a hint in a right-to-left language lines up on the right
        auto drawHint = [&](float y) {
            const std::string hint = TextShaping::HasRtl(o.Hint) ? TextShaping::Visual(o.Hint) : o.Hint;
            const TextShaping::Direction d = TextShaping::FirstStrong(o.Hint);
            const bool right = d == TextShaping::Direction::RightToLeft || (d == TextShaping::Direction::Neutral && m_MirrorNow);
            const float hw = Measure(hint, size, false);
            EmitText(hint, right ? inner.X + std::max(0.0f, inner.W - 2.0f - hw) : inner.X, y, size, Theme.MutedColor, 0.8f, false, false);
        };
        float caretPx = inner.X, caretPy = inner.Y;   // where the caret is (the IME's candidates go there)

        if (multi) {
            const auto lines = layoutLines(shown);
            const float contentH = lines.size() * lineH;
            const size_t caretLine = focused ? lineOf(lines, dCaret) : 0;
            if (hovered && m_Wheel != 0.0f && contentH > inner.H) { scrollY -= m_Wheel * lineH * 3.0f; m_Wheel = 0.0f; }
            if (focused && (!events.empty() || m_Pressed || m_Down)) {   // keep the caret's line in view after typing / clicks
                const float top = caretLine * lineH;
                if (top - scrollY > inner.H - lineH) scrollY = top - inner.H + lineH;
                if (top - scrollY < 0.0f) scrollY = top;
            }
            scrollY = std::clamp(scrollY, 0.0f, std::max(0.0f, contentH - inner.H));
            Emit(ScriptUIItem::Type::ClipPush, in.X, in.Y, in.W, in.H);
            m_Clips.push_back(in);
            for (size_t i = 0; i < lines.size(); i++) {
                const float ly = inner.Y + i * lineH - scrollY;
                if (ly + lineH < in.Y || ly > in.Y + in.H) continue;
                const auto [a, z] = lines[i];
                if (lo < hi && hi > a && lo <= z) {   // the selected part of this line (a newline inside it shows as a sliver)
                    spansOf(a, z, lo, hi);
                    if (hi > z && z < shown.size() && shown[z] == '\n') {
                        const float e = xAt(shown, a, z, z);
                        spans.push_back({ e, e + size * 0.3f });
                    }
                    for (const auto& [s0, s1] : spans) {
                        ScriptUIItem& sel = Emit(ScriptUIItem::Type::Rect, inner.X + s0, ly, std::max(0.0f, s1 - s0), lineH);
                        sel.Color = Theme.AccentColor;
                        sel.Alpha = 0.55f;
                    }
                }
                if (preA < preZ) {                    // the IME composition: underlined
                    spansOf(a, z, preA, preZ);
                    for (const auto& [s0, s1] : spans) {
                        ScriptUIItem& u = Emit(ScriptUIItem::Type::Rect, inner.X + s0, ly + lineH - 3.0f, std::max(1.0f, s1 - s0), 1.5f);
                        u.Color = Theme.TextColor;
                    }
                }
                if (z > a) {
                    const BidiLine m = mapOf(shown, a, z);
                    EmitText(m.Active ? m.Visual : shown.substr(a, z - a), inner.X + indent(m), ly + (lineH - size) * 0.5f, size,
                        Theme.TextColor, o.Disabled ? 0.6f : 1.0f, false, false);
                }
            }
            if (shown.empty() && !o.Hint.empty()) drawHint(inner.Y + (lineH - size) * 0.5f);
            if (focused) {
                const auto& L = lines[caretLine];
                caretPx = inner.X + xAt(shown, L.first, L.second, dCaret);
                caretPy = inner.Y + caretLine * lineH - scrollY;
                if (blink) {
                    ScriptUIItem& caret = Emit(ScriptUIItem::Type::Rect, caretPx, caretPy, 1.5f, lineH);
                    caret.Color = Theme.TextColor;
                }
            }
            // a scroll bar when the text is taller than the box
            if (contentH > inner.H + 0.5f) {
                const float barH = std::max(16.0f, r.H * inner.H / contentH);
                const float barY = r.Y + (r.H - barH) * (scrollY / std::max(1.0f, contentH - inner.H));
                ScriptUIItem& bar = Emit(ScriptUIItem::Type::Rect, r.X + r.W - 5.0f, barY, 3.0f, barH);
                bar.Color = Theme.MutedColor;
                bar.Alpha = 0.6f;
                bar.Rounding = 1.5f;
            }
            Emit(ScriptUIItem::Type::ClipPop, 0, 0, 0, 0);
            m_Clips.pop_back();
        }
        else {
            const BidiLine m = mapOf(shown, 0, shown.size());
            const std::string full = o.Password ? std::string(CountCp(shown), '*') : m.Active ? m.Visual : shown;
            const float fullW = m.Active ? m.Width : Measure(full, size, false);
            float scroll = 0.0f;
            float caretX = 0.0f;
            if (focused) {                            // keep the caret in view
                caretX = xAt(shown, 0, shown.size(), dCaret);
                if (caretX - m_ScrollX > inner.W - 2.0f) m_ScrollX = caretX - inner.W + 2.0f;
                if (caretX - m_ScrollX < 0.0f) m_ScrollX = caretX;
                m_ScrollX = std::clamp(m_ScrollX, 0.0f, std::max(0.0f, fullW - inner.W + 2.0f));
                scroll = m_ScrollX;
            }
            Emit(ScriptUIItem::Type::ClipPush, in.X, in.Y, in.W, in.H);
            m_Clips.push_back(in);
            const float textY = r.Y + (h - size) * 0.5f;
            if (focused && lo < hi) {
                spansOf(0, shown.size(), lo, hi);
                for (const auto& [s0, s1] : spans) {
                    ScriptUIItem& sel = Emit(ScriptUIItem::Type::Rect, inner.X - scroll + s0, r.Y + (h - lineH) * 0.5f, s1 - s0, lineH);
                    sel.Color = Theme.AccentColor;
                    sel.Alpha = 0.55f;
                }
            }
            if (preA < preZ) {                        // the IME composition: underlined
                spansOf(0, shown.size(), preA, preZ);
                for (const auto& [s0, s1] : spans) {
                    ScriptUIItem& u = Emit(ScriptUIItem::Type::Rect, inner.X - scroll + s0, r.Y + (h + lineH) * 0.5f - 3.0f, std::max(1.0f, s1 - s0), 1.5f);
                    u.Color = Theme.TextColor;
                }
            }
            if (!full.empty())
                EmitText(full, inner.X - scroll + indent(m), textY, size, Theme.TextColor, o.Disabled ? 0.6f : 1.0f, false, false);
            else if (!o.Hint.empty())
                drawHint(textY);
            caretPx = inner.X - scroll + caretX;
            caretPy = r.Y + (h - lineH) * 0.5f;
            if (blink) {
                ScriptUIItem& caret = Emit(ScriptUIItem::Type::Rect, caretPx, caretPy, 1.5f, lineH);
                caret.Color = Theme.TextColor;
            }
            Emit(ScriptUIItem::Type::ClipPop, 0, 0, 0, 0);
            m_Clips.pop_back();
        }
        if (m_MirrorNow && m_Out) m_Rigid.push_back(Rigid{ firstItem, m_Out->size(), r.X, r.W });
        if (focused) {                                // the IME: its candidates by the caret, on screen
            m_ImeWanted = true;
            m_ImeX = caretPx + (physical.X - r.X);
            m_ImeY = caretPy;
            m_ImeH = lineH;
        }
        if (nav && !focused) NavRing(r);

        m_Last = r;
        m_LastId = id;
        if (!o.Tooltip.empty()) Tooltip(o.Tooltip);
        return res;
    }

    // ------------------------------------------------------------------ slider
    UISliderResult UIContext::Slider(const std::string& sliderId, float value, const UISliderOptions& o) {
        const float w = o.W > 0.0f ? o.W : Avail();
        const float h = o.H > 0.0f ? o.H : 24.0f;
        const Rect r = Place(w, h);
        const std::string id = MakeId(sliderId);
        const bool nav = !o.Disabled && NavItemHere(id, r, NavKind::Slider, o.DefaultFocus);
        const bool hovered = !o.Disabled && !m_Dragging && Hover(r);
        if (hovered) SetHot(id);

        const float lo = std::min(o.Min, o.Max), hi = std::max(o.Max, o.Min + 1e-6f);
        const float knobW = std::min(12.0f, r.W * 0.2f);
        float v = std::clamp(value, lo, hi);
        if (hovered && m_Pressed) m_ActiveId = id;
        if (!o.Disabled && m_ActiveId == id && m_Down)
            v = lo + std::clamp((m_PX - r.X - knobW * 0.5f) / std::max(1.0f, r.W - knobW), 0.0f, 1.0f) * (hi - lo);
        if (nav && m_NavAdjust != 0) v = std::clamp(v + (o.Step > 0.0f ? o.Step : (hi - lo) / 20.0f) * (float)m_NavAdjust, lo, hi);
        if (o.Step > 0.0f) v = std::clamp(lo + std::round((v - lo) / o.Step) * o.Step, lo, hi);
        UISliderResult res;
        res.Value = v;
        res.Changed = v != value;

        const float t = (v - lo) / (hi - lo);
        const float alpha = o.Disabled ? 0.5f : 0.95f;
        const float round = std::min(h * 0.5f, Theme.Rounding);
        const bool lit = hovered || nav || m_ActiveId == id;
        ScriptUIItem& bg = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, r.W, r.H);
        bg.Color = Theme.SlotColor;
        bg.Alpha = alpha;
        bg.Rounding = round;
        const glm::vec3 fillColor = o.HasColor ? o.Color : Theme.AccentColor;
        const float fillW = knobW * 0.5f + (r.W - knobW) * t;
        if (fillW > 0.5f) {
            ScriptUIItem& fill = Emit(ScriptUIItem::Type::Rect, r.X, r.Y, fillW, r.H);
            fill.Color = lit ? glm::mix(fillColor, glm::vec3(1.0f), 0.15f) : fillColor;
            fill.Alpha = alpha;
            fill.Rounding = round;
        }
        ScriptUIItem& b = Emit(ScriptUIItem::Type::Border, r.X, r.Y, r.W, r.H);
        b.Color = lit ? glm::vec3(1.0f) : Theme.BorderColor;
        b.Alpha = lit ? 0.45f : (Theme.BorderAlpha + 0.08f) * alpha;
        b.Rounding = round;
        ScriptUIItem& knob = Emit(ScriptUIItem::Type::Rect, r.X + (r.W - knobW) * t, r.Y - 2.0f, knobW, r.H + 4.0f);
        knob.Color = o.Disabled ? Theme.MutedColor : glm::vec3(0.95f);
        knob.Alpha = alpha;
        knob.Rounding = std::min(4.0f, knobW * 0.5f);
        if (!o.Text.empty()) {
            UITextOptions to;
            to.Size = std::max(10.0f, std::min(h * 0.72f, Theme.TextSize));
            to.Bold = true;
            to.Shadow = true;
            to.Align = 1;
            to.HasColor = true;
            to.Color = o.Disabled ? Theme.MutedColor : glm::vec3(1.0f);
            LayoutText(o.Text, r.X, r.Y + (h - to.Size * kLineSpacing) * 0.5f, r.W, to, true);
        }
        if (nav) NavRing(r);
        m_Last = r;
        m_LastId = id;
        if (!o.Tooltip.empty()) Tooltip(o.Tooltip);
        return res;
    }

    // ------------------------------------------------------------------ navigation
    UINavInput UINavFromDevices(bool withBack) {
        UINavInput n;
        n.Up = Input::IsKeyDown(K::Up);
        n.Down = Input::IsKeyDown(K::Down);
        n.Left = Input::IsKeyDown(K::Left);
        n.Right = Input::IsKeyDown(K::Right);
        n.Confirm = Input::IsKeyDown(K::Enter) || Input::IsKeyDown(K::KeypadEnter);
        n.Back = withBack && Input::IsKeyDown(K::Escape);
        const GamepadState& p = Input::Gamepad();
        if (p.Connected) {
            n.Up = n.Up || p.Buttons[Pad::DPadUp] || p.Axes[Pad::LeftY] > 0.5f;
            n.Down = n.Down || p.Buttons[Pad::DPadDown] || p.Axes[Pad::LeftY] < -0.5f;
            n.Left = n.Left || p.Buttons[Pad::DPadLeft] || p.Axes[Pad::LeftX] < -0.5f;
            n.Right = n.Right || p.Buttons[Pad::DPadRight] || p.Axes[Pad::LeftX] > 0.5f;
            n.Confirm = n.Confirm || p.Buttons[Pad::A];
            n.Back = n.Back || (withBack && p.Buttons[Pad::B]);
            n.Secondary = p.Buttons[Pad::X];
        }
        return n;
    }

    bool UIContext::NavItemHere(const std::string& id, const Rect& r, NavKind kind, bool isDefault, bool disabled) {
        if (m_Inert) return false;               // a closing panel's widgets can't be focused
        NavItem it;
        it.Id = id;
        it.R = r;
        it.Kind = kind;
        it.Default = isDefault;
        it.Disabled = disabled;
        it.OutIndex = m_Out ? m_Out->size() : 0;
        const std::string& panel = CurrentPanel();
        for (int i = (int)m_Panels.size() - 1; i >= 0; i--) if (m_Panels[(size_t)i].first == panel) { it.Panel = i; break; }
        for (auto b = m_Stack.rbegin(); b != m_Stack.rend(); ++b)
            if (b->K == Box::Kind::Scroll) { it.ScrollId = b->ScrollId; it.ContentY = r.Y - b->StartY; break; }
        m_NavItems.push_back(std::move(it));
        if (m_NavId != id) return false;
        m_NavRect = r;
        if (!m_NavVisible) return false;
        m_HotId = id;                            // its tooltip shows (by the widget)
        m_HotFromNav = true;
        return true;
    }

    void UIContext::NavRing(const Rect& r) {
        const float g = 3.0f;
        ScriptUIItem& ring = Emit(ScriptUIItem::Type::Border, r.X - g, r.Y - g, r.W + 2 * g, r.H + 2 * g);
        ring.Color = glm::mix(Theme.AccentColor, glm::vec3(1.0f), 0.45f);
        ring.Alpha = 1.0f;
        ring.Thickness = 2.5f;
        ring.Rounding = Theme.Rounding + g;
    }

    const UIContext::NavItem* UIContext::PrevNavItem(const std::string& id) const {
        if (id.empty()) return nullptr;
        for (const NavItem& n : m_PrevNavItems) if (n.Id == id) return &n;
        return nullptr;
    }

    std::string UIContext::NavDefaultId() const {
        // The panel that just appeared, else the topmost one (drawn last) with something enabled to focus
        int panel = -1;
        if (!m_NavPreferPanel.empty())
            for (const NavItem& n : m_PrevNavItems)
                if (!n.Disabled && n.Panel >= 0 && (size_t)n.Panel < m_PrevPanels.size() && m_PrevPanels[(size_t)n.Panel].first == m_NavPreferPanel)
                    panel = n.Panel;
        if (panel < 0) for (const NavItem& n : m_PrevNavItems) if (!n.Disabled) panel = std::max(panel, n.Panel);
        const NavItem* first = nullptr;
        for (const NavItem& n : m_PrevNavItems) {
            if (n.Panel != panel || n.Disabled) continue;
            if (n.Default) return n.Id;
            if (!first) first = &n;
        }
        return first ? first->Id : std::string();
    }

    // The nearest widget in a direction: its centre must lie past the current one's edge that way; distance along the
    // direction counts once, sideways distance (the gap between the two spans) three times plus a penalty, the
    // offset between centres half, and the gap may not be
    // more than the distance along (a cone of about 45 degrees). Its own panel first.
    std::string UIContext::NavMove(int dx, int dy) const {
        const NavItem* cur = PrevNavItem(m_NavId);
        if (!cur) return std::string();
        const float cx = cur->R.X + cur->R.W * 0.5f, cy = cur->R.Y + cur->R.H * 0.5f;
        const NavItem* best[2] = { nullptr, nullptr };     // same panel, any panel
        float bestScore[2] = { FLT_MAX, FLT_MAX };
        for (const NavItem& n : m_PrevNavItems) {
            if (&n == cur) continue;
            const float nx = n.R.X + n.R.W * 0.5f, ny = n.R.Y + n.R.H * 0.5f;
            float along, gap, off, beyond;
            if (dy != 0) {
                along = (ny - cy) * (float)dy;
                beyond = (dy > 0 ? ny - (cur->R.Y + cur->R.H) : cur->R.Y - ny);   // its centre past my edge
                gap = std::max(0.0f, std::max(n.R.X - (cur->R.X + cur->R.W), cur->R.X - (n.R.X + n.R.W)));
                off = std::abs(nx - cx);
            }
            else {
                along = (nx - cx) * (float)dx;
                beyond = (dx > 0 ? nx - (cur->R.X + cur->R.W) : cur->R.X - nx);
                gap = std::max(0.0f, std::max(n.R.Y - (cur->R.Y + cur->R.H), cur->R.Y - (n.R.Y + n.R.H)));
                off = std::abs(ny - cy);
            }
            if (beyond < 0.0f || along < 1.0f || gap > along) continue;   // that way, within about 45 degrees
            // Widgets level with it (spans overlapping) are strongly preferred to ones off to a side
            const float score = along + gap * 3.0f + off * 0.5f + (gap > 0.0f ? 100.0f : 0.0f);
            for (int k = 0; k < 2; k++) {
                if (k == 0 && n.Panel != cur->Panel) continue;
                if (score < bestScore[k]) { bestScore[k] = score; best[k] = &n; }
            }
        }
        const NavItem* to = best[0] ? best[0] : best[1];
        return to ? to->Id : std::string();
    }

    bool UIContext::ConsumeBack() {
        m_BackAsked = true;
        if (!m_BackPressed || m_BackUsed) return false;
        m_BackUsed = true;
        return true;
    }

    void UIContext::NavBegin() {
        const UINavInput& n = m_NavIn;
        m_NavActivate.clear();
        m_NavSecondary.clear();
        m_NavAdjust = 0;
        m_BackUsed = false;
        m_BackPanel.clear();
        m_NavSeen = false;
        m_NavRect = Rect{};
        const std::vector<std::string> closable = std::move(m_ClosablePanels);   // last frame's
        m_ClosablePanels.clear();
        m_WantsBack = !closable.empty() || m_BackAsked;
        m_BackAsked = false;

        // Directions: a press, then repeats while held (0.4 s, then every 0.11 s)
        const bool held[4] = { n.Up, n.Down, n.Left, n.Right };
        const bool was[4] = { m_NavPrev.Up, m_NavPrev.Down, m_NavPrev.Left, m_NavPrev.Right };
        bool press[4] = {};
        for (int i = 0; i < 4; i++) {
            if (held[i] && !was[i]) { press[i] = true; m_NavRepeat[i] = 0.4f; }
            else if (held[i]) {
                m_NavRepeat[i] -= m_Dt;
                if (m_NavRepeat[i] <= 0.0f) { press[i] = true; m_NavRepeat[i] = 0.11f; }
            }
        }
        bool confirm = n.Confirm && !m_NavPrev.Confirm;
        bool back = n.Back && !m_NavPrev.Back;
        bool secondary = n.Secondary && !m_NavPrev.Secondary;
        int tab = 0;
        if (m_FocusId.empty())
            for (const TextEvent& e : m_TextEvents) if (e.Char == 0 && e.Key == K::Tab) tab = (e.Mods & Mod::Shift) ? -1 : 1;
        if (n.Gamepad && !m_NavPrev.Gamepad) m_NavVisible = true;    // switched to the pad: show where the focus is
        m_NavPrev = n;

        // The pointer moved or pressed: the mouse is in charge again (the ring hides; the focus follows hover)
        m_PtrMoved = m_Inside && m_PrevPX > -1e5f && (std::abs(m_PX - m_PrevPX) > 2.0f || std::abs(m_PY - m_PrevPY) > 2.0f);
        if (m_Inside) { m_PrevPX = m_PX; m_PrevPY = m_PY; }
        if (m_PtrMoved || m_Pressed || m_RightPressed) m_NavVisible = false;

        // Typing in a field: the keyboard's keys are the field's (and masked from the actions), so these come
        // from the pad: Back cancels the typing, Confirm submits it, a direction leaves the field and moves
        if (!m_FocusId.empty() && m_OskId == m_FocusId) {
            // ...or, with the on-screen keyboard open, the pad works it: directions move its cursor, Confirm presses
            // the key, Secondary is Backspace, Back cancels
            if (back) m_TextEvents.push_back(TextEvent{ 0, K::Escape, 0 });
            if (secondary) m_TextEvents.push_back(TextEvent{ 0, K::Backspace, 0 });
            if (confirm) m_OskConfirm = true;
            const int dx = (press[3] ? 1 : 0) - (press[2] ? 1 : 0), dy = (press[1] ? 1 : 0) - (press[0] ? 1 : 0);
            if (dx != 0 || dy != 0) { OskMove(dx, dy); m_OskNav = true; }
            back = confirm = secondary = false;
            press[0] = press[1] = press[2] = press[3] = false;
        }
        else if (!m_FocusId.empty()) {
            if (back) { m_TextEvents.push_back(TextEvent{ 0, K::Escape, 0 }); back = false; }
            if (confirm) { m_TextEvents.push_back(TextEvent{ 0, K::Enter, 0 }); confirm = false; }
            if (press[0] || press[1] || press[2] || press[3]) m_FocusId.clear();
            secondary = false;
        }
        m_BackPressed = back;

        const bool any = press[0] || press[1] || press[2] || press[3] || confirm || secondary || tab != 0;
        if (any) {
            const NavItem* cur = PrevNavItem(m_NavId);
            if (!m_NavVisible || !cur) {
                // The first press only shows the focus (on what it was, or the default)
                m_NavVisible = true;
                if (!cur) { m_NavId = NavDefaultId(); m_NavScrollTo = m_NavId; }
            }
            else {
                int dx = (press[3] ? 1 : 0) - (press[2] ? 1 : 0), dy = (press[1] ? 1 : 0) - (press[0] ? 1 : 0);
                if (cur->Kind == NavKind::Slider && dx != 0) { m_NavAdjust = cur->Mirrored ? -dx : dx; dx = 0; }   // (mirrored: its low end is right)
                if (dx != 0 && dy != 0) dx = 0;  // one axis at a time
                if (dx != 0 || dy != 0) {
                    const std::string to = NavMove(dx, dy);
                    if (!to.empty()) { m_NavId = to; m_NavScrollTo = to; }
                }
                if (tab != 0 && !m_PrevNavItems.empty()) {
                    const int count = (int)m_PrevNavItems.size();
                    int i = (int)(cur - m_PrevNavItems.data());
                    for (int k = 0; k < count; k++) {    // skip disabled ones
                        i = ((i + tab) % count + count) % count;
                        if (!m_PrevNavItems[(size_t)i].Disabled) break;
                    }
                    m_NavId = m_PrevNavItems[(size_t)i].Id;
                    m_NavScrollTo = m_NavId;
                }
                if (confirm) m_NavActivate = m_NavId;
                if (secondary) m_NavSecondary = m_NavId;
            }
        }
        if (m_NavPickDefault) {
            m_NavPickDefault = false;
            const std::string d = NavDefaultId();
            if (!d.empty()) { m_NavId = d; m_NavScrollTo = d; }
        }
        m_NavPreferPanel.clear();

        // Back: puts a carried icon back; else closes the focused widget's panel if it can close, else the
        // topmost panel that can; else ui.back() gets it
        if (back) {
            if (m_NavCarry) {
                m_Dragging = m_NavCarry = false;
                m_DragEnded = true;
                m_DragId.clear();
                m_DragIcon.clear();
                m_BackUsed = true;
            }
            else {
                auto canClose = [&](const std::string& p) { return std::find(closable.begin(), closable.end(), p) != closable.end(); };
                const NavItem* cur = PrevNavItem(m_NavId);
                if (cur && cur->Panel >= 0 && (size_t)cur->Panel < m_PrevPanels.size() && canClose(m_PrevPanels[(size_t)cur->Panel].first))
                    m_BackPanel = m_PrevPanels[(size_t)cur->Panel].first;
                else
                    for (auto it = m_PrevPanels.rbegin(); it != m_PrevPanels.rend(); ++it)
                        if (canClose(it->first)) { m_BackPanel = it->first; break; }
            }
        }
    }

    void UIContext::NavEnd() {
        // The pointer moved onto a focusable widget: navigation goes on from there
        if (m_PtrMoved && !m_HotFromNav && !m_HotId.empty())
            for (const NavItem& n : m_NavItems) if (n.Id == m_HotId) { m_NavId = n.Id; break; }
        // A panel that wasn't there last frame and has something to focus takes the focus
        for (const auto& [id, r] : m_Panels) {
            bool before = false;
            for (const auto& p : m_PrevPanels) if (p.first == id) { before = true; break; }
            if (before) continue;
            for (const NavItem& n : m_NavItems)
                if (!n.Disabled && n.Panel >= 0 && (size_t)n.Panel < m_Panels.size() && m_Panels[(size_t)n.Panel].first == id) {
                    m_NavPreferPanel = id;
                    m_NavPickDefault = true;
                    break;
                }
        }
        // The focused widget wasn't drawn: the default takes over (next frame, from this frame's widgets)
        if (!m_NavId.empty()) {
            bool seen = false;
            for (const NavItem& n : m_NavItems) if (n.Id == m_NavId) { seen = true; break; }
            if (!seen) { m_NavId.clear(); m_NavPickDefault = true; }
        }
        if (m_NavCarry && !m_Dragging) m_NavCarry = false;
        m_PrevNavItems = std::move(m_NavItems);
        m_NavItems.clear();
    }

    // ------------------------------------------------------------------ queries
    void UIContext::LastRect(float& x, float& y, float& w, float& h) const {
        // (in a mirrored panel: where it will be drawn; an auto-width panel uses last frame's width)
        x = (m_MirrorNow ? m_MirrorAxis - m_Last.X - m_Last.W : m_Last.X) / m_VW;
        y = m_Last.Y / kUnitH; w = m_Last.W / m_VW; h = m_Last.H / kUnitH;
    }

    bool UIContext::WantsMouse() const {
        if (m_Dragging) return true;
        if (!m_Inside) return false;
        for (const auto* list : { &m_PrevPanels, &m_Panels })
            for (const auto& [id, r] : *list) if (r.Contains(m_PX, m_PY)) return true;
        for (const auto* list : { &m_PrevBlockers, &m_Blockers })
            for (const Rect& r : *list) if (r.Contains(m_PX, m_PY)) return true;
        return false;
    }

    void UIContext::AddBlocker(float x, float y, float w, float h) {
        m_Blockers.push_back(Rect{ x * m_VW, y * kUnitH, w * m_VW, h * kUnitH });
    }

} // namespace Engine
