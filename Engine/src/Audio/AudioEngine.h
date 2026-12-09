#pragma once
#include "Audio/AudioMix.h"
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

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

    // One room sound heard now: a Reverb Zone that reaches the listener keeps a reverb of its own (up to
    // AudioEngine::kReverbSlots at once), fed by the share the zone has there, so two rooms sound like two rooms in a
    // doorway instead of one setting halfway between them
    struct AudioReverbSlot {
        entt::entity Zone = entt::null;            // null: free
        float Weight = 0.0f;                       // its share of the send (eased); its tail rings on after it falls
        float Wet = 0.0f, Room = 0.7f, Damping = 0.5f;
        float EchoWet = 0.0f, EchoDelay = 0.3f, EchoDecay = 0.4f;
        float Level = 0.0f;                        // its output's peak lately
    };

    // How a 3D source reaches the listener now. Around: the straight line is blocked and a way round one corner was found
    // (rays: a point both see), so it is heard from the corner's direction, as far away as the path is long, muffled by how
    // much the path bends instead of by the wall.
    // How a source is rendered binaurally (AudioMix::Hrtf): its direction in the listener's space (azimuth: 0 ahead,
    // + to the right; elevation: + up; degrees), each ear's delay (ms) and filter boost of the highs (alpha: 2 = +6 dB
    // facing the ear, 0.1 = shadowed), and the left / right output peaks of its binaural node
    struct AudioBinaural {
        bool On = false;
        float Azimuth = 0.0f, Elevation = 0.0f;
        float DelayLeft = 0.0f, DelayRight = 0.0f;
        float AlphaLeft = 1.0f, AlphaRight = 1.0f;
        float PeakLeft = 0.0f, PeakRight = 0.0f;
    };

    struct AudioSourcePath {
        bool Around = false;
        glm::vec3 Corner{ 0.0f };
        float Length = 0.0f;                       // listener -> corner -> source, metres
        float Direct = 0.0f;                       // share of the straight rays blocked, 0..1
        float Bend = 0.0f;                         // degrees the path turns at the corner
        glm::vec3 Heard{ 0.0f };                   // where the voice is placed (eased)
    };

    // What a vehicle's sounds follow (from the physics world: GameSession's VehicleQuery)
    struct AudioVehicleInput {
        float Rpm = 0.0f;                          // 0 = idle .. 1 = max rpm
        float Throttle = 0.0f;                     // 0..1
        float Skid = 0.0f;                         // 0..1: tyres sliding or spinning
    };

    // Music. A track is a file Assets/Music/<name>.json: { "bpm": 96, "beatsPerBar": 4, "volume": 1, "loop": true,
    // "layers": [ { "name": "pad", "sound": "Music/x_pad.wav", "volume": 1, "from": 0, "full": 0 }, ... ] }: layers
    // (stems of one length) start on the same sample and loop together; each plays by the intensity (0..1): silent below
    // "from", full from "full" (from = full = 0: always). Or a plain sound file = one layer (bpm 120). Changes can wait for
    // the next beat / bar / the end of the loop of what plays, so a new track or a stop lands on the music's time.
    enum class MusicSync : uint8_t { Now, Beat, Bar, End };
    struct MusicPlayOptions {
        float Fade = 1.0f;                         // seconds of cross-fade (0 = a cut)
        MusicSync Sync = MusicSync::Bar;
        float Volume = 1.0f;
        float Intensity = -1.0f;                   // >= 0: set at once (else it keeps the current one)
    };
    struct MusicLayerState { std::string Name; float Level = 0.0f, Target = 0.0f; };
    struct MusicState {
        bool Playing = false, Pending = false;     // Pending: waiting for its beat / bar
        std::string Track;
        double Time = 0.0;                         // seconds since it started (loops counted)
        float Length = 0.0f, Bpm = 120.0f;
        int BeatsPerBar = 4, Beat = 0, Bar = 0;    // counted from 0 since it started
        float Intensity = 0.0f, IntensityTarget = 0.0f;
        int Fading = 0;                            // tracks fading out
        std::vector<MusicLayerState> Layers;
    };
    struct MusicEvent { std::string Name, Track; int Bar = 0; };   // music_started / music_bar / music_ended

    // A sound that started (TakeStarted): what subtitles and sound captions follow. Recorded even without an audio device.
    struct AudioStarted {
        std::string Clip;                          // as asked for (Assets-relative)
        AudioBus Bus = AudioBus::SFX;
        bool Spatial = false;                      // 3D: at Position (an entity source: its place when it started)
        glm::vec3 Position{ 0.0f };
        float Reach = 40.0f;                       // its max distance (heard no further)
        entt::entity Entity = entt::null;          // a source (null: a one-shot)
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
    // listener (eased over about a quarter of a second): one reverb per zone heard (AudioReverbSlot).
    // Round corners: a blocked 3D source with Around looks for a way round one corner (AudioSourcePath) ten times a second.
    // Vehicles: an entity with a Vehicle with an EngineSound / SkidSound gets looping 3D voices that follow its rpm,
    // throttle and wheel slip (the VehicleQuery).
    class AudioEngine {
    public:
        static constexpr int kReverbSlots = 4;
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
        // Lip sync: how far an entity's source is into its clip (seconds; false when it isn't playing)
        bool SourceTime(entt::entity e, float& seconds) const;
        // A clip's samples, mixed to mono at `rate` Hz (the player's language first, as Play does). Works without an audio
        // device. False when it can't be read.
        bool DecodeMono(const std::string& clip, uint32_t rate, std::vector<float>& out) const;

        void StopAll(bool music = true);        // every one-shot and source (call on Stop); music = the music too
        // Freeze / resume everything but the UI bus (game pause). The music clock stands still meanwhile: beats, bars, fades
        // and starts scheduled on them carry on after the pause where they were.
        void SetPaused(bool paused);
        void SetTestPaused(bool paused);        // a second reason (scripts' test hook audio.simulate_pause): paused if either is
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

        const AudioReverb& CurrentReverb() const;  // the zones' room sound at the listener (as eased, blended into one)
        float ReverbLevel() const;                 // the reverbs' output peak lately (0..1), for meters and tests
        std::vector<AudioReverbSlot> ReverbSlots() const;   // the reverbs in use (Zone not null or still ringing)

        AudioSourcePath SourcePath(entt::entity e) const;
        bool Binaural(entt::entity e, AudioBinaural& out) const;     // false: no voice for that source
        // Files of at least this many bytes stream from disk instead of being decoded into memory (0 = never; default 2 MB)
        void SetStreamThreshold(uint64_t bytes);
        uint64_t StreamThreshold() const;
        static int StreamingVoices();                // voices reading from disk now
        bool SourceStreaming(entt::entity e) const;

        using VehicleQuery = std::function<bool(entt::entity, AudioVehicleInput&)>;   // false = not driving (silent)
        void SetVehicleQuery(VehicleQuery query);
        // A vehicle's engine voice: pitch and volume now, and the skid voice's volume (false: it has none)
        bool VehicleSound(entt::entity e, float& pitch, float& volume, float& skid) const;

        // Music (MusicState above). Playing the track already playing changes nothing but the volume / intensity.
        bool PlayMusic(const std::string& path, const MusicPlayOptions& options, std::string* error = nullptr);
        void StopMusic(float fade = 1.0f, MusicSync sync = MusicSync::Now);
        void SetMusicIntensity(float intensity, float seconds = 1.0f);   // layers follow over `seconds`
        bool SetMusicLayer(const std::string& layer, float volume, float seconds = 1.0f);   // x the intensity's say
        bool PlayStinger(const std::string& path, MusicSync sync, float volume = 1.0f, std::string* error = nullptr);
        MusicState GetMusicState() const;
        std::vector<MusicEvent> TakeMusicEvents();

        // Sounds started since the last call (one-shots, sources started), oldest first; at most 256 kept
        std::vector<AudioStarted> TakeStarted();
        glm::vec3 ListenerPosition() const;
        glm::vec3 ListenerForward() const;

        uint32_t VoiceCount() const;            // sounds currently alive (one-shots + sources)
        uint32_t VoiceCount(AudioBus bus) const;

    private:
        void ApplyPause(bool paused);
        struct Impl;                            // keeps miniaudio.h out of everything else
        std::unique_ptr<Impl> m_Impl;
    };

} // namespace Engine
