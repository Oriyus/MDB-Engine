#pragma once
#include "Scripting/ScriptEngine.h"

#include <imgui.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Engine {

    namespace Online { struct Toast; }

    class Texture2D;

    // The two game fonts: Bold for titles, buttons and HUD text (ui.text), Regular for body text
    // (ui.label). Either may be null: the other one (or ImGui's default font) is used then.
    // Fonts are baked into the atlas at 64 px; bold text drawn bigger than kLargeFrom pixels uses a kLargeSize bake
    constexpr float kLargeSize = 160.0f, kLargeFrom = 72.0f;

    struct UIFonts {
        ImFont* Bold = nullptr;
        ImFont* Regular = nullptr;
        ImFont* BoldLarge = nullptr;         // Bold baked at kLargeSize (printable ASCII) for big titles; null: none
    };

    // Large TTFs (the project's, given as full paths, else Segoe UI Bold / Regular or Arial), so text stays crisp when
    // scaled. Call before the first ImGui frame (it adds to the font atlas). Keeps the default font first.
    // assetDir: the project's Assets, whose texts are searched for Chinese / Japanese / Korean characters
    // (FindWideGlyphs); cjkFile: the project's font for them (full path; "" = Windows' own, none on the web).
    // rtlFile: the project's font for Arabic / Hebrew (full path; "" = Segoe UI / Tahoma / Arial on Windows, none on the web).
    UIFonts LoadGameFonts(const std::string& regularFile = {}, const std::string& boldFile = {},
                          const std::string& assetDir = {}, const std::string& cjkFile = {}, const std::string& rtlFile = {});

    // CJK text: baking every ideograph at 64 px would take an atlas of hundreds of MB, so the fonts get only the
    // characters the project's texts use: every *.json under Assets/Localization (tables and localized files),
    // Assets/Dialogues and Assets/UI, plus whole small blocks once any is used (kana, CJK punctuation, full-width
    // forms, Hangul jamo). Hangul goes apart (Korean has its own font). Read at start: a text with new characters
    // added while running shows them after a restart.
    struct WideGlyphs {
        std::vector<ImWchar> Cjk, Hangul;    // ImGui range lists (pairs, 0-terminated); empty = none
        // Arabic / Hebrew (any of their letters in the texts): the whole Hebrew block, the Arabic block, and the
        // presentation forms the shaper draws (TextShaping::ShapeArabic) for the Arabic letters used
        std::vector<ImWchar> Rtl;
        size_t Count = 0;                    // characters in all of them
        bool Kana = false;                   // Japanese text: a Japanese font first (Han characters are drawn per region)
        bool Empty() const { return Count == 0; }
    };
    WideGlyphs FindWideGlyphs(const std::string& assetDir);
    // Merges them into the font added to the atlas last, at `size`, from cjkFile if it exists, else (Windows) Yu Gothic /
    // Microsoft YaHei (Japanese text: Yu Gothic first) and Malgun Gothic for Hangul, bold faces for bold. Returns how
    // many of the two sets found a font (0..2). Font files are read once and shared by every merge.
    int MergeWideGlyphs(const WideGlyphs& glyphs, float size, bool bold, const std::string& cjkFile = {}, const std::string& rtlFile = {});
    inline ImFont* LoadGameFont() { return LoadGameFonts().Bold; }   // the older call

    // Images for ui.image, loaded on first use from the asset folder and kept. Loaded as plain
    // (not sRGB) textures: ImGui draws straight to the screen, so the pixels go through unchanged.
    class UITextureCache {
    public:
        explicit UITextureCache(std::string assetDir) : m_AssetDir(std::move(assetDir)) {}
        const Texture2D* Get(const std::string& path);   // null if it can't be loaded (warns once)
    private:
        std::string m_AssetDir;
        std::unordered_map<std::string, std::shared_ptr<Texture2D>> m_Textures;
        std::unordered_set<std::string> m_Failed;
        std::unordered_map<std::string, std::pair<uint64_t, std::shared_ptr<Texture2D>>> m_Dynamic;   // "dyn:" images by revision
    };

    // An image made at run time, drawn by any UI item as "dyn:<name>" (rows bottom-up, as GL stores them); a new revision
    // uploads it again; width 0 removes it. (The map's fog of war: ScriptEngine's explored masks.)
    void SetUIDynamicTexture(const std::string& name, int width, int height, std::vector<uint8_t> rgba, uint64_t revision);

    // Draw a frame's ui.* items into a rectangle (the viewport, or the whole window). Sizes are
    // given at 720p and scale with the rectangle's height. `textures` may be null (no images then).
    void DrawScriptUI(ImDrawList* drawList, const UIFonts& fonts, const std::vector<ScriptUIItem>& items,
        const ImVec2& origin, const ImVec2& size, UITextureCache* textures);
    inline void DrawScriptUI(ImDrawList* drawList, ImFont* font, const std::vector<ScriptUIItem>& items,
        const ImVec2& origin, const ImVec2& size, UITextureCache* textures) {
        DrawScriptUI(drawList, UIFonts{ font, font }, items, origin, size, textures);
    }

    // Text only (used for simple overlays)
    inline void DrawScriptText(ImDrawList* drawList, ImFont* font, const std::vector<ScriptUIItem>& items,
        const ImVec2& origin, const ImVec2& size) {
        DrawScriptUI(drawList, UIFonts{ font, font }, items, origin, size, nullptr);
    }

    // The loading screen (project.json "loadingScreen", Core/Project.h) over a rectangle: its colour, the image fitted to
    // cover, the text ({@key} expanded) and a progress bar along the bottom (progress < 0: no bar), all at `alpha`.
    void DrawLoadingScreen(ImDrawList* drawList, const UIFonts& fonts, const struct LoadingScreen& screen, float alpha,
        float progress, const ImVec2& origin, const ImVec2& size, UITextureCache* textures);

    // Subtitles and sound captions (Runtime/Subtitles: the lines Subtitles::Visible gives) at the bottom middle of the
    // rectangle, newest at the bottom, in boxes as the player's settings say (size, background, speaker names and
    // colours, arrows for 3D sounds to the side or behind). Faded in and out over a fifth of a second.
    void DrawSubtitles(ImDrawList* drawList, const UIFonts& fonts, const std::vector<struct SubtitleLine>& lines,
        const struct AccessibilitySettings& settings, const ImVec2& origin, const ImVec2& size);

    // Achievement toasts (Runtime/Online, the local backend: Steam draws its own) in the top right corner of the
    // rectangle, oldest at the top: the icon (else a gold disc), the heading ({@online.unlocked} / {@online.progress} when the
    // string tables have them), the name and the description; sliding in and fading out.
    void DrawAchievementToasts(ImDrawList* drawList, const UIFonts& fonts, const std::vector<Online::Toast>& toasts,
        const ImVec2& origin, const ImVec2& size, UITextureCache* textures);

    // Hit test for a button laid out like ui.button (x, y, w, h in 0..1 of the rectangle)
    bool UIButtonHovered(const ScriptUIItem& button, const ImVec2& origin, const ImVec2& size, const ImVec2& mouse);

} // namespace Engine
