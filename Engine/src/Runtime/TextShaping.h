#pragma once
// Right-to-left text: Arabic shaping and bidirectional ordering for the game UI (UILayout, GameUI).
//
// Text is kept in logical order (the order it is typed and stored) everywhere; only drawing turns it into what the font
// draws left to right:
//  - ShapeArabic: each Arabic letter becomes its isolated / initial / medial / final presentation form (U+FE70..FEFF,
//    U+FB50..FBFF for Persian / Urdu letters) by whether its neighbours join it, and lam + alef become one ligature.
//    Harakat (vowel marks) are skipped over when looking for neighbours.
//  - VisualLine: one line's characters in display order, by a reduced Unicode bidirectional algorithm (UAX #9): strong
//    types (L, R, AL), numbers (EN, AN, with separators and terminators between / next to them), neutrals taking the
//    direction of the strong text round them (else the paragraph's), levels 0..2, runs reversed from the highest level
//    down, and brackets mirrored in right-to-left runs. No explicit embeddings (LRE / RLO ...) nor isolates.
// The paragraph direction is the first strong character's ("auto"), unless given.
#include <cstdint>
#include <string>
#include <vector>

namespace Engine::TextShaping {

    enum class Direction { Neutral = 0, LeftToRight = 1, RightToLeft = 2 };

    // Whether the text holds right-to-left letters (Hebrew, Arabic and their presentation forms): cheap, bytes only
    bool HasRtl(const std::string& utf8);
    // The first strong character's direction (Neutral when there is none: digits, punctuation)
    Direction FirstStrong(const std::string& utf8);
    // Arabic letters into their joined forms (logical order kept)
    // `source` (optional): for each code point of the result, the code point of the input it came from (a lam + alef
    // ligature comes from the lam; the alef then has no glyph of its own)
    std::string ShapeArabic(const std::string& utf8, std::vector<int>* source = nullptr);
    // Display order of one line (no '\n') in a paragraph of the given direction (Neutral: auto from the line itself).
    // `order` (optional): for each display position, the index of the logical code point shown there.
    // `levels` (optional): each logical code point's embedding level (odd = shown right to left)
    std::string VisualLine(const std::string& utf8, Direction paragraph = Direction::Neutral, std::vector<int>* order = nullptr,
        std::vector<int>* levels = nullptr);
    // Both, for every line of a text: what to draw
    std::string Visual(const std::string& utf8, Direction paragraph = Direction::Neutral);

    // Languages written right to left (ar, he, fa, ur, ps, yi, dv, ug, ckb, sd; a region suffix allowed: "ar-EG")
    bool IsRtlLanguage(const std::string& code);

    // Code points <-> UTF-8
    std::u32string Decode(const std::string& utf8);
    std::string Encode(const std::u32string& cps);

} // namespace Engine::TextShaping
