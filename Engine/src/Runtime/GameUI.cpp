#include "Runtime/GameUI.h"
#include "Core/Mounts.h"
#include "Core/SystemFonts.h"
#include <imgui_internal.h>
#include "Renderer/Texture.h"
#include "Core/Log.h"
#include "Runtime/Localization.h"
#include "Runtime/TextShaping.h"
#include "Runtime/Subtitles.h"
#include "Runtime/Online.h"
#include "Core/Project.h"
#include "RHI/Gfx.h"
#include <glad/glad.h>
#include <cmath>

#include <algorithm>
#include <cfloat>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

namespace Engine {

    // The project's fonts if it names them (project.json "fonts"), else Segoe UI on Windows and, elsewhere (the web
    // build), the open fonts in EngineAssets/Fonts
    namespace {
        void AddRanges(std::vector<ImWchar>& out, const std::set<uint32_t>& cps) {
            uint32_t first = 0, last = 0;
            bool open = false;
            for (uint32_t c : cps) {
                if (c > 0xFFFF) continue;            // ImWchar is 16-bit (no IMGUI_USE_WCHAR32)
                if (open && c == last + 1) { last = c; continue; }
                if (open) { out.push_back((ImWchar)first); out.push_back((ImWchar)last); }
                first = last = c;
                open = true;
            }
            if (open) { out.push_back((ImWchar)first); out.push_back((ImWchar)last); }
            if (!out.empty()) out.push_back(0);
        }
        bool IsHangul(uint32_t c) { return (c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F) || (c >= 0xA960 && c <= 0xA97F) || (c >= 0xAC00 && c <= 0xD7AF); }
        bool IsCjk(uint32_t c) { return (c >= 0x2E80 && c <= 0x9FFF && !IsHangul(c)) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFFEF); }
    }

    WideGlyphs FindWideGlyphs(const std::string& assetDir) {
        WideGlyphs g;
        if (assetDir.empty()) return g;
        std::set<uint32_t> cjk, hangul, rtl;
        namespace fs = std::filesystem;
        std::error_code ec;
        for (const char* folder : { "Localization", "Dialogues", "UI" }) {
            const fs::path dir = fs::u8path(assetDir + folder);
            if (!fs::is_directory(dir, ec)) continue;
            for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (ec || !it->is_regular_file(ec) || it->path().extension() != ".json") continue;
                std::ifstream in(it->path(), std::ios::binary);
                const std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                for (size_t i = 0; i < s.size();) {
                    const unsigned char c = (unsigned char)s[i];
                    if (c < 0xE1 && (c < 0xD6 || c > 0xDB)) { i++; continue; }  // below U+1000 (but Hebrew / Arabic): not wide
                    unsigned int cp = 0;
                    const int n = ImTextCharFromUtf8(&cp, s.c_str() + i, s.c_str() + s.size());
                    i += n > 0 ? n : 1;
                    if ((cp >= 0x0590 && cp <= 0x06FF) || (cp >= 0xFB1D && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF)) { rtl.insert(cp); continue; }
                    if (IsHangul(cp)) hangul.insert(cp);
                    else if (IsCjk(cp)) cjk.insert(cp);
                }
            }
        }
        if (!rtl.empty()) {
            bool hebrew = false, arabic = false;
            for (uint32_t c : rtl) { if (c < 0x0600 || (c >= 0xFB1D && c <= 0xFB4F)) hebrew = true; else arabic = true; }
            std::set<uint32_t> all;
            (void)hebrew;                    // Hebrew is small (112): with any right-to-left text, so names typed at run time show
            for (uint32_t c = 0x0590; c <= 0x05FF; c++) all.insert(c);
            if (arabic) {
                for (uint32_t c = 0x0600; c <= 0x06FF; c++) all.insert(c);
                // every joined form the shaper may draw (strings made at run time: names, counts)
                for (uint32_t c = 0xFE70; c <= 0xFEFC; c++) all.insert(c);
                for (uint32_t c : { 0xFB50u, 0xFB51u, 0xFB56u, 0xFB57u, 0xFB58u, 0xFB59u, 0xFB7Au, 0xFB7Bu, 0xFB7Cu, 0xFB7Du, 0xFB8Au, 0xFB8Bu,
                                    0xFB8Eu, 0xFB8Fu, 0xFB90u, 0xFB91u, 0xFB92u, 0xFB93u, 0xFB94u, 0xFB95u, 0xFB9Eu, 0xFB9Fu, 0xFBA6u, 0xFBA7u,
                                    0xFBA8u, 0xFBA9u, 0xFBAAu, 0xFBABu, 0xFBACu, 0xFBADu, 0xFBAEu, 0xFBAFu, 0xFBFCu, 0xFBFDu, 0xFBFEu, 0xFBFFu })
                    all.insert(c);
            }
            for (uint32_t c : rtl) all.insert(c);
            AddRanges(g.Rtl, all);
            g.Count += all.size();
        }
        if (cjk.empty() && hangul.empty()) return g;
        for (uint32_t c : cjk) if (c >= 0x3040 && c <= 0x30FF) g.Kana = true;
        // small blocks whole, so text made at run time (counts, names) has its punctuation and kana
        for (uint32_t c = 0x3000; c <= 0x303F; c++) cjk.insert(c);
        for (uint32_t c = 0xFF01; c <= 0xFF65; c++) cjk.insert(c);
        if (g.Kana) for (uint32_t c = 0x3041; c <= 0x30FF; c++) cjk.insert(c);
        if (!hangul.empty()) for (uint32_t c = 0x3131; c <= 0x318E; c++) hangul.insert(c);
        g.Count += cjk.size() + hangul.size();
        AddRanges(g.Cjk, cjk);
        AddRanges(g.Hangul, hangul);
        return g;
    }

    int MergeWideGlyphs(const WideGlyphs& glyphs, float size, bool bold, const std::string& cjkFile, const std::string& rtlFile) {
        if (glyphs.Empty()) return 0;
        // ImGui keeps pointers to the ranges and font data until the atlas is built: both live here for good
        static std::deque<std::vector<ImWchar>> ranges;
        static std::map<std::string, std::vector<char>> files;
        auto data = [&](const std::string& path) -> std::vector<char>* {
            if (auto it = files.find(path); it != files.end()) return it->second.empty() ? nullptr : &it->second;
            std::vector<char>& d = files[path];
            std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
            if (in) d.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            return d.empty() ? nullptr : &d;
        };
        ImGuiIO& io = ImGui::GetIO();
        int merged = 0;
        auto merge = [&](const std::vector<ImWchar>& want, std::initializer_list<std::string> candidates) {
            if (want.empty()) return;
            for (const std::string& f : candidates) {
                if (f.empty() || !std::filesystem::exists(std::filesystem::u8path(f))) continue;
                std::vector<char>* d = data(f);
                if (!d) continue;
                ImFontConfig cfg;
                cfg.MergeMode = true;
                cfg.FontDataOwnedByAtlas = false;    // shared by every merge of this file
                cfg.OversampleH = 1;                 // dense glyphs at 64 px: no need for horizontal oversampling
                ranges.push_back(want);
                io.Fonts->AddFontFromMemoryTTF(d->data(), (int)d->size(), size, &cfg, ranges.back().data());
                merged++;
                return;
            }
        };
#if defined(__EMSCRIPTEN__)
        merge(glyphs.Cjk, { cjkFile });
        merge(glyphs.Hangul, { cjkFile });
        merge(glyphs.Rtl, { rtlFile });
#elif !defined(_WIN32)          // Linux / macOS: what fontconfig has for the language (Noto CJK, DejaVu, ...)
        const std::string b = bold ? ":bold" : "";
        merge(glyphs.Rtl, { rtlFile, SystemFont(":lang=ar" + b), SystemFont(":lang=ar"), SystemFont(":lang=he") });
        if (glyphs.Kana) merge(glyphs.Cjk, { cjkFile, SystemFont(":lang=ja" + b), SystemFont(":lang=ja"), SystemFont(":lang=zh-cn") });
        else merge(glyphs.Cjk, { cjkFile, SystemFont(":lang=zh-cn" + b), SystemFont(":lang=zh-cn"), SystemFont(":lang=ja") });
        merge(glyphs.Hangul, { cjkFile, SystemFont(":lang=ko" + b), SystemFont(":lang=ko") });
#else
        merge(glyphs.Rtl, { rtlFile, std::string("C:/Windows/Fonts/") + (bold ? "segoeuib.ttf" : "segoeui.ttf"), std::string("C:/Windows/Fonts/") + (bold ? "tahomabd.ttf" : "tahoma.ttf"), std::string("C:/Windows/Fonts/") + "arial.ttf" });
        const std::string w = "C:/Windows/Fonts/";
        const std::string ja = w + (bold ? "YuGothB.ttc" : "YuGothM.ttc"), zh = w + (bold ? "msyhbd.ttc" : "msyh.ttc");
        if (glyphs.Kana) merge(glyphs.Cjk, { cjkFile, ja, zh, w + "msgothic.ttc" });
        else merge(glyphs.Cjk, { cjkFile, zh, ja, w + "simsun.ttc" });
        merge(glyphs.Hangul, { cjkFile, w + (bold ? "malgunbd.ttf" : "malgun.ttf"), w + "malgun.ttf" });
#endif
        return merged;
    }

    UIFonts LoadGameFonts(const std::string& regularFile, const std::string& boldFile, const std::string& assetDir,
                          const std::string& cjkFile, const std::string& rtlFile) {
        const WideGlyphs wide = FindWideGlyphs(assetDir);
        ImGuiIO& io = ImGui::GetIO();
        if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();
        // Latin, Latin-1, Latin Extended-A and -B (c with caron, s with caron, d with stroke, Romanian...), Greek,
        // Cyrillic (Russian, Ukrainian, Serbian, Bulgarian...), Latin Extended Additional (Vietnamese), general
        // punctuation (dashes, curly quotes, bullet, ellipsis, guillemets) and currency signs (euro): what string tables
        // in those languages need (Localization). The atlas only holds the glyphs asked for (and the font has).
        static const ImWchar kRanges[] = { 0x0020, 0x00FF, 0x0100, 0x024F, 0x0370, 0x03FF, 0x0400, 0x052F, 0x1E00, 0x1EFF,
                                           0x2010, 0x205E, 0x20A0, 0x20BF, 0 };
        // the large bold: printable ASCII only, so its big glyphs stay a small part of the atlas
        static const ImWchar kLargeRanges[] = { 0x0020, 0x007E, 0 };
        std::string boldPath;
        auto load = [&](std::initializer_list<std::string> files, std::string* chosen = nullptr) -> ImFont* {
            for (const std::string& f : files)
                if (!f.empty() && std::filesystem::exists(std::filesystem::u8path(f))) {
                    if (chosen) *chosen = f;
                    ImFont* font = io.Fonts->AddFontFromFileTTF(f.c_str(), 64.0f, nullptr, kRanges);
                    // the project's Chinese / Japanese / Korean characters, into this font (each merge goes into the
                    // font added last)
                    static bool warned = false;
                    if (font && !wide.Empty() && MergeWideGlyphs(wide, 64.0f, chosen != nullptr, cjkFile, rtlFile) == 0 && !std::exchange(warned, true))
                        ENGINE_WARN("The texts use {} CJK / Arabic / Hebrew characters but no font has them (project.json fonts.cjk / fonts.rtl name one)", wide.Count);
                    return font;
                }
            return nullptr;
        };
        UIFonts fonts;
#ifdef __EMSCRIPTEN__
        fonts.Bold = load({ boldFile, "/game/EngineAssets/Fonts/Roboto-Medium.ttf" }, &boldPath);
        fonts.Regular = load({ regularFile, "/game/EngineAssets/Fonts/DroidSans.ttf" });
#elif !defined(_WIN32)
        fonts.Bold = load({ boldFile, SystemFont("sans-serif:bold") }, &boldPath);
        fonts.Regular = load({ regularFile, SystemFont("sans-serif") });
#else
        fonts.Bold = load({ boldFile, "C:/Windows/Fonts/segoeuib.ttf", "C:/Windows/Fonts/arialbd.ttf" }, &boldPath);
        fonts.Regular = load({ regularFile, "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf" });
#endif
        // Big text (titles) drawn from 64 px glyphs is blurry once it is scaled past them: the bold font again at
        // kLargeSize for that (DrawScriptUI picks it for bold ASCII text drawn above kLargeFrom pixels)
        if (!boldPath.empty()) fonts.BoldLarge = io.Fonts->AddFontFromFileTTF(boldPath.c_str(), kLargeSize, nullptr, kLargeRanges);
        for (const std::string& f : { regularFile, boldFile })
            if (!f.empty() && !std::filesystem::exists(std::filesystem::u8path(f))) ENGINE_WARN("Game font '{}' not found: using the engine's", f);
        if (!fonts.Regular) fonts.Regular = fonts.Bold;
        if (!fonts.Bold) fonts.Bold = fonts.Regular;
        return fonts;
    }

    namespace {
        struct DynamicImage { int W = 0, H = 0; std::vector<uint8_t> Pixels; uint64_t Revision = 0; };
        std::unordered_map<std::string, DynamicImage>& DynamicImages() { static std::unordered_map<std::string, DynamicImage> m; return m; }
    }
    void SetUIDynamicTexture(const std::string& name, int width, int height, std::vector<uint8_t> rgba, uint64_t revision) {
        if (width <= 0 || height <= 0 || rgba.size() < (size_t)width * height * 4) { DynamicImages().erase(name); return; }
        DynamicImages()[name] = DynamicImage{ width, height, std::move(rgba), revision };
    }

    const Texture2D* UITextureCache::Get(const std::string& asked) {
        // "dyn:<name>" = an image made at run time (SetUIDynamicTexture): made again when its revision changes
        if (asked.rfind("dyn:", 0) == 0) {
            auto& images = DynamicImages();
            auto img = images.find(asked.substr(4));
            if (img == images.end()) return nullptr;
            auto& slot = m_Dynamic[asked];
            if (!slot.second || slot.first != img->second.Revision) {
                slot.second = std::make_shared<Texture2D>((uint32_t)img->second.W, (uint32_t)img->second.H, img->second.Pixels.data(), false, false);
                slot.first = img->second.Revision;
            }
            return slot.second->GetID() ? slot.second.get() : nullptr;
        }
        // "file:<absolute path>[?anything]" = a file outside Assets (save-game thumbnails); an Assets path may end in
        // "?anything" too (a baked minimap). The ?part only renews the cache key: a new one reads the file again.
        const bool outside = asked.rfind("file:", 0) == 0;
        const size_t q = outside ? std::string::npos : asked.find('?');
        const std::string bare = q == std::string::npos ? asked : asked.substr(0, q);
        const std::string local = outside ? asked : Localization::Get().AssetPath(bare);   // an image with words on it, per language
        const std::string path = q == std::string::npos ? local : local + asked.substr(q);
        if (auto it = m_Textures.find(path); it != m_Textures.end()) return it->second.get();
        if (m_Failed.count(path)) return nullptr;
        const std::string file = outside ? asked.substr(5, asked.find('?') == std::string::npos ? std::string::npos : asked.find('?') - 5)
                                         : Mounts::File(m_AssetDir, local);
        auto tex = std::make_shared<Texture2D>(file, false, false);   // UI: crisp, never compressed
        if (tex->GetID() == 0 || tex->GetWidth() == 0) {
            m_Failed.insert(path);
            ENGINE_WARN("ui.image: can't load {}", path);
            return nullptr;
        }
        return (m_Textures[path] = tex).get();
    }

    namespace {
        ImU32 ToColor(const glm::vec3& c, float alpha) {
            const glm::vec3 k = glm::clamp(c, glm::vec3(0.0f), glm::vec3(1.0f));
            return ImGui::ColorConvertFloat4ToU32(ImVec4(k.r, k.g, k.b, std::clamp(alpha, 0.0f, 1.0f)));
        }

        // Text, optionally with a soft drop shadow, aligned on x (0 left, 1 centre, 2 right)
        void DrawLabel(ImDrawList* dl, ImFont* font, float px, ImVec2 pos, int align, const std::string& text,
            const glm::vec3& color, float alpha, bool shadow = true) {
            const ImVec2 extent = font->CalcTextSizeA(px, FLT_MAX, 0.0f, text.c_str());
            pos.x -= extent.x * 0.5f * (float)align;
            if (shadow) {
                const float d = std::max(1.0f, px / 16.0f);
                dl->AddText(font, px, ImVec2(pos.x + d, pos.y + d), IM_COL32(0, 0, 0, (int)(170 * std::clamp(alpha, 0.0f, 1.0f))), text.c_str());
            }
            dl->AddText(font, px, pos, ToColor(color, alpha), text.c_str());
        }

        // An image in nine parts: the corners keep their size, the edges stretch one way, the middle both.
        // `border` texture pixels on each side are drawn `screenBorder` pixels wide.
        void DrawNineSlice(ImDrawList* dl, ImTextureID tex, ImVec2 p0, ImVec2 p1, float texW, float texH,
            float border, float screenBorder, ImU32 tint) {
            screenBorder = std::min(screenBorder, std::min(p1.x - p0.x, p1.y - p0.y) * 0.5f);
            const float xs[4] = { p0.x, p0.x + screenBorder, p1.x - screenBorder, p1.x };
            const float ys[4] = { p0.y, p0.y + screenBorder, p1.y - screenBorder, p1.y };
            const float us[4] = { 0.0f, border / texW, 1.0f - border / texW, 1.0f };
            const float vs[4] = { 0.0f, border / texH, 1.0f - border / texH, 1.0f };
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++)
                    // GL textures are stored bottom-up: flip V
                    dl->AddImage(tex, ImVec2(xs[c], ys[r]), ImVec2(xs[c + 1], ys[r + 1]),
                        ImVec2(us[c], 1.0f - vs[r]), ImVec2(us[c + 1], 1.0f - vs[r + 1]), tint);
        }
    }

    bool UIButtonHovered(const ScriptUIItem& b, const ImVec2& origin, const ImVec2& size, const ImVec2& mouse) {
        const float x = (mouse.x - origin.x) / size.x, y = (mouse.y - origin.y) / size.y;
        return x >= b.X && x <= b.X + b.W && y >= b.Y && y <= b.Y + b.H;
    }

    void DrawScriptUI(ImDrawList* dl, const UIFonts& fonts, const std::vector<ScriptUIItem>& items,
        const ImVec2& origin, const ImVec2& size, UITextureCache* textures) {
        ImFont* bold = fonts.Bold ? fonts.Bold : (fonts.Regular ? fonts.Regular : ImGui::GetFont());
        ImFont* regular = fonts.Regular ? fonts.Regular : bold;
        const float scale = size.y / 720.0f;               // sizes and roundings are given at 720p
        auto at = [&](float x, float y) { return ImVec2(origin.x + x * size.x, origin.y + y * size.y); };
        int clips = 0;

        for (const auto& it : items) {
            switch (it.Kind) {
            case ScriptUIItem::Type::Text: {
                const float px = std::clamp(it.Size * scale, 4.0f, 256.0f);
                ImFont* font = it.Regular ? regular : bold;
                // big bold titles: the large bake (downscaled, crisp) if it has every character of the text
                if (!it.Regular && fonts.BoldLarge && px > kLargeFrom
                    && std::all_of(it.Text.begin(), it.Text.end(), [](char c) { return (unsigned char)c < 0x80; }))
                    font = fonts.BoldLarge;
                if (Localization::NeedsExpand(it.Text) || (!it.Raw && TextShaping::HasRtl(it.Text))) {
                    // positional ui.text: {@key} (Localization), right-to-left letters joined and put in display order
                    // (laid-out text comes Raw: UILayout has done both)
                    std::string s = Localization::NeedsExpand(it.Text) ? Localization::Get().Expand(it.Text) : it.Text;
                    if (!it.Raw) s = TextShaping::Visual(s);
                    DrawLabel(dl, font, px, at(it.X, it.Y), it.Align, s, it.Color, it.Alpha, it.Shadow);
                }
                else
                    DrawLabel(dl, font, px, at(it.X, it.Y), it.Align, it.Text, it.Color, it.Alpha, it.Shadow);
                break;
            }

            case ScriptUIItem::Type::Rect:
                dl->AddRectFilled(at(it.X, it.Y), at(it.X + it.W, it.Y + it.H), ToColor(it.Color, it.Alpha), it.Rounding * scale);
                break;

            case ScriptUIItem::Type::Border:
                dl->AddRect(at(it.X, it.Y), at(it.X + it.W, it.Y + it.H), ToColor(it.Color, it.Alpha), it.Rounding * scale,
                    0, std::max(1.0f, it.Thickness * scale));
                break;

            case ScriptUIItem::Type::ClipPush:
                dl->PushClipRect(at(it.X, it.Y), at(it.X + it.W, it.Y + it.H), true);
                clips++;
                break;

            case ScriptUIItem::Type::ClipPop:
                if (clips > 0) { dl->PopClipRect(); clips--; }
                break;

            case ScriptUIItem::Type::Image: {
                const Texture2D* tex = textures ? textures->Get(it.Text) : nullptr;
                if (!tex) break;
                float h = it.H;
                if (h <= 0.0f)                              // keep the image's aspect ratio on screen
                    h = it.W * size.x * (float)tex->GetHeight() / (float)tex->GetWidth() / size.y;
                const ImTextureID id = (ImTextureID)(intptr_t)tex->GetID();
                if (it.Slice > 0.0f) {
                    DrawNineSlice(dl, id, at(it.X, it.Y), at(it.X + it.W, it.Y + h), (float)tex->GetWidth(),
                        (float)tex->GetHeight(), it.Slice, it.Slice * scale, ToColor(it.Color, it.Alpha));
                    break;
                }
                // GL textures are stored bottom-up: flip V
                dl->AddImageRounded(id, at(it.X, it.Y), at(it.X + it.W, it.Y + h),
                    ImVec2(0, 1), ImVec2(1, 0), ToColor(it.Color, it.Alpha), it.Rounding * scale);
                break;
            }

            case ScriptUIItem::Type::Map: {
                const Texture2D* tex = textures ? textures->Get(it.Text) : nullptr;
                if (!tex) break;
                if (Gfx::IsGL()) {                   // past the picture: its edge (clear)
                    glTextureParameteri(tex->GetID(), GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    glTextureParameteri(tex->GetID(), GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                } else {
                    Gfx::SamplerDesc s;
                    s.U = s.V = Gfx::Wrap::Clamp;
                    Gfx::SetSampler(tex->GetID(), s);
                }
                const ImVec2 c = at(it.X, it.Y);
                const float r = it.Size * scale * 0.5f;
                const float cs = std::cos(it.Rotation), sn = std::sin(it.Rotation);
                const ImU32 col = ToColor(it.Color, it.Alpha);
                // a point on screen (offset from the middle, y down) -> its place in the picture (top = north), turned
                auto uv = [&](float dx, float dy) {
                    const float mx = dx * cs - dy * sn, my = dx * sn + dy * cs;
                    const float u = it.MapView.x + mx / (2.0f * r) * it.MapView.z, v = it.MapView.y + my / (2.0f * r) * it.MapView.z;
                    return ImVec2(u, 1.0f - v);              // GL textures are stored bottom-up
                };
                const int n = it.Circle ? 64 : 4;
                const float hw = it.W > 0.0f ? it.W * scale * 0.5f : r;      // a rectangle: width W px, height Size px
                dl->PushTextureID((ImTextureID)(intptr_t)tex->GetID());
                dl->PrimReserve(n * 3, n + 1);
                const ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
                dl->PrimWriteVtx(c, uv(0.0f, 0.0f), col);
                for (int i = 0; i < n; i++) {
                    float dx, dy;
                    if (it.Circle) {
                        const float a = (float)i / n * 6.2831853f;
                        dx = std::cos(a) * r; dy = std::sin(a) * r;
                    }
                    else {
                        dx = (i == 0 || i == 3) ? hw : -hw;
                        dy = (i < 2) ? r : -r;
                    }
                    dl->PrimWriteVtx(ImVec2(c.x + dx, c.y + dy), uv(dx, dy), col);
                }
                for (int i = 0; i < n; i++) {
                    dl->PrimWriteIdx(base);
                    dl->PrimWriteIdx((ImDrawIdx)(base + 1 + i));
                    dl->PrimWriteIdx((ImDrawIdx)(base + 1 + (i + 1) % n));
                }
                dl->PopTextureID();
                break;
            }

            case ScriptUIItem::Type::Shape: {
                const ImVec2 c = at(it.X, it.Y);
                const float s = std::max(it.Size * scale, 1.0f) * 0.5f;
                const ImU32 col = ToColor(it.Color, it.Alpha);
                const ImU32 edge = ToColor(it.Color * 0.25f, it.Alpha * 0.85f);
                const float line = it.Thickness > 0.0f ? std::max(1.0f, it.Thickness * scale) : 0.0f;
                if (it.Text.find('.') != std::string::npos) {           // an image icon
                    if (const Texture2D* tex = textures ? textures->Get(it.Text) : nullptr)
                        dl->AddImage((ImTextureID)(intptr_t)tex->GetID(), ImVec2(c.x - s, c.y - s), ImVec2(c.x + s, c.y + s),
                            ImVec2(0, 1), ImVec2(1, 0), col);
                    break;
                }
                const float cs = std::cos(it.Rotation), sn = std::sin(it.Rotation);
                auto P = [&](float x, float y) { return ImVec2(c.x + (x * cs - y * sn) * s, c.y + (x * sn + y * cs) * s); };
                auto poly = [&](std::initializer_list<ImVec2> pts) {
                    std::vector<ImVec2> v(pts);
                    dl->AddConvexPolyFilled(v.data(), (int)v.size(), col);
                    if (line > 0.0f) dl->AddPolyline(v.data(), (int)v.size(), edge, ImDrawFlags_Closed, line);
                };
                const std::string& sh = it.Text;
                if (sh == "ring") {
                    dl->AddCircle(c, s * 0.85f, col, 48, line > 0.0f ? line : std::max(2.0f, s * 0.28f));
                } else if (sh == "square") {
                    poly({ P(-0.75f, -0.75f), P(0.75f, -0.75f), P(0.75f, 0.75f), P(-0.75f, 0.75f) });
                } else if (sh == "diamond") {
                    poly({ P(0, -1), P(0.75f, 0), P(0, 1), P(-0.75f, 0) });
                } else if (sh == "triangle") {
                    poly({ P(0, -1), P(0.9f, 0.7f), P(-0.9f, 0.7f) });
                } else if (sh == "arrow") {           // a chevron pointing up (the player on a map)
                    const ImVec2 v[4] = { P(0, -1), P(0.75f, 0.85f), P(0, 0.4f), P(-0.75f, 0.85f) };
                    dl->AddTriangleFilled(v[0], v[1], v[2], col);
                    dl->AddTriangleFilled(v[0], v[2], v[3], col);
                    if (line > 0.0f) dl->AddPolyline(v, 4, edge, ImDrawFlags_Closed, line);
                } else if (sh == "star") {
                    ImVec2 v[10];
                    for (int i = 0; i < 10; i++) {
                        const float a = -1.5707963f + (float)i * 0.6283185f, rr = (i & 1) ? 0.42f : 1.0f;
                        v[i] = P(std::cos(a) * rr, std::sin(a) * rr);
                    }
                    for (int i = 0; i < 10; i++) dl->AddTriangleFilled(c, v[i], v[(i + 1) % 10], col);
                    if (line > 0.0f) dl->AddPolyline(v, 10, edge, ImDrawFlags_Closed, line);
                } else if (sh == "exclaim" || sh == "question") {   // a disc with the mark on it (quest givers)
                    dl->AddCircleFilled(c, s, col, 32);
                    if (line > 0.0f) dl->AddCircle(c, s, edge, 32, line);
                    const char* mark = sh == "exclaim" ? "!" : "?";
                    const float px = s * 1.5f;
                    const ImVec2 ext = bold->CalcTextSizeA(px, FLT_MAX, 0.0f, mark);
                    dl->AddText(bold, px, ImVec2(c.x - ext.x * 0.5f, c.y - ext.y * 0.5f), ToColor(glm::vec3(0.08f), it.Alpha), mark);
                } else {                              // "dot" and anything unknown
                    dl->AddCircleFilled(c, s, col, 48);
                    if (line > 0.0f) dl->AddCircle(c, s, edge, 48, line);
                }
                break;
            }

            case ScriptUIItem::Type::Button: {
                glm::vec3 face = it.Color;
                if (it.Pressed)      face *= 0.75f;
                else if (it.Hovered) face = glm::mix(face, glm::vec3(1.0f), 0.18f);
                const ImVec2 p0 = at(it.X, it.Y), p1 = at(it.X + it.W, it.Y + it.H);
                const Texture2D* frame = (!it.Image.empty() && textures) ? textures->Get(it.Image) : nullptr;
                if (frame) {        // a 9-slice frame image tinted by the face colour
                    DrawNineSlice(dl, (ImTextureID)(intptr_t)frame->GetID(), p0, p1, (float)frame->GetWidth(),
                        (float)frame->GetHeight(), it.Slice, it.Slice * scale, ToColor(face, it.Alpha));
                } else {
                    dl->AddRectFilled(p0, p1, ToColor(face, it.Alpha), it.Rounding * scale);
                    dl->AddRect(p0, p1, ToColor(glm::vec3(1.0f), (it.Hovered ? 0.55f : 0.25f) * it.Alpha), it.Rounding * scale, 0, std::max(1.0f, 2.0f * scale));
                }
                const float px = std::clamp(it.Size * scale, 4.0f, 256.0f);
                const ImVec2 extent = bold->CalcTextSizeA(px, FLT_MAX, 0.0f, it.Text.c_str());
                DrawLabel(dl, bold, px, ImVec2((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f - extent.y * 0.5f), 1, it.Text, it.TextColor, it.Alpha, it.Shadow);
                break;
            }
            }
        }
        while (clips-- > 0) dl->PopClipRect();     // a script that left a clip open
    }

} // namespace Engine

namespace Engine {

    void DrawLoadingScreen(ImDrawList* dl, const UIFonts& fonts, const LoadingScreen& screen, float alpha, float progress,
        const ImVec2& origin, const ImVec2& size, UITextureCache* textures) {
        if (alpha <= 0.0f || size.x <= 0.0f || size.y <= 0.0f) return;
        const ImVec2 end(origin.x + size.x, origin.y + size.y);
        const auto col = [&](float r, float g, float b, float a) {
            return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a * std::clamp(alpha, 0.0f, 1.0f)));
        };
        dl->AddRectFilled(origin, end, col(screen.Color[0], screen.Color[1], screen.Color[2], 1.0f));
        if (textures && !screen.Image.empty())
            if (const Texture2D* tex = textures->Get(screen.Image); tex && tex->GetWidth() > 0 && tex->GetHeight() > 0) {
                // cover: fill the rectangle, cutting the image's longer side
                const float ia = (float)tex->GetWidth() / (float)tex->GetHeight(), ra = size.x / size.y;
                float u0 = 0.0f, u1 = 1.0f, v0 = 0.0f, v1 = 1.0f;
                if (ia > ra) { const float k = ra / ia; u0 = 0.5f - k * 0.5f; u1 = 0.5f + k * 0.5f; }
                else         { const float k = ia / ra; v0 = 0.5f - k * 0.5f; v1 = 0.5f + k * 0.5f; }
                // GL textures are stored bottom-up: flip V
                dl->AddImage((ImTextureID)(intptr_t)tex->GetID(), origin, end, ImVec2(u0, 1.0f - v0), ImVec2(u1, 1.0f - v1), col(1, 1, 1, 1));
            }
        const float scale = size.y / 720.0f;
        if (!screen.Text.empty()) {
            ImFont* font = fonts.Bold ? fonts.Bold : (fonts.Regular ? fonts.Regular : ImGui::GetFont());
            const std::string text = Localization::Get().Expand(screen.Text);
            const float px = 30.0f * scale;
            const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, 0.0f, text.c_str());
            const ImVec2 at(end.x - ts.x - 48.0f * scale, end.y - ts.y - 52.0f * scale);
            dl->AddText(font, px, ImVec2(at.x + 2.0f * scale, at.y + 2.0f * scale), col(0, 0, 0, 0.6f), text.c_str());
            dl->AddText(font, px, at, col(0.92f, 0.92f, 0.94f, 1.0f), text.c_str());
        }
        if (screen.Bar && progress >= 0.0f) {
            const float h = std::max(4.0f * scale, 2.0f), pad = 48.0f * scale, y = end.y - 30.0f * scale;
            const ImVec2 b0(origin.x + pad, y), b1(end.x - pad, y + h);
            dl->AddRectFilled(b0, b1, col(1, 1, 1, 0.15f), h * 0.5f);
            dl->AddRectFilled(b0, ImVec2(b0.x + (b1.x - b0.x) * std::clamp(progress, 0.0f, 1.0f), b1.y), col(0.95f, 0.8f, 0.4f, 1.0f), h * 0.5f);
        }
    }

    void DrawSubtitles(ImDrawList* dl, const UIFonts& fonts, const std::vector<SubtitleLine>& lines,
        const AccessibilitySettings& s, const ImVec2& origin, const ImVec2& size) {
        if (lines.empty() || size.x <= 0.0f || size.y <= 0.0f) return;
        ImFont* font = fonts.Regular ? fonts.Regular : ImGui::GetFont();
        ImFont* bold = fonts.Bold ? fonts.Bold : font;
        const float scale = size.y / 720.0f;
        const float px = 24.0f * scale * std::clamp(s.SubtitleSize, 0.75f, 2.0f);
        const float padX = px * 0.55f, padY = px * 0.22f, gap = px * 0.25f;
        const float wrap = size.x * 0.7f;
        float bottom = origin.y + size.y - 48.0f * scale;
        // newest at the bottom: lay them out from the last one up
        for (int i = (int)lines.size() - 1; i >= 0; i--) {
            const SubtitleLine& l = lines[i];
            const float fade = std::clamp(std::min(l.Age, l.Duration - l.Age) / 0.2f, 0.0f, 1.0f);
            if (fade <= 0.0f) continue;
            std::string speaker = s.SpeakerNames && !l.Speaker.empty() ? l.Speaker + ": " : std::string();
            std::string text = l.Text;
            if (TextShaping::HasRtl(text)) text = TextShaping::Visual(text);
            if (TextShaping::HasRtl(speaker)) speaker = TextShaping::Visual(speaker);
            const glm::vec3 c = (s.SpeakerColors && l.HasColor) ? l.Color : glm::vec3(1.0f);
            const ImU32 nameCol = ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, fade));
            const ImU32 textCol = ImGui::ColorConvertFloat4ToU32(l.Caption ? ImVec4(0.85f, 0.88f, 0.92f, fade) : ImVec4(1, 1, 1, fade));
            // The speaker's name goes first on the first row: wrap the text after it (the name never wraps)
            const float nameW = speaker.empty() ? 0.0f : bold->CalcTextSizeA(px, FLT_MAX, 0.0f, speaker.c_str()).x;
            const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, std::max(wrap - nameW, px * 4.0f), text.c_str());
            const float arrow = (s.CaptionDirection && l.Side != 0) ? px * 0.9f : 0.0f;
            const float w = nameW + ts.x + arrow * 2.0f, h = std::max(ts.y, px);
            const float x0 = origin.x + (size.x - w) * 0.5f - padX, y0 = bottom - h - padY * 2.0f;
            if (s.SubtitleBackground > 0.0f)
                dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w + padX * 2.0f, bottom),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(0.0f, 0.0f, 0.0f, std::clamp(s.SubtitleBackground, 0.0f, 1.0f) * fade)), px * 0.2f);
            const ImU32 shadow = ImGui::ColorConvertFloat4ToU32(ImVec4(0, 0, 0, fade * (1.0f - s.SubtitleBackground * 0.6f)));
            float x = x0 + padX + arrow;
            const float y = y0 + padY;
            if (!speaker.empty()) {
                dl->AddText(bold, px, ImVec2(x + 1.5f * scale, y + 1.5f * scale), shadow, speaker.c_str());
                dl->AddText(bold, px, ImVec2(x, y), nameCol, speaker.c_str());
                x += nameW;
            }
            const float tw = std::max(wrap - nameW, px * 4.0f);
            dl->AddText(font, px, ImVec2(x + 1.5f * scale, y + 1.5f * scale), shadow, text.c_str(), nullptr, tw);
            dl->AddText(font, px, ImVec2(x, y), textCol, text.c_str(), nullptr, tw);
            if (arrow > 0.0f) {          // where a 3D sound is: a triangle on that side (both sides = behind)
                const float cy = y + px * 0.55f, a = px * 0.32f;
                const ImU32 ac = ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 0.85f, 0.4f, fade));
                const float lx = x0 + padX + arrow * 0.45f, rx = x0 + padX + w - arrow * 0.45f;
                if (l.Side == -1 || l.Side == 2) dl->AddTriangleFilled(ImVec2(lx - a, cy), ImVec2(lx + a * 0.7f, cy - a), ImVec2(lx + a * 0.7f, cy + a), ac);
                if (l.Side == 1 || l.Side == 2) dl->AddTriangleFilled(ImVec2(rx + a, cy), ImVec2(rx - a * 0.7f, cy - a), ImVec2(rx - a * 0.7f, cy + a), ac);
            }
            bottom = y0 - gap;
        }
    }

    void DrawAchievementToasts(ImDrawList* dl, const UIFonts& fonts, const std::vector<Online::Toast>& toasts,
        const ImVec2& origin, const ImVec2& size, UITextureCache* textures) {
        if (toasts.empty() || size.x <= 0.0f || size.y <= 0.0f) return;
        ImFont* font = fonts.Regular ? fonts.Regular : ImGui::GetFont();
        ImFont* bold = fonts.Bold ? fonts.Bold : font;
        const float s = size.y / 720.0f;
        const float w = 330.0f * s, pad = 10.0f * s, icon = 52.0f * s, gap = 8.0f * s;
        const float small = 14.0f * s, big = 19.0f * s, text = 15.0f * s;
        Localization& loc = Localization::Get();
        float y = origin.y + 16.0f * s;
        for (const Online::Toast& t : toasts) {
            const float in = std::clamp(t.Age / 0.25f, 0.0f, 1.0f), out = std::clamp((t.Duration - t.Age) / 0.4f, 0.0f, 1.0f);
            const float a = std::min(in, out);
            if (a <= 0.0f) continue;
            const float ease = 1.0f - (1.0f - in) * (1.0f - in);
            const float x = origin.x + size.x - (w + 16.0f * s) * ease;
            const float textW = w - pad * 3.0f - icon;
            // the heading in the player's language when the string tables have it
            const std::string key = t.Title == "Achievement progress" ? "online.progress" : "online.unlocked";
            const std::string head = loc.Text(key, t.Title);
            const float detailH = t.Detail.empty() ? 0.0f : font->CalcTextSizeA(text, FLT_MAX, textW, t.Detail.c_str()).y;
            const float h = std::max(icon + pad * 2.0f, pad * 2.0f + small + big + 4.0f * s + detailH);
            auto col = [&](float r, float g, float b, float al) { return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, al * a)); };
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), col(0.07f, 0.08f, 0.1f, 0.92f), 6.0f * s);
            dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), col(0.95f, 0.75f, 0.3f, 0.7f), 6.0f * s, 0, 1.5f * s);
            const ImVec2 ip(x + pad, y + pad);
            const Texture2D* tex = (!t.Icon.empty() && textures) ? textures->Get(t.Icon) : nullptr;
            if (tex) dl->AddImage((ImTextureID)(intptr_t)tex->GetID(), ip, ImVec2(ip.x + icon, ip.y + icon), ImVec2(0, 0), ImVec2(1, 1), col(1, 1, 1, 1));
            else {   // a gold disc with a star
                const ImVec2 c(ip.x + icon * 0.5f, ip.y + icon * 0.5f);
                dl->AddCircleFilled(c, icon * 0.46f, col(0.85f, 0.62f, 0.18f, 1.0f), 32);
                dl->AddCircle(c, icon * 0.46f, col(1.0f, 0.86f, 0.45f, 1.0f), 32, 2.0f * s);
                ImVec2 pts[10];
                for (int i = 0; i < 10; i++) {
                    const float ang = -1.5707963f + i * 0.6283185f, r = (i % 2 ? 0.12f : 0.28f) * icon;
                    pts[i] = ImVec2(c.x + std::cos(ang) * r, c.y + std::sin(ang) * r);
                }
                const ImU32 sc = col(1.0f, 0.95f, 0.75f, 1.0f);
                ImVec2 inner[5];
                for (int i = 0; i < 5; i++) {
                    inner[i] = pts[i * 2 + 1];
                    dl->AddTriangleFilled(pts[(i * 2 + 9) % 10], pts[i * 2], pts[i * 2 + 1], sc);   // each point of the star
                }
                dl->AddConvexPolyFilled(inner, 5, sc);
            }
            float tx = ip.x + icon + pad, ty = y + pad;
            dl->AddText(font, small, ImVec2(tx, ty), col(0.95f, 0.78f, 0.4f, 1.0f), head.c_str());
            ty += small + 2.0f * s;
            const std::string name = Localization::NeedsExpand(t.Text) ? loc.Expand(t.Text) : t.Text;
            dl->AddText(bold, big, ImVec2(tx, ty), col(1, 1, 1, 1), name.c_str(), nullptr, textW);
            ty += big + 2.0f * s;
            if (!t.Detail.empty()) {
                const std::string d = Localization::NeedsExpand(t.Detail) ? loc.Expand(t.Detail) : t.Detail;
                dl->AddText(font, text, ImVec2(tx, ty), col(0.8f, 0.82f, 0.86f, 1.0f), d.c_str(), nullptr, textW);
            }
            y += h + gap;
        }
    }

} // namespace Engine
