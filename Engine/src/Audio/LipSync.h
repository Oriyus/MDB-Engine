#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Lip sync: mouth shapes (visemes) over time for a voice clip, and what they mean for a model's blend shapes.
// Visemes are Rhubarb Lip Sync's nine (Preston Blair's set):
//   A closed (M B P)       B slightly open, teeth together (most consonants: K S T ...)   C open (EH AE)
//   D wide open (AA)       E rounded (AO ER)      F puckered (UW OW W)     G teeth on lip (F V)
//   H tongue up (L)        X rest (silence)
// A clip's cues come from "<clip without extension>.lipsync.json" beside it (Rhubarb's JSON output:
// { "mouthCues": [ { "start": 0.0, "end": 0.12, "value": "X" }, ... ] }), else from Analyze (the sound's loudness and
// brightness: no phonemes, but the mouth opens and closes with the voice).
namespace Engine {

    struct LipSyncCue { float Start = 0.0f, End = 0.0f; char Viseme = 'X'; };

    namespace LipSync {
        constexpr const char* kVisemes = "ABCDEFGHX";
        bool IsViseme(char v);
        // "Sounds/hello.wav" -> "Sounds/hello.lipsync.json"
        std::string CuePath(const std::string& clip);
        // Rhubarb JSON text -> cues (sorted by start). False and *error on bad text.
        bool ParseCues(const std::string& text, std::vector<LipSyncCue>& out, std::string* error = nullptr);
        // Cues from a mono signal: 20 ms windows every 10 ms, loudness against the clip's loud level and the share of
        // sign changes (brightness) pick X / A / B / C / D / E; short gaps between words close the lips (A).
        std::vector<LipSyncCue> Analyze(const std::vector<float>& mono, uint32_t rate);
        // The viseme at time t ('X' before, between and after cues)
        char VisemeAt(const std::vector<LipSyncCue>& cues, float t);
        // The default shapes of a viseme: (names, weight), names being alternatives separated by '|'
        // ("open|jawOpen|mouthOpen"): the first one a model has is used
        const std::vector<std::pair<std::string, float>>& DefaultShapes(char viseme);
    }
}
