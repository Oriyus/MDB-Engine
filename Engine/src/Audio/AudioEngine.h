#pragma once
#include "Audio/AudioMix.h"
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace Engine {

    class Scene;

    // Effects on a whole bus, applied in this order after its sounds are mixed: a low-pass filter (muffle: under
    // water, behind a door), an echo (a delay fed back into itself) and a reverb (Freeverb: 8 combs and 4 all-passes
    // per channel). Wet 0 = that effect off. Run-time only: Play stopping clears them.
    struct AudioBusEffects {
        float LowPass = 0.0f;                       // cut-off in Hz; 0 = off
        float ReverbWet = 0.0f, ReverbRoom = 0.7f, ReverbDamping = 0.5f;   // room 0..1 = tail length, damping 0..1 = darker
        float EchoWet = 0.0f, EchoDelay = 0.3f, EchoDecay = 0.4f;          // delay in seconds (0.01..2), decay 0..0.95
        bool operator==(const AudioBusEffects&) const = default;
    };

    // The room sound at the listener (Reverb Zones, blended): what the reverb send plays now
    struct AudioReverb {
        float Wet = 0.0f, Room = 0.7f, Damping = 0.5f;
        float EchoWet = 0.0f, EchoDelay = 0.3f, EchoDecay = 0.4f;
        entt::entity Zone = entt::null;            // the zone with the most say (null: none)
        float Weight = 0.0f;                       // how much the zones cover the listener, 0..1
    };

    // Sound through miniaudio. Two kinds:
    //  - one-shots: Play / PlayAt, fire and forget (coin pickups, impacts). Cleaned up when done.
    //  - sources: one per entity with an AudioSourceComponent, kept in step with it by Update()
    //    (position, volume, pitch, bus). Started on appearance if PlayOnStart, or by PlaySource().
    // Clips are paths relative to the asset directory. Decoded audio is cached per file.
    // The listener is set by the app each frame (usually from the camera that is drawn).
    // Every sound plays on a bus (AudioMix.h): a miniaudio sound group with that bus's volume and mute,
    // under the master volume. Pause stops every bus but UI, so menu sounds still play.
    // If no audio device can be opened, everything here quietly does nothing (the mix is still kept).
    // Occlusion: with a query set (GameSession: a ray against the level), every playing 3D source is tested each Update
    // with three rays from the listener (to its centre and half a metre either side); the share blocked x the source's
    // Occlusion eases in (about 0.15 s) and makes it quieter (down to 35%) and duller (a low-pass from 20 kHz down to
    // 700 Hz per source). A 3D one-shot is tested once when it starts.
    // Reverb send: every 3D voice also feeds (after its occlusion filter, by AudioSourceComponent::Reverb x its bus's
    // volume) one shared reverb + echo that plays only the effect, set each Update from the Reverb Zones around the
    // listener (eased over about a quarter of a second).
    class AudioEngine {
    public:
        explicit AudioEngine(std::string assetDir);
        ~AudioEngine();
        AudioEngine(const AudioEngine&) = delete;
        AudioEngine& operator=(const AudioEngine&) = delete;

        bool IsReady() const;

        void Play(const std::string& clip, float volume = 1.0f, float pitch = 1.0f, AudioBus bus = AudioBus::SFX);
        void PlayAt(const std::string& clip, const glm::vec3& position, float volume = 1.0f, float pitch = 1.0f,
                    AudioBus bus = AudioBus::SFX);

        // Sync entity sources with the scene: create new ones, follow transforms and settings,
        // drop the ones whose entity or component is gone. Call every frame while playing.
        void Update(Scene& scene, float dt = 1.0f / 60.0f);
        void PlaySource(entt::entity e);        // (re)start from the beginning
        void StopSource(entt::entity e);
        bool IsSourcePlaying(entt::entity e) const;

        void StopAll();                         // every one-shot and source (call on Stop)
        void SetPaused(bool paused);            // freeze / resume everything but the UI bus (game pause)
        bool IsPaused() const;

        void SetListener(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up);

        void SetMasterVolume(float volume);     // 0..1
        float GetMasterVolume() const;
        void SetMasterMuted(bool muted);
        bool IsMasterMuted() const;
        void SetBusVolume(AudioBus bus, float volume);   // 0..1
        float GetBusVolume(AudioBus bus) const;
        void SetBusMuted(AudioBus bus, bool muted);
        bool IsBusMuted(AudioBus bus) const;

        // The whole mix at once (the player's settings). Revision() goes up with every change that differs,
        // so an app can tell when to save it.
        void SetMix(const AudioMix& mix);
        const AudioMix& GetMix() const;
        uint32_t Revision() const;

        // Bus effects (see AudioBusEffects); ClearEffects = all off (StopAll does it too)
        void SetBusEffects(AudioBus bus, const AudioBusEffects& fx);
        const AudioBusEffects& GetBusEffects(AudioBus bus) const;
        void ClearEffects();
        float BusLevel(AudioBus bus) const;     // the bus's output peak lately (0..1, more if it clips), for meters

        // true = something blocks the straight line between the two points
        using OcclusionQuery = std::function<bool(const glm::vec3& from, const glm::vec3& to)>;
        void SetOcclusionQuery(OcclusionQuery query);
        float SourceOcclusion(entt::entity e) const;   // how muffled that entity's source is now, 0..1

        const AudioReverb& CurrentReverb() const;  // the zones' room sound at the listener (as eased)
        float ReverbLevel() const;                 // the reverb send's output peak lately (0..1), for meters and tests

        uint32_t VoiceCount() const;            // sounds currently alive (one-shots + sources)
        uint32_t VoiceCount(AudioBus bus) const;

    private:
        struct Impl;                            // keeps miniaudio.h out of everything else
        std::unique_ptr<Impl> m_Impl;
    };

} // namespace Engine
