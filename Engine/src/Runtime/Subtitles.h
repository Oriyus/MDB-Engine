#pragma once
#include "Audio/AudioEngine.h"
#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace Engine {

    // The player's accessibility settings (settings.json "accessibility"; Lua accessibility.*; the Game's Settings >
    // Accessibility tab). Subtitles and captions are drawn by the app (DrawSubtitles), colour vision and reduced motion
    // go to the renderer (SceneRenderer::ColorVision / ReduceMotion) and the UI (UIContext::SetReduceMotion).
    struct AccessibilitySettings {
        bool Subtitles = true;              // spoken lines (Data/subtitles.json cues, subtitles.show)
        bool Captions = false;              // sound captions: "[door creaks]" (cues marked caption)
        bool SpeakerNames = true;           // "Sage: ..." before a line that has a speaker
        bool SpeakerColors = true;          // a speaker's colour from the file (else white)
        bool CaptionDirection = true;       // arrows for 3D sounds to the side or behind
        float SubtitleSize = 1.0f;          // x the default size (0.75 .. 2)
        float SubtitleBackground = 0.6f;    // the box behind the text, 0 (none) .. 1 (solid)
        int ColorVision = 0;                // 0 off, 1 protanopia, 2 deuteranopia, 3 tritanopia: the picture corrected for it
        float ColorVisionStrength = 1.0f;   // 0..1
        bool ReduceMotion = false;          // no motion blur, chromatic aberration, film grain or UI panel animations;
                                            // scripts read it for camera shake and the like
        bool operator==(const AccessibilitySettings&) const = default;
    };

    const char* ColorVisionName(int kind);          // "off", "protanopia", "deuteranopia", "tritanopia"
    int ColorVisionFromName(const std::string& name); // -1 = unknown
    nlohmann::json AccessibilityToJson(const AccessibilitySettings& s, bool all = false);   // all = false: only what differs from the defaults
    void AccessibilityFromJson(const nlohmann::json& j, AccessibilitySettings& s);   // missing keys keep their values; clamped
    bool LoadAccessibility(const std::string& settingsFile, AccessibilitySettings& s);   // false: no such section
    bool SaveAccessibility(const std::string& settingsFile, const AccessibilitySettings& s);

    // One line of text for a sound (Data/subtitles.json) or from a script
    struct SubtitleCue {
        float At = 0.0f;                    // seconds after the sound started
        float Duration = 0.0f;              // 0 = by its length (SubtitleAutoDuration)
        std::string Text;                   // {@key} markup is expanded when shown
        std::string Speaker;                // "" = none
        bool Caption = false;               // a sound caption (shown with the Captions setting), not speech
    };
    float SubtitleAutoDuration(const std::string& text);   // 1.5 s at least, longer for long lines

    // A line on screen (or waiting: Delay > 0)
    struct SubtitleLine {
        uint32_t Id = 0;
        std::string Text, Speaker;          // expanded
        glm::vec3 Color{ 1.0f };            // sRGB; the speaker's from the file, or given
        bool HasColor = false;
        bool Caption = false;
        float Delay = 0.0f;                 // seconds before it shows
        float Age = 0.0f, Duration = 3.0f;  // shown for Duration seconds
        bool Spatial = false;               // from a 3D sound: Side tells where it is
        glm::vec3 Position{ 0.0f };
        int Side = 0;                       // -1 left, 1 right, 2 behind, 0 in front (or not spatial)
        std::string Sound;                  // the sound it came from ("" = a script's line)
        uint64_t Order = 0;                 // when it was shown (newest = largest)
    };

    // Subtitles and sound captions. Data/subtitles.json (optional, re-read when it changes):
    //   { "speakers": { "Sage": { "color": [0.6, 0.85, 1.0], "name": "{@npc.sage}" } },
    //     "sounds": { "Sounds/sage_hello.wav": [ { "at": 0, "text": "Welcome, traveller.", "speaker": "Sage" },
    //                                           { "at": 2.1, "text": "Mind the goblins.", "speaker": "Sage", "duration": 2 } ],
    //                 "Sounds/splash.wav": "[splash]",                     (a string = a caption)
    //                 "Sounds/door.wav": { "text": "[door creaks]", "caption": true } } }
    // Every sound that starts (AudioEngine::TakeStarted) with cues there queues them. A caption whose text is already on
    // screen is renewed instead of shown twice (footsteps), and 3D captions further away than the sound's reach aren't
    // shown at all. Scripts add lines with Show. Owned by the script engine; cleared when Play stops.
    class Subtitles {
    public:
        void SetAssetDir(const std::string& assetDir);   // loads the file now and again when it changes (Refresh)
        void Refresh();                                  // re-reads the file if it changed (checked twice a second by Update)
        const std::vector<SubtitleCue>* CuesFor(const std::string& sound) const;
        size_t SoundCount() const { return m_Sounds.size(); }

        void OnSound(const AudioStarted& s, const glm::vec3& listener);
        uint32_t Show(SubtitleLine line);                // Id, Order set here; returns the id
        bool Hide(uint32_t id);
        void Clear();
        void Update(float dt, const glm::vec3& listener, const glm::vec3& forward);

        const std::vector<SubtitleLine>& All() const { return m_Lines; }   // shown and waiting
        // What to draw: shown lines the settings allow, oldest first, the newest maxLines of them
        std::vector<SubtitleLine> Visible(const AccessibilitySettings& s, int maxLines = 3) const;

    private:
        struct Speaker { glm::vec3 Color{ 1.0f }; bool HasColor = false; std::string Name; };
        std::string m_Path;
        std::filesystem::file_time_type m_Stamp{};
        bool m_Exists = false;
        float m_CheckIn = 0.0f;
        std::map<std::string, std::vector<SubtitleCue>> m_Sounds;
        std::map<std::string, Speaker> m_Speakers;
        std::vector<SubtitleLine> m_Lines;
        uint32_t m_NextId = 1;
        uint64_t m_Order = 0;
        void Load();
    };

} // namespace Engine
