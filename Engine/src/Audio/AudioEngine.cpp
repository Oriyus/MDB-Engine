#include "Audio/AudioEngine.h"
#include "Core/Mounts.h"
#include "Runtime/Localization.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Core/Log.h"

// miniaudio's implementation lives in this file only. It pulls in <windows.h>.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define MA_NO_ENCODING
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>

namespace Engine {

    namespace {
        constexpr size_t kMaxOneShots = 64;   // beyond this, new one-shots are skipped

        AudioBus ValidBus(AudioBus b) { return (int)b < kAudioBusCount ? b : AudioBus::SFX; }
    }

    // Binaural rendering of one 3D voice (Brown & Duda 1998, "A structural model for binaural sound synthesis"):
    // a spherical head of radius 8.75 cm, per ear a delay (Woodworth's ITD) and a one-pole / one-zero head-shadow
    // filter by the angle between the source and the ear's axis (+6 dB of highs facing it, -20 dB at 150 degrees),
    // plus a gentle low-pass for sources behind (the pinna's shadow). The main thread writes the direction in the
    // listener's space (x right, y up, z back); the audio thread glides the delays and swaps filter coefficients per block.
    struct HrtfNode {
        ma_node_base Base{};                  // first: miniaudio treats the node as its base
        std::atomic<float> X{ 0.0f }, Y{ 0.0f }, Z{ -1.0f };
        std::atomic<bool> On{ false };
        std::atomic<float> PeakL{ 0.0f }, PeakR{ 0.0f };
        uint32_t Rate = 48000;
        float Delay[2] = { 0.0f, 0.0f };      // samples, gliding to the target
        float X1[2] = { 0.0f, 0.0f }, Y1[2] = { 0.0f, 0.0f }, Back[2] = { 0.0f, 0.0f };
        std::vector<float> Line;              // the mono input, a ring of kHrtfLine samples
        size_t Pos = 0;
    };
    constexpr size_t kHrtfLine = 256;
    constexpr float kHeadRadius = 0.0875f, kSoundSpeed = 343.0f;

    // The per-ear values for a direction d (unit, listener space): delay in seconds and the shadow filter's alpha
    void HrtfEar(const glm::vec3& d, int ear, float& delay, float& alpha, float* gain = nullptr) {
        const float c = std::clamp(ear == 0 ? -d.x : d.x, -1.0f, 1.0f);
        const float theta = std::acos(c);    // from the ear's axis
        const float ac = kHeadRadius / kSoundSpeed;
        delay = theta < 1.5707963f ? ac * (1.0f - c) : ac * (theta - 1.5707963f + 1.0f);
        const float amin = 0.1f;
        alpha = (1.0f + amin * 0.5f) + (1.0f - amin * 0.5f) * std::cos(theta * (180.0f / 150.0f));
        if (gain) *gain = 1.0f + 0.3f * c;   // a broadband level difference too (+-3 dB): the shadow alone only moves the highs
    }

    void HrtfProcess(ma_node* node, const float** in, ma_uint32* inCount, float** out, ma_uint32* outCount) {
        HrtfNode* h = reinterpret_cast<HrtfNode*>(node);
        const ma_uint32 frames = std::min(*inCount, *outCount);
        *outCount = frames;
        const float* src = in[0];
        float* dst = out[0];
        float pl = h->PeakL.load(std::memory_order_relaxed) * 0.97f, pr = h->PeakR.load(std::memory_order_relaxed) * 0.97f;
        if (!h->On.load(std::memory_order_relaxed)) {
            for (ma_uint32 i = 0; i < frames; i++) {
                dst[i * 2] = src[i * 2]; dst[i * 2 + 1] = src[i * 2 + 1];
                pl = std::max(pl, std::fabs(src[i * 2])); pr = std::max(pr, std::fabs(src[i * 2 + 1]));
            }
            h->PeakL.store(pl, std::memory_order_relaxed); h->PeakR.store(pr, std::memory_order_relaxed);
            return;
        }
        glm::vec3 d(h->X.load(std::memory_order_relaxed), h->Y.load(std::memory_order_relaxed), h->Z.load(std::memory_order_relaxed));
        const float len = glm::length(d);
        d = len > 1e-5f ? d / len : glm::vec3(0.0f, 0.0f, -1.0f);
        const float fs = (float)h->Rate;
        const float k = fs / (kSoundSpeed / kHeadRadius);          // bilinear transform of (1 + a s / 2w0) / (1 + s / 2w0)
        float b0[2], b1[2], a1[2], target[2], gain[2];
        for (int e = 0; e < 2; e++) {
            float delay, alpha;
            HrtfEar(d, e, delay, alpha, &gain[e]);
            target[e] = std::min(delay * fs, (float)kHrtfLine - 2.0f);
            b0[e] = (1.0f + alpha * k) / (1.0f + k);
            b1[e] = (1.0f - alpha * k) / (1.0f + k);
            a1[e] = (1.0f - k) / (1.0f + k);
        }
        const float back = std::clamp(d.z, 0.0f, 1.0f) * 0.45f;    // behind: some of the highs go
        const float lp = 1.0f - std::exp(-2.0f * 3.14159265f * 4500.0f / fs);
        for (ma_uint32 i = 0; i < frames; i++) {
            const float m = 0.5f * (src[i * 2] + src[i * 2 + 1]);
            h->Line[h->Pos] = m;
            for (int e = 0; e < 2; e++) {
                h->Delay[e] += std::clamp(target[e] - h->Delay[e], -0.25f, 0.25f);   // glide: no clicks when it turns
                const float rp = (float)h->Pos - h->Delay[e] + (float)kHrtfLine;
                const size_t i0 = (size_t)rp % kHrtfLine, i1 = (i0 + kHrtfLine - 1) % kHrtfLine;
                const float f = rp - std::floor(rp);
                const float x = h->Line[i0] * (1.0f - f) + h->Line[i1] * f;
                float y = b0[e] * x + b1[e] * h->X1[e] - a1[e] * h->Y1[e];
                h->X1[e] = x; h->Y1[e] = y;
                h->Back[e] += lp * (y - h->Back[e]);
                y += (h->Back[e] - y) * back;
                dst[i * 2 + e] = y * gain[e];
            }
            pl = std::max(pl, std::fabs(dst[i * 2])); pr = std::max(pr, std::fabs(dst[i * 2 + 1]));
            h->Pos = (h->Pos + 1) % kHrtfLine;
        }
        h->PeakL.store(pl, std::memory_order_relaxed); h->PeakR.store(pr, std::memory_order_relaxed);
    }
    ma_node_vtable g_HrtfVtable = { HrtfProcess, nullptr, 1, 1, MA_NODE_FLAG_CONTINUOUS_PROCESSING };

    std::atomic<int> g_Streaming{ 0 };        // voices streaming from disk now

    // A ma_sound must not move after init, so every voice lives on the heap. A 3D voice plays through its own low-pass
    // node (occlusion) into its bus.
    struct Voice {
        ma_sound Sound{};
        ma_lpf_node Lpf{};
        ma_splitter_node Split{};             // 3D voices: after the filter, one output to the bus and one to the reverb send
        HrtfNode Hrtf;                        // 3D voices (stereo output): sound -> binaural -> low-pass
        bool Initialized = false, LpfReady = false, SplitReady = false, HrtfReady = false;
        bool Streamed = false;                // read from disk while playing (a long file), not decoded into memory
        bool HasWorld = false;                // World holds where a 3D one-shot is (re-placed every frame for binaural)
        glm::vec3 World{ 0.0f };
        float Send = 1.0f;                    // the source's reverb amount
        float SendSet = -1.0f;                // what the splitter's send output is set to
        AudioBus Bus = AudioBus::SFX;
        float Cutoff = 0.0f;                  // what Lpf is set to
        float Occlusion = 0.0f;               // eased share blocked x strength
        AudioSourcePath Path;                 // the way it is heard (round a corner or straight)
        glm::vec3 HeardOffset{ 0.0f };        // eased: where it is heard minus where it is
        ma_uint64 StartAt = 0;                // a stinger: when it was scheduled to start (moved by a pause)
        float Probe = 0.0f;                   // seconds to the next search for a way round
        ~Voice() {
            if (Initialized) ma_sound_uninit(&Sound);
            if (HrtfReady) ma_node_uninit(&Hrtf.Base, nullptr);
            if (Streamed) g_Streaming--;
            if (LpfReady) ma_lpf_node_uninit(&Lpf, nullptr);
            if (SplitReady) ma_splitter_node_uninit(&Split, nullptr);
        }
    };

    constexpr float kOpenCutoff = 20000.0f, kClosedCutoff = 700.0f, kClosedGain = 0.35f;
    float OcclusionCutoff(float occ) { return std::exp(std::log(kOpenCutoff) + (std::log(kClosedCutoff) - std::log(kOpenCutoff)) * occ); }

    // The DSP of one bus (AudioBusEffects), run on the audio thread by a custom miniaudio node. The main thread writes
    // Wanted under M; the audio thread picks it up when Version changes (try_lock: never waits).
    struct BusFx {
        std::mutex M;
        AudioBusEffects Wanted;
        std::atomic<uint32_t> Version{ 1 };
        std::atomic<float> Peak{ 0.0f };
        uint32_t Seen = 0, Channels = 2, Rate = 48000;
        AudioBusEffects P;
        // low-pass: a 2nd-order Butterworth biquad per channel (transposed direct form II)
        float B0 = 1, B1 = 0, B2 = 0, A1 = 0, A2 = 0;
        std::vector<float> Z1, Z2;
        // echo: a delay line per channel, up to 2 s
        std::vector<float> Echo;              // interleaved
        size_t EchoMax = 0, EchoLen = 1, EchoPos = 0;
        // reverb: Freeverb, its tuning at 44.1 kHz scaled to the rate; channel c's lines are 23 x c samples longer
        struct Line { std::vector<float> Buf; size_t Pos = 0; float Store = 0.0f; };
        std::vector<std::array<Line, 8>> Combs;
        std::vector<std::array<Line, 4>> Passes;
        bool ReverbClear = true;              // lines are silent (cleared when the reverb turns off)
        bool WetOnly = false;                 // the reverb send: plays only what the effects add (the dry sound is the bus's)
        std::vector<float> Dry;               // WetOnly: the input, taken away at the end

        void Init(uint32_t channels, uint32_t rate) {
            Channels = std::max<uint32_t>(channels, 1);
            Rate = std::max<uint32_t>(rate, 8000);
            Z1.assign(Channels, 0.0f);
            Z2.assign(Channels, 0.0f);
            EchoMax = (size_t)Rate * 2;
            Echo.assign(EchoMax * Channels, 0.0f);
            static const int kComb[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
            static const int kPass[4] = { 556, 441, 341, 225 };
            const double s = Rate / 44100.0;
            Combs.resize(Channels);
            Passes.resize(Channels);
            for (uint32_t c = 0; c < Channels; c++) {
                for (int k = 0; k < 8; k++) Combs[c][k].Buf.assign((size_t)((kComb[k] + 23 * c) * s) + 1, 0.0f);
                for (int k = 0; k < 4; k++) Passes[c][k].Buf.assign((size_t)((kPass[k] + 23 * c) * s) + 1, 0.0f);
            }
        }

        void Take() {
            if (Version.load(std::memory_order_acquire) == Seen) return;
            std::unique_lock<std::mutex> lock(M, std::try_to_lock);
            if (!lock.owns_lock()) return;
            const AudioBusEffects old = P;
            P = Wanted;
            Seen = Version.load();
            lock.unlock();
            if (P.LowPass > 0.0f && P.LowPass != old.LowPass) {
                const double f = std::clamp((double)P.LowPass, 20.0, Rate * 0.45);
                const double w = 2.0 * 3.14159265358979 * f / Rate, cw = std::cos(w), alpha = std::sin(w) / (2.0 * 0.70710678);
                const double a0 = 1.0 + alpha;
                B0 = (float)((1.0 - cw) / 2.0 / a0); B1 = (float)((1.0 - cw) / a0); B2 = B0;
                A1 = (float)(-2.0 * cw / a0); A2 = (float)((1.0 - alpha) / a0);
                if (old.LowPass <= 0.0f) { std::fill(Z1.begin(), Z1.end(), 0.0f); std::fill(Z2.begin(), Z2.end(), 0.0f); }
            }
            const size_t len = std::clamp<size_t>((size_t)(P.EchoDelay * Rate), 1, EchoMax);
            if (len != EchoLen || (P.EchoWet > 0.0f && old.EchoWet <= 0.0f)) {
                EchoLen = len;
                EchoPos = 0;
                std::fill(Echo.begin(), Echo.end(), 0.0f);
            }
        }

        void Process(const float* in, float* out, uint32_t frames) {
            Take();
            const uint32_t C = Channels;
            if (WetOnly) {
                if (Dry.size() < (size_t)frames * C) Dry.resize((size_t)frames * C);
                std::copy(in, in + (size_t)frames * C, Dry.begin());
            }
            if (in != out) std::copy(in, in + (size_t)frames * C, out);
            if (P.LowPass > 0.0f)
                for (uint32_t i = 0; i < frames; i++)
                    for (uint32_t c = 0; c < C; c++) {
                        float& x = out[i * C + c];
                        const float y = B0 * x + Z1[c];
                        Z1[c] = B1 * x - A1 * y + Z2[c];
                        Z2[c] = B2 * x - A2 * y;
                        x = y;
                    }
            if (P.EchoWet > 0.0f) {
                const float decay = std::clamp(P.EchoDecay, 0.0f, 0.95f), wet = P.EchoWet;
                for (uint32_t i = 0; i < frames; i++) {
                    for (uint32_t c = 0; c < C; c++) {
                        float& d = Echo[EchoPos * C + c];
                        const float x = out[i * C + c], delayed = d;
                        d = x + delayed * decay;
                        out[i * C + c] = x + delayed * wet;
                    }
                    if (++EchoPos >= EchoLen) EchoPos = 0;
                }
            }
            if (P.ReverbWet > 0.0f) {
                ReverbClear = false;
                const float feedback = std::clamp(P.ReverbRoom, 0.0f, 1.0f) * 0.28f + 0.7f;
                const float damp = std::clamp(P.ReverbDamping, 0.0f, 1.0f) * 0.4f, wet = P.ReverbWet * 3.0f;
                for (uint32_t i = 0; i < frames; i++) {
                    float mono = 0.0f;
                    for (uint32_t c = 0; c < C; c++) mono += out[i * C + c];
                    mono *= 0.015f / (float)C;
                    for (uint32_t c = 0; c < C; c++) {
                        float acc = 0.0f;
                        for (Line& l : Combs[c]) {
                            const float y = l.Buf[l.Pos];
                            l.Store = y * (1.0f - damp) + l.Store * damp;
                            l.Buf[l.Pos] = mono + l.Store * feedback;
                            if (++l.Pos >= l.Buf.size()) l.Pos = 0;
                            acc += y;
                        }
                        for (Line& l : Passes[c]) {
                            const float b = l.Buf[l.Pos];
                            l.Buf[l.Pos] = acc + b * 0.5f;
                            if (++l.Pos >= l.Buf.size()) l.Pos = 0;
                            acc = b - acc;
                        }
                        out[i * C + c] += acc * wet;
                    }
                }
            }
            else if (!ReverbClear) {                 // turned off: no old tail when it comes back
                for (auto& lines : Combs) for (Line& l : lines) { std::fill(l.Buf.begin(), l.Buf.end(), 0.0f); l.Store = 0.0f; }
                for (auto& lines : Passes) for (Line& l : lines) std::fill(l.Buf.begin(), l.Buf.end(), 0.0f);
                ReverbClear = true;
            }
            if (WetOnly) for (size_t i = 0, n = (size_t)frames * C; i < n; i++) out[i] -= Dry[i];
            float peak = 0.0f;
            for (size_t i = 0, n = (size_t)frames * C; i < n; i++) peak = std::max(peak, std::fabs(out[i]));
            // the meter falls by half every ~0.1 s between louder blocks
            const float fall = std::pow(0.5f, (float)frames / (Rate * 0.1f));
            Peak.store(std::max(peak, Peak.load(std::memory_order_relaxed) * fall), std::memory_order_relaxed);
        }
    };

    struct FxNode {
        ma_node_base Base;                    // first: miniaudio treats the node as its base
        BusFx* Fx = nullptr;
    };

    void FxNodeProcess(ma_node* node, const float** in, ma_uint32* inCount, float** out, ma_uint32* outCount) {
        FxNode* n = reinterpret_cast<FxNode*>(node);
        const ma_uint32 frames = std::min(*inCount, *outCount);
        n->Fx->Process(in[0], out[0], frames);
        *outCount = frames;
    }

    ma_node_vtable g_FxVtable = { FxNodeProcess, nullptr, 1, 1, MA_NODE_FLAG_CONTINUOUS_PROCESSING };

    // One reverb of the send: the WetOnly effect node fed by output `i` of the send splitter (volume = Weight)
    struct ReverbSlot {
        FxNode Node{};
        BusFx Fx;
        entt::entity Zone = entt::null;
        float Weight = 0.0f, Target = 0.0f, Idle = 0.0f;
        AudioBusEffects Want, Set;            // the zone's settings, what Fx was last given
        bool Ready = false;
    };

    // Music (AudioEngine.h). Times in the engine's PCM frames (ma_engine_get_time_in_pcm_frames).
    struct MusicLayerDef { std::string Name, Sound; float Volume = 1.0f, From = 0.0f, Full = 0.0f; };
    struct MusicTrackDef {
        std::string Path;
        float Bpm = 120.0f, Volume = 1.0f;
        int BeatsPerBar = 4;
        bool Loop = true;
        std::vector<MusicLayerDef> Layers;
    };
    struct MusicTrack {
        MusicTrackDef Def;
        std::vector<std::unique_ptr<Voice>> Voices;   // per layer (null: failed to load)
        std::vector<float> Level, Override;           // eased level per layer; layer() volume (1)
        ma_uint64 StartAt = 0;
        float Volume = 1.0f;
        ma_uint64 FadeAt = 0, FadeLen = 0;            // gain = From -> To over [FadeAt, FadeAt + FadeLen]
        float FadeFrom = 0.0f, FadeTo = 1.0f;
        bool Started = false, Stopping = false, Ended = false;
        double Length = 0.0, LastCursor = 0.0;        // one loop, seconds; the cursor last seen
        int Loops = 0, LastBar = -1;
        float Gain(ma_uint64 now) const {
            if (now <= FadeAt) return FadeFrom;
            if (FadeLen == 0 || now >= FadeAt + FadeLen) return FadeTo;
            return FadeFrom + (FadeTo - FadeFrom) * (float)((double)(now - FadeAt) / (double)FadeLen);
        }
        Voice* Lead() const { for (const auto& v : Voices) if (v) return v.get(); return nullptr; }
        double Time() const { return Loops * Length + LastCursor; }
        // The time now, from the lead voice's cursor (Time() is as of the last Update: a long frame leaves it behind)
        double LiveTime() const {
            float cur = 0.0f;
            if (Voice* lead = Lead(); lead && ma_sound_get_cursor_in_seconds(&lead->Sound, &cur) == MA_SUCCESS)
                return (Loops + (cur + 0.5 * Length < LastCursor ? 1 : 0)) * Length + cur;
            return Time();
        }
    };

    float MusicLayerWeight(const MusicLayerDef& l, float intensity) {
        if (l.Full <= l.From) return intensity >= l.From ? 1.0f : 0.0f;
        return std::clamp((intensity - l.From) / (l.Full - l.From), 0.0f, 1.0f);
    }

    // Vehicle sounds: an engine loop and a tyre loop per Vehicle that has them
    struct VehicleVoices {
        std::unique_ptr<Voice> Engine, Skid;
        std::string EngineClip, SkidClip;
        float Throttle = 0.0f, Pitch = -1.0f, SkidLevel = 0.0f, Volume = 0.0f, SkidVolume = 0.0f;
    };

    struct Source {
        std::unique_ptr<Voice> V;
        std::string Clip;                     // what V was made from (recreate when it changes)
        AudioBus Bus = AudioBus::SFX;         // the group V plays in (a sound can't change group: recreate)
    };

    struct AudioEngine::Impl {
        std::string AssetDir;
        ma_engine Engine{};
        ma_sound_group Groups[kAudioBusCount]{};   // one per bus, into its effect node, into the engine's endpoint
        FxNode FxNodes[kAudioBusCount]{};
        BusFx Fx[kAudioBusCount];
        AudioBusEffects Effects[kAudioBusCount];    // what was asked (main thread)
        bool GroupsReady = false, FxReady = false;
        // The reverb send: every 3D voice's send output -> SendIn (a splitter, one output per slot, volume = the slot's
        // weight) -> each slot's wet-only reverb + echo -> the endpoint (under the master volume)
        ma_splitter_node SendIn{};
        ReverbSlot Slots[AudioEngine::kReverbSlots];
        bool SendReady = false;
        AudioReverb Reverb;                         // the zones at the listener, eased and blended (for scripts / the editor)
        OcclusionQuery Occlude;
        VehicleQuery VehicleQ;
        std::unordered_map<entt::entity, VehicleVoices> Vehicles;
        // music
        std::unique_ptr<MusicTrack> Music;
        std::vector<std::unique_ptr<MusicTrack>> MusicFading;
        float Intensity = 0.0f, IntensityTarget = 0.0f, IntensityRate = 0.0f;   // rate: per second (0 = at once)
        float LayerFade = 1.0f;                     // seconds a layer takes to come in or go
        std::vector<MusicEvent> MusicEvents;
        glm::vec3 Listener{ 0.0f };
        glm::vec3 ListenerFwd{ 0.0f, 0.0f, -1.0f };
        std::vector<AudioStarted> Started;                 // TakeStarted
        void NoteStart(const std::string& clip, AudioBus bus, bool spatial, const glm::vec3& pos, float reach, entt::entity e) {
            if (Started.size() >= 256) Started.erase(Started.begin());
            Started.push_back({ clip, bus, spatial, pos, reach, e });
        }
        bool Ready = false;
        bool Paused = false;
        bool AppPaused = false, TestPaused = false; // SetPaused (the app) / SetTestPaused (scripts' audio.simulate_pause): either pauses
        ma_uint64 PauseAt = 0;                      // engine time the pause began: the music clock stands there while paused
        AudioMix Mix;
        uint32_t Revision = 0;

        std::vector<std::unique_ptr<Voice>> OneShots;
        std::unordered_map<entt::entity, Source> Sources;
        std::unordered_set<entt::entity> PendingPlay;     // PlaySource before the source exists
        std::unordered_set<std::string> Missing;          // clips that failed to load: warn once

        // Whether the line from the listener to `pos` is blocked: 0..1 (three rays: centre, half a metre either side)
        float Blocked(const glm::vec3& pos) const {
            if (!Occlude) return 0.0f;
            const glm::vec3 d = pos - Listener;
            const float len = glm::length(d);
            if (len < 0.5f) return 0.0f;
            const glm::vec3 dir = d / len;
            glm::vec3 side = glm::cross(dir, glm::vec3(0, 1, 0));
            side = glm::length(side) < 1e-3f ? glm::vec3(1, 0, 0) : glm::normalize(side);
            const glm::vec3 end = pos - dir * 0.3f;               // stop short: a source on a wall isn't behind it
            int hits = 0;
            if (Occlude(Listener, end)) hits++;
            if (Occlude(Listener, end + side * 0.5f)) hits++;
            if (Occlude(Listener, end - side * 0.5f)) hits++;
            return hits / 3.0f;
        }

        // The voice's filter and the volume it plays at for this much occlusion
        void SetOcclusion(Voice& v, float occ) {
            v.Occlusion = occ;
            if (!v.LpfReady) return;
            const float cutoff = OcclusionCutoff(occ);
            if (std::fabs(cutoff - v.Cutoff) < v.Cutoff * 0.02f) return;
            v.Cutoff = cutoff;
            const ma_lpf_node_config c = ma_lpf_node_config_init(ma_engine_get_channels(&Engine), ma_engine_get_sample_rate(&Engine),
                std::min<double>(cutoff, ma_engine_get_sample_rate(&Engine) * 0.45), 2);
            ma_lpf_node_reinit(&c.lpf, &v.Lpf);
        }

        std::unique_ptr<Voice> Load(const std::string& clip, bool spatial, AudioBus bus) {
            if (!Ready || clip.empty() || Missing.count(clip)) return nullptr;
            bus = ValidBus(bus);
            auto v = std::make_unique<Voice>();
            v->Bus = bus;
            const std::string path = Mounts::File(AssetDir, Localization::Get().AssetPath(clip));   // a voice line in the player's language
            // Long files (music, ambience, voice-overs) stream from disk instead of being decoded into memory
            bool stream = false;
            if (StreamBytes > 0) {
                std::error_code ec;
                const auto size = std::filesystem::file_size(std::filesystem::u8path(path), ec);
                stream = !ec && size >= StreamBytes;
            }
            const ma_uint32 flags = (stream ? MA_SOUND_FLAG_STREAM : MA_SOUND_FLAG_DECODE) | (spatial ? 0 : MA_SOUND_FLAG_NO_SPATIALIZATION);
            if (ma_sound_init_from_file(&Engine, path.c_str(), flags, &Groups[(int)bus], nullptr, &v->Sound) != MA_SUCCESS) {
                if (Missing.insert(clip).second) ENGINE_WARN("Audio: can't load '{}'", path);
                return nullptr;
            }
            v->Initialized = true;
            if (stream) { v->Streamed = true; g_Streaming++; }
            if (spatial) {                                       // sound -> low-pass (occlusion) -> bus
                v->Cutoff = std::min(kOpenCutoff, ma_engine_get_sample_rate(&Engine) * 0.45f);
                const ma_lpf_node_config c = ma_lpf_node_config_init(ma_engine_get_channels(&Engine), ma_engine_get_sample_rate(&Engine), v->Cutoff, 2);
                if (ma_lpf_node_init(ma_engine_get_node_graph(&Engine), &c, nullptr, &v->Lpf) == MA_SUCCESS) {
                    v->LpfReady = true;
                    ma_node_attach_output_bus(&v->Lpf, 0, &Groups[(int)bus], 0);
                    ma_node_attach_output_bus(&v->Sound, 0, &v->Lpf, 0);
                    // sound -> binaural (stereo endpoints only; passes through while it is off) -> low-pass
                    if (ma_engine_get_channels(&Engine) == 2) {
                        const ma_uint32 ch = 2;
                        ma_node_config hc = ma_node_config_init();
                        hc.vtable = &g_HrtfVtable;
                        hc.pInputChannels = &ch;
                        hc.pOutputChannels = &ch;
                        v->Hrtf.Rate = ma_engine_get_sample_rate(&Engine);
                        v->Hrtf.Line.assign(kHrtfLine, 0.0f);
                        if (ma_node_init(ma_engine_get_node_graph(&Engine), &hc, nullptr, &v->Hrtf.Base) == MA_SUCCESS) {
                            v->HrtfReady = true;
                            ma_node_attach_output_bus(&v->Hrtf.Base, 0, &v->Lpf, 0);
                            ma_node_attach_output_bus(&v->Sound, 0, &v->Hrtf.Base, 0);
                        }
                    }
                    // ... -> splitter: output 0 to the bus, output 1 to the reverb send (volume = the send amount)
                    if (SendReady) {
                        const ma_splitter_node_config sc = ma_splitter_node_config_init(ma_engine_get_channels(&Engine));
                        if (ma_splitter_node_init(ma_engine_get_node_graph(&Engine), &sc, nullptr, &v->Split) == MA_SUCCESS) {
                            v->SplitReady = true;
                            ma_node_attach_output_bus(&v->Split, 0, &Groups[(int)bus], 0);
                            ma_node_attach_output_bus(&v->Split, 1, &SendIn, 0);
                            ma_node_attach_output_bus(&v->Lpf, 0, &v->Split, 0);
                            SetSend(*v, 1.0f);
                        }
                    }
                }
            }
            return v;
        }

        // The splitter's send output: the source's amount x its bus's volume (muted = 0), so the bus faders reach the reverb
        void SetSend(Voice& v, float amount) {
            v.Send = std::clamp(amount, 0.0f, 1.0f);
            if (!v.SplitReady) return;
            const int b = (int)v.Bus;
            const float gain = v.Send * (Mix.Muted[b] ? 0.0f : Mix.Volume[b]);
            if (gain == v.SendSet) return;
            v.SendSet = gain;
            ma_node_set_output_bus_volume(&v.Split, 1, gain);
        }

        // The Reverb Zones at the listener: each zone's weight (1 inside its box, fading to 0 over its blend distance
        // outside), smallest zone first, each taking its share of what the smaller ones left; the settings blend by share,
        // the wet by the total, the echo delay is the leading zone's (a moving delay would smear). Eased with 1 - exp(-4 dt).
        void UpdateReverb(Scene& scene, float dt) {
            struct Hit { float Volume, W; const ReverbZoneComponent* Z; entt::entity E; float Share = 0.0f; };
            std::vector<Hit> hits;
            for (auto [e, z] : scene.Registry().view<ReverbZoneComponent>().each()) {
                const glm::mat4 m = scene.GetWorldMatrix(e);
                const glm::vec3 half = z.Size * 0.5f;
                const glm::vec3 local = glm::vec3(glm::inverse(m) * glm::vec4(Listener, 1.0f));
                const glm::vec3 closest = glm::clamp(local, -half, half);
                const float d = glm::length(glm::vec3(m * glm::vec4(closest, 1.0f)) - Listener);
                float w = d <= 1e-4f ? 1.0f : (z.BlendDistance > 0.0f ? 1.0f - d / z.BlendDistance : 0.0f);
                if (w <= 0.0f) continue;
                const glm::vec3 axes(glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])));
                const glm::vec3 size = z.Size * axes;
                hits.push_back({ size.x * size.y * size.z, std::min(w, 1.0f), &z, e });
            }
            std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.Volume < b.Volume; });
            AudioReverb t;
            float left = 1.0f, best = 0.0f, room = 0.0f, damping = 0.0f;
            for (Hit& h : hits) {
                const float share = h.W * left;
                h.Share = share;
                left -= share;
                t.Wet += share * h.Z->Wet;
                t.EchoWet += share * h.Z->EchoWet;
                room += share * h.Z->Room;
                damping += share * h.Z->Damping;
                if (share > best) { best = share; t.Zone = h.E; t.EchoDelay = h.Z->EchoDelay; t.EchoDecay = h.Z->EchoDecay; }
            }
            t.Weight = 1.0f - left;
            if (t.Weight > 0.0f) { t.Room = room / t.Weight; t.Damping = damping / t.Weight; }
            else { t.Room = Reverb.Room; t.Damping = Reverb.Damping; t.EchoDelay = Reverb.EchoDelay; t.EchoDecay = Reverb.EchoDecay; }
            const float k = dt > 0.0f ? 1.0f - std::exp(-dt * 4.0f) : 1.0f;
            auto ease = [k](float& v, float to) { v += (to - v) * k; if (std::fabs(to - v) < 1e-4f) v = to; };
            ease(Reverb.Wet, t.Wet);
            ease(Reverb.Room, t.Room);
            ease(Reverb.Damping, t.Damping);
            ease(Reverb.EchoWet, t.EchoWet);
            ease(Reverb.EchoDecay, t.EchoDecay);
            ease(Reverb.Weight, t.Weight);
            Reverb.EchoDelay = t.EchoDelay;
            Reverb.Zone = t.Zone;

            // One reverb per zone heard: a zone keeps its slot; a new one takes a free slot (silent, or the quietest of
            // those no zone wants any more). Each slot's input = the zone's share, its settings = the zone's own.
            for (ReverbSlot& s : Slots) s.Target = 0.0f;
            std::vector<const Hit*> order;
            for (const Hit& h : hits) order.push_back(&h);
            std::stable_sort(order.begin(), order.end(), [&](const Hit* a, const Hit* b) { return a->Share > b->Share; });
            if (order.size() > (size_t)AudioEngine::kReverbSlots) order.resize(AudioEngine::kReverbSlots);
            auto settingsOf = [](const ReverbZoneComponent& z) {
                AudioBusEffects fx;
                fx.ReverbWet = std::clamp(z.Wet, 0.0f, 1.0f); fx.ReverbRoom = std::clamp(z.Room, 0.0f, 1.0f);
                fx.ReverbDamping = std::clamp(z.Damping, 0.0f, 1.0f);
                fx.EchoWet = std::clamp(z.EchoWet, 0.0f, 1.0f); fx.EchoDelay = std::clamp(z.EchoDelay, 0.01f, 2.0f);
                fx.EchoDecay = std::clamp(z.EchoDecay, 0.0f, 0.95f);
                return fx;
            };
            std::vector<const Hit*> unplaced;
            for (const Hit* h : order) {
                if (h->Share <= 1e-4f) continue;
                ReverbSlot* s = nullptr;
                for (ReverbSlot& x : Slots) if (x.Zone == h->E) s = &x;
                if (!s) { unplaced.push_back(h); continue; }
                s->Target = h->Share;
                s->Want = settingsOf(*h->Z);
            }
            for (const Hit* h : unplaced) {
                ReverbSlot* best = nullptr;
                for (ReverbSlot& x : Slots) {
                    if (x.Target > 0.0f) continue;
                    if (!best || (x.Zone == entt::null) > (best->Zone == entt::null) ||
                        ((x.Zone == entt::null) == (best->Zone == entt::null) && x.Weight < best->Weight)) best = &x;
                }
                if (!best) break;
                best->Zone = h->E;
                best->Target = h->Share;
                best->Want = settingsOf(*h->Z);
                best->Idle = 0.0f;
            }
            for (int i = 0; i < AudioEngine::kReverbSlots; i++) {
                ReverbSlot& s = Slots[i];
                ease(s.Weight, s.Target);
                if (s.Target <= 0.0f && s.Weight < 1e-3f && s.Zone != entt::null) {
                    s.Idle += std::max(dt, 0.0f);
                    if (s.Idle > 4.0f) { s.Zone = entt::null; s.Weight = 0.0f; s.Want = AudioBusEffects{}; }   // rung out: off
                }
                else s.Idle = 0.0f;
                ApplySlot(i);
            }
        }

        void ApplySlot(int i) {
            ReverbSlot& s = Slots[i];
            if (!s.Ready) return;
            ma_node_set_output_bus_volume(&SendIn, (ma_uint32)i, s.Weight);
            if (s.Want == s.Set) return;
            s.Set = s.Want;
            std::lock_guard<std::mutex> lock(s.Fx.M);
            s.Fx.Wanted = s.Want;
            s.Fx.Version.fetch_add(1, std::memory_order_release);
        }

        void ResetSlots() {
            for (int i = 0; i < AudioEngine::kReverbSlots; i++) {
                Slots[i].Zone = entt::null;
                Slots[i].Weight = Slots[i].Target = Slots[i].Idle = 0.0f;
                Slots[i].Want = AudioBusEffects{};   // wet 0 clears the lines: no old tail
                ApplySlot(i);
            }
        }

        // ---- round corners
        // A way from the listener to `pos` round one corner: candidate points on rings round the listener, the source and
        // the middle (1.5 .. 8 m, 16 directions), shortest path first; the first that both ends see wins. The corner found
        // last time is tried first (a little favoured), so the voice doesn't hop between equal ways.
        bool FindWay(const glm::vec3& pos, float reach, AudioSourcePath& path) const {
            const glm::vec3 L = Listener;
            const float direct = glm::length(pos - L);
            struct Cand { float Len; glm::vec3 P; };
            std::vector<Cand> cands;
            cands.reserve(200);
            auto add = [&](const glm::vec3& c, float favour) {
                const float len = glm::length(c - L) + glm::length(pos - c);
                if (len > reach || len > direct * 2.5f + 8.0f) return;
                cands.push_back({ len * favour, c });
            };
            if (path.Around) add(path.Corner, 0.97f);
            const glm::vec3 centres[3] = { L, pos, (L + pos) * 0.5f };
            static const float kRadii[4] = { 1.5f, 3.0f, 5.0f, 8.0f };
            for (const glm::vec3& c : centres)
                for (float r : kRadii)
                    for (int k = 0; k < 16; k++) {
                        const float a = k * (6.2831853f / 16.0f) + r * 0.37f;   // rings turned apart
                        add(c + glm::vec3(std::cos(a) * r, 0.0f, std::sin(a) * r), 1.0f);
                    }
            std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.Len < b.Len; });
            // (a 2 x 64-ray budget: short candidates near the straight line are mostly blocked and come first)
            int tests = 0;
            for (const Cand& c : cands) {
                if (++tests > 64) break;
                if (Occlude(L, c.P)) continue;
                const glm::vec3 d = pos - c.P;
                const float dl = glm::length(d);
                const glm::vec3 end = dl > 0.6f ? pos - d / dl * 0.3f : pos;   // a source on a wall isn't behind it
                if (dl > 0.3f && Occlude(c.P, end)) continue;
                path.Around = true;
                path.Corner = c.P;
                return true;
            }
            path.Around = false;
            return false;
        }

        // Where a 3D voice is heard from. Binaural (Mix.Hrtf): miniaudio's spatializer only attenuates (the voice is put
        // straight ahead at its distance, relative to the listener) and the voice's HrtfNode turns it towards its real
        // direction; else miniaudio places and pans it as usual.
        glm::vec3 ListenerUp{ 0.0f, 1.0f, 0.0f };
        glm::vec3 ToListenerSpace(const glm::vec3& dir) const {
            glm::vec3 f = glm::length(ListenerFwd) > 1e-5f ? glm::normalize(ListenerFwd) : glm::vec3(0.0f, 0.0f, -1.0f);
            glm::vec3 r = glm::cross(f, ListenerUp);
            r = glm::length(r) > 1e-5f ? glm::normalize(r) : glm::vec3(1.0f, 0.0f, 0.0f);
            const glm::vec3 u = glm::cross(r, f);
            return glm::vec3(glm::dot(dir, r), glm::dot(dir, u), -glm::dot(dir, f));
        }
        void Place(Voice& v, const glm::vec3& p) {
            v.World = p;
            v.HasWorld = true;
            const bool binaural = Mix.Hrtf && v.HrtfReady && ma_sound_is_spatialization_enabled(&v.Sound);
            if (binaural) {
                const glm::vec3 rel = p - Listener;
                const float d = glm::length(rel);
                const glm::vec3 local = d > 1e-4f ? ToListenerSpace(rel / d) : glm::vec3(0.0f, 0.0f, -1.0f);
                v.Hrtf.X.store(local.x); v.Hrtf.Y.store(local.y); v.Hrtf.Z.store(local.z);
                ma_sound_set_positioning(&v.Sound, ma_positioning_relative);
                ma_sound_set_position(&v.Sound, 0.0f, 0.0f, -d);
            }
            else {
                ma_sound_set_positioning(&v.Sound, ma_positioning_absolute);
                ma_sound_set_position(&v.Sound, p.x, p.y, p.z);
            }
            if (v.HrtfReady) v.Hrtf.On.store(binaural);
        }
        uint64_t StreamBytes = 2u * 1024u * 1024u;   // files this big or bigger stream (0 = never)

        // Occlusion and the way round for a 3D voice at `pos` (strength = its Occlusion; 0 = neither); places the voice
        // where it is heard and returns the volume factor of its muffling
        float Spatialize(Voice& v, const glm::vec3& pos, float strength, bool around, float maxDistance, bool playing, float dt) {
            float target = 0.0f;
            glm::vec3 offset(0.0f);
            AudioSourcePath& p = v.Path;
            const float reach = maxDistance * 1.5f + 2.0f;
            if (strength > 0.0f && Occlude && playing && glm::length(pos - Listener) < reach) {
                p.Direct = Blocked(pos);
                float occ = p.Direct;
                if (around && p.Direct > 0.34f) {
                    v.Probe -= std::max(dt, 0.0f);
                    if (v.Probe <= 0.0f) { v.Probe = 0.1f; FindWay(pos, reach, p); }
                }
                else { p.Around = false; v.Probe = 0.0f; }
                if (p.Around) {
                    const glm::vec3 a = p.Corner - Listener, b = pos - p.Corner;
                    const float la = glm::length(a), lb = glm::length(b);
                    p.Length = la + lb;
                    const float c = la > 1e-3f && lb > 1e-3f ? glm::dot(a / la, b / lb) : 1.0f;
                    const float bend = std::acos(std::clamp(c, -1.0f, 1.0f));
                    p.Bend = glm::degrees(bend);
                    occ = std::min(occ, std::clamp(bend / 1.5707963f, 0.0f, 1.0f) * 0.6f);   // a right angle: 0.6
                    if (la > 1e-3f) offset = Listener + a / la * p.Length - pos;
                }
                target = occ * std::clamp(strength, 0.0f, 1.0f);
            }
            else { p.Direct = 0.0f; p.Around = false; }
            if (!p.Around) { p.Length = glm::length(pos - Listener); p.Bend = 0.0f; }
            const float k = 1.0f - std::exp(-std::max(dt, 0.0f) * 7.0f);
            SetOcclusion(v, v.Occlusion + (target - v.Occlusion) * k);
            v.HeardOffset += (offset - v.HeardOffset) * k;
            p.Heard = pos + v.HeardOffset;
            Place(v, p.Heard);
            return 1.0f - (1.0f - kClosedGain) * v.Occlusion;
        }

        // ---- vehicles
        void UpdateVehicles(Scene& scene, float dt) {
            auto& reg = scene.Registry();
            for (auto it = Vehicles.begin(); it != Vehicles.end();) {
                if (!reg.valid(it->first) || !reg.all_of<VehicleComponent>(it->first)) it = Vehicles.erase(it);
                else ++it;
            }
            for (auto [e, veh] : reg.view<VehicleComponent>().each()) {
                if (veh.EngineSound.empty() && veh.SkidSound.empty()) { Vehicles.erase(e); continue; }
                VehicleVoices& vv = Vehicles[e];
                AudioVehicleInput in;
                const bool driving = VehicleQ && VehicleQ(e, in);
                auto voiceFor = [&](std::unique_ptr<Voice>& v, std::string& had, const std::string& clip) {
                    if (had != clip || (!v && !clip.empty() && !Missing.count(clip))) {
                        had = clip;
                        v = clip.empty() ? nullptr : Load(clip, true, AudioBus::SFX);
                        if (v) {
                            ma_sound_set_looping(&v->Sound, MA_TRUE);
                            ma_sound_set_min_distance(&v->Sound, 3.0f);
                            ma_sound_set_max_distance(&v->Sound, 60.0f);
                            ma_sound_set_volume(&v->Sound, 0.0f);
                        }
                    }
                    return v.get();
                };
                Voice* eng = voiceFor(vv.Engine, vv.EngineClip, veh.EngineSound);
                Voice* skid = voiceFor(vv.Skid, vv.SkidClip, veh.SkidSound);
                if (!driving) {
                    for (Voice* v : { eng, skid }) if (v && ma_sound_is_playing(&v->Sound)) ma_sound_stop(&v->Sound);
                    vv.Volume = vv.SkidVolume = 0.0f;
                    vv.Pitch = -1.0f;
                    continue;
                }
                const glm::vec3 pos = glm::vec3(scene.GetWorldMatrix(e)[3]);
                const float kt = 1.0f - std::exp(-std::max(dt, 0.0f) * 6.0f), kp = 1.0f - std::exp(-std::max(dt, 0.0f) * 12.0f);
                vv.Throttle += (std::clamp(in.Throttle, 0.0f, 1.0f) - vv.Throttle) * kt;
                const float pitch = veh.IdlePitch + (veh.MaxPitch - veh.IdlePitch) * std::clamp(in.Rpm, 0.0f, 1.0f);
                vv.Pitch = vv.Pitch < 0.0f ? pitch : vv.Pitch + (pitch - vv.Pitch) * kp;
                const float skidTo = std::clamp(in.Skid, 0.0f, 1.0f);
                const float ks = 1.0f - std::exp(-std::max(dt, 0.0f) * (skidTo > vv.SkidLevel ? 15.0f : 8.0f));
                vv.SkidLevel += (skidTo - vv.SkidLevel) * ks;
                if (eng) {
                    if (!ma_sound_is_playing(&eng->Sound)) ma_sound_start(&eng->Sound);
                    const float g = Spatialize(*eng, pos, 1.0f, true, 60.0f, true, dt);
                    vv.Volume = std::max(veh.EngineVolume, 0.0f) * (0.5f + 0.5f * vv.Throttle);
                    ma_sound_set_volume(&eng->Sound, vv.Volume * g);
                    ma_sound_set_pitch(&eng->Sound, std::max(vv.Pitch, 0.05f));
                    SetSend(*eng, 1.0f);
                }
                if (skid) {
                    if (!ma_sound_is_playing(&skid->Sound)) ma_sound_start(&skid->Sound);
                    const float g = Spatialize(*skid, pos, 1.0f, true, 60.0f, true, dt);
                    vv.SkidVolume = std::max(veh.SkidVolume, 0.0f) * vv.SkidLevel;
                    ma_sound_set_volume(&skid->Sound, vv.SkidVolume * g);
                    ma_sound_set_pitch(&skid->Sound, 0.9f + 0.25f * vv.SkidLevel);
                    SetSend(*skid, 1.0f);
                }
            }
        }

        // ---- music
        bool LoadTrack(const std::string& path, MusicTrackDef& def, std::string* error) {
            def = MusicTrackDef{};
            def.Path = path;
            std::string ext = std::filesystem::path(path).extension().string();
            for (char& c : ext) c = (char)std::tolower((unsigned char)c);
            if (ext != ".json") { def.Layers.push_back({ "main", path }); return true; }
            std::ifstream f(std::filesystem::u8path(Mounts::File(AssetDir, path)), std::ios::binary);
            if (!f) { if (error) *error = "no music file '" + path + "'"; return false; }
            try {
                const nlohmann::json j = nlohmann::json::parse(f);
                def.Bpm = std::clamp(j.value("bpm", 120.0f), 20.0f, 400.0f);
                def.BeatsPerBar = std::clamp(j.value("beatsPerBar", 4), 1, 16);
                def.Volume = std::max(j.value("volume", 1.0f), 0.0f);
                def.Loop = j.value("loop", true);
                for (const auto& jl : j.value("layers", nlohmann::json::array())) {
                    MusicLayerDef l;
                    l.Name = jl.value("name", std::string("layer") + std::to_string(def.Layers.size() + 1));
                    l.Sound = jl.value("sound", std::string());
                    l.Volume = std::max(jl.value("volume", 1.0f), 0.0f);
                    l.From = jl.value("from", 0.0f);
                    l.Full = jl.value("full", l.From);
                    if (!l.Sound.empty()) def.Layers.push_back(l);
                }
            }
            catch (const std::exception& ex) {
                if (error) *error = "music file '" + path + "' doesn't parse: " + ex.what();
                return false;
            }
            if (def.Layers.empty()) { if (error) *error = "music file '" + path + "' has no layers"; return false; }
            return true;
        }

        // The music clock: engine time, standing still while paused (fades, beats and scheduled starts wait for the game)
        ma_uint64 Now() const { return Paused ? PauseAt : ma_engine_get_time_in_pcm_frames(&Engine); }

        // After a pause of d frames: every scheduled music time moves on by d (the engine clock ran meanwhile)
        void ShiftMusic(ma_uint64 d) {
            if (d == 0) return;
            auto shift = [&](MusicTrack& m) {
                const bool waiting = m.StartAt > PauseAt;   // not begun when the pause came (a begun one plays on from its place)
                if (waiting) m.StartAt += d;
                m.FadeAt += d;                            // a fade in progress goes on from where it stood
                for (auto& v : m.Voices) {
                    if (!v) continue;
                    if (waiting) ma_sound_set_start_time_in_pcm_frames(&v->Sound, m.StartAt);
                    if (m.Stopping) ma_sound_set_stop_time_in_pcm_frames(&v->Sound, m.FadeAt + m.FadeLen + 1);
                }
            };
            if (Music) shift(*Music);
            for (auto& m : MusicFading) shift(*m);
            for (auto& v : OneShots)
                if (v->StartAt > PauseAt) { v->StartAt += d; ma_sound_set_start_time_in_pcm_frames(&v->Sound, v->StartAt); }
        }
        double Rate() const { return (double)ma_engine_get_sample_rate(&Engine); }

        // The engine time of the next beat / bar / loop end of the current track (now if none or Now)
        ma_uint64 Boundary(MusicSync sync) const {
            const ma_uint64 now = Now();
            if (sync == MusicSync::Now || !Music || Music->Stopping) return now;
            if (!Music->Started) return std::max(now, Music->StartAt);
            const double t = Music->LiveTime();           // the cursor now, not as of the last Update (a frame late)
            const double beat = 60.0 / Music->Def.Bpm;
            const double unit = sync == MusicSync::Beat ? beat : sync == MusicSync::Bar ? beat * Music->Def.BeatsPerBar
                              : std::max(Music->Length, 0.01);
            const double next = std::ceil((t + 0.005) / unit) * unit;
            return now + (ma_uint64)std::max((next - t) * Rate(), 0.0);
        }

        void FadeOut(MusicTrack& m, ma_uint64 at, float fade) {
            const ma_uint64 now = Now();
            m.FadeFrom = m.Gain(std::max(now, at));
            m.FadeTo = 0.0f;
            m.FadeAt = at;
            m.FadeLen = (ma_uint64)(std::max(fade, 0.0f) * Rate());
            m.Stopping = true;
            for (auto& v : m.Voices) if (v) ma_sound_set_stop_time_in_pcm_frames(&v->Sound, at + m.FadeLen + 1);
        }

        void RetireCurrent(ma_uint64 at, float fade) {
            if (!Music) return;
            if (!Music->Started) { Music.reset(); return; }      // never heard: just dropped
            FadeOut(*Music, at, fade);
            MusicFading.push_back(std::move(Music));
        }

        void UpdateMusic(float dt) {
            if (!Ready) return;
            const ma_uint64 now = Now();
            if (IntensityRate <= 0.0f) Intensity = IntensityTarget;
            else {
                const float step = IntensityRate * std::max(dt, 0.0f);
                Intensity = Intensity < IntensityTarget ? std::min(IntensityTarget, Intensity + step) : std::max(IntensityTarget, Intensity - step);
            }
            const float layerStep = LayerFade > 0.0f ? std::max(dt, 0.0f) / LayerFade : 1e9f;
            auto run = [&](MusicTrack& m, bool current) {
                if (!m.Started && now >= m.StartAt) {
                    m.Started = true;
                    if (current) MusicEvents.push_back({ "music_started", m.Def.Path, 0 });
                }
                if (Voice* lead = m.Lead(); lead && m.Started) {
                    float cur = 0.0f;
                    ma_sound_get_cursor_in_seconds(&lead->Sound, &cur);
                    if (cur + 0.5 * m.Length < m.LastCursor) m.Loops++;
                    m.LastCursor = cur;
                }
                const float gain = m.Gain(now) * m.Volume * m.Def.Volume;
                for (size_t i = 0; i < m.Voices.size(); i++) {
                    const float target = MusicLayerWeight(m.Def.Layers[i], Intensity) * m.Override[i];
                    float& lv = m.Level[i];
                    lv = lv < target ? std::min(target, lv + layerStep) : std::max(target, lv - layerStep);
                    if (m.Voices[i]) ma_sound_set_volume(&m.Voices[i]->Sound, gain * m.Def.Layers[i].Volume * lv);
                }
                if (current && m.Started) {
                    const double bar = 60.0 / m.Def.Bpm * m.Def.BeatsPerBar;
                    const int b = (int)std::floor(m.Time() / bar + 1e-6);
                    // (a bar reached while paused: the tail of what the device still held when it stopped; not reported)
                    if (b != m.LastBar) { m.LastBar = b; if (!Paused) MusicEvents.push_back({ "music_bar", m.Def.Path, b }); }
                }
                if (m.Started && !m.Def.Loop) {
                    bool all = true;
                    for (auto& v : m.Voices) if (v && !ma_sound_at_end(&v->Sound)) all = false;
                    if (all) m.Ended = true;
                }
            };
            if (Music) {
                run(*Music, true);
                if (Music->Ended) { MusicEvents.push_back({ "music_ended", Music->Def.Path, Music->LastBar }); Music.reset(); }
            }
            for (auto& m : MusicFading) run(*m, false);
            MusicFading.erase(std::remove_if(MusicFading.begin(), MusicFading.end(), [&](const std::unique_ptr<MusicTrack>& m) {
                const bool done = m->Ended || now > m->FadeAt + m->FadeLen;
                if (done) MusicEvents.push_back({ "music_ended", m->Def.Path, m->LastBar });
                return done;
            }), MusicFading.end());
        }

        void ReapOneShots() {
            OneShots.erase(std::remove_if(OneShots.begin(), OneShots.end(),
                [](const std::unique_ptr<Voice>& v) { return ma_sound_at_end(&v->Sound); }), OneShots.end());
        }

        void StartOneShot(std::unique_ptr<Voice> v, float volume, float pitch) {
            ma_sound_set_volume(&v->Sound, std::max(volume, 0.0f));
            ma_sound_set_pitch(&v->Sound, std::max(pitch, 0.01f));
            ma_sound_start(&v->Sound);
            OneShots.push_back(std::move(v));
        }

        // The mix onto the engine and groups (volumes are 0 while muted)
        void ApplyMix() {
            if (!Ready) return;
            ma_engine_set_volume(&Engine, Mix.MasterMuted ? 0.0f : Mix.Master);
            for (int i = 0; i < kAudioBusCount; i++)
                ma_sound_group_set_volume(&Groups[i], Mix.Muted[i] ? 0.0f : Mix.Volume[i]);
        }

        void SetMix(const AudioMix& m) {
            AudioMix c = m;
            c.Master = std::clamp(c.Master, 0.0f, 1.0f);
            for (float& v : c.Volume) v = std::clamp(v, 0.0f, 1.0f);
            if (c == Mix) return;
            Mix = c;
            Revision++;
            ApplyMix();
        }

        static void Apply(ma_sound* s, const AudioSourceComponent& a, const glm::vec3& pos) {
            ma_sound_set_volume(s, std::max(a.Volume, 0.0f));
            ma_sound_set_pitch(s, std::max(a.Pitch, 0.01f));
            ma_sound_set_looping(s, a.Loop ? MA_TRUE : MA_FALSE);
            ma_sound_set_spatialization_enabled(s, a.Spatial ? MA_TRUE : MA_FALSE);
            ma_sound_set_position(s, pos.x, pos.y, pos.z);
            ma_sound_set_min_distance(s, std::max(a.MinDistance, 0.01f));
            ma_sound_set_max_distance(s, std::max(a.MaxDistance, a.MinDistance + 0.01f));
        }
    };

    AudioEngine::AudioEngine(std::string assetDir) : m_Impl(std::make_unique<Impl>()) {
        Impl& I = *m_Impl;
        I.AssetDir = std::move(assetDir);
        if (ma_engine_init(nullptr, &I.Engine) != MA_SUCCESS) {
            ENGINE_WARN("Audio: no output device, sound is off");
            return;
        }
        int made = 0;
        for (; made < kAudioBusCount; made++)
            if (ma_sound_group_init(&I.Engine, 0, nullptr, &I.Groups[made]) != MA_SUCCESS) break;
        if (made < kAudioBusCount) {
            for (int i = 0; i < made; i++) ma_sound_group_uninit(&I.Groups[i]);
            ma_engine_uninit(&I.Engine);
            ENGINE_WARN("Audio: can't create the mixer buses, sound is off");
            return;
        }
        I.GroupsReady = true;
        // Each bus: group -> effect node -> endpoint
        {
            const ma_uint32 channels = ma_engine_get_channels(&I.Engine);
            int fx = 0;
            for (; fx < kAudioBusCount; fx++) {
                I.Fx[fx].Init(channels, ma_engine_get_sample_rate(&I.Engine));
                I.FxNodes[fx].Fx = &I.Fx[fx];
                ma_node_config c = ma_node_config_init();
                c.vtable = &g_FxVtable;
                c.pInputChannels = &channels;
                c.pOutputChannels = &channels;
                if (ma_node_init(ma_engine_get_node_graph(&I.Engine), &c, nullptr, &I.FxNodes[fx].Base) != MA_SUCCESS) break;
                ma_node_attach_output_bus(&I.FxNodes[fx].Base, 0, ma_engine_get_endpoint(&I.Engine), 0);
                ma_node_attach_output_bus(&I.Groups[fx], 0, &I.FxNodes[fx].Base, 0);
            }
            if (fx < kAudioBusCount) {                           // keep the buses straight into the endpoint
                for (int i = 0; i < fx; i++) {
                    ma_node_attach_output_bus(&I.Groups[i], 0, ma_engine_get_endpoint(&I.Engine), 0);
                    ma_node_uninit(&I.FxNodes[i].Base, nullptr);
                }
                ENGINE_WARN("Audio: can't create the bus effect nodes, effects are off");
            }
            else I.FxReady = true;
            // The reverb send: a splitter with one output per reverb slot, each slot wet only into the endpoint
            ma_splitter_node_config sc = ma_splitter_node_config_init(channels);
            sc.outputBusCount = kReverbSlots;
            if (ma_splitter_node_init(ma_engine_get_node_graph(&I.Engine), &sc, nullptr, &I.SendIn) == MA_SUCCESS) {
                I.SendReady = true;
                for (int i = 0; i < kReverbSlots; i++) {
                    ReverbSlot& s = I.Slots[i];
                    s.Fx.Init(channels, ma_engine_get_sample_rate(&I.Engine));
                    s.Fx.WetOnly = true;
                    s.Node.Fx = &s.Fx;
                    ma_node_config c = ma_node_config_init();
                    c.vtable = &g_FxVtable;
                    c.pInputChannels = &channels;
                    c.pOutputChannels = &channels;
                    if (ma_node_init(ma_engine_get_node_graph(&I.Engine), &c, nullptr, &s.Node.Base) != MA_SUCCESS) {
                        ma_node_set_output_bus_volume(&I.SendIn, (ma_uint32)i, 0.0f);
                        continue;
                    }
                    ma_node_attach_output_bus(&s.Node.Base, 0, ma_engine_get_endpoint(&I.Engine), 0);
                    ma_node_attach_output_bus(&I.SendIn, (ma_uint32)i, &s.Node.Base, 0);
                    s.Ready = true;
                    I.ApplySlot(i);
                }
            }
            else ENGINE_WARN("Audio: can't create the reverb send, reverb zones are off");
        }
        I.Ready = true;
        I.ApplyMix();
        ENGINE_INFO("Audio ready (miniaudio, {} Hz, {} buses)", ma_engine_get_sample_rate(&I.Engine), kAudioBusCount);
    }

    AudioEngine::~AudioEngine() {
        // Voices first, then the groups they play in, then the engine
        Impl& I = *m_Impl;
        I.OneShots.clear();
        I.Sources.clear();
        I.Vehicles.clear();
        I.Music.reset();
        I.MusicFading.clear();
        if (I.SendReady) {
            ma_splitter_node_uninit(&I.SendIn, nullptr);
            for (ReverbSlot& s : I.Slots) if (s.Ready) ma_node_uninit(&s.Node.Base, nullptr);
        }
        if (I.GroupsReady) for (auto& g : I.Groups) ma_sound_group_uninit(&g);
        if (I.FxReady) for (auto& n : I.FxNodes) ma_node_uninit(&n.Base, nullptr);
        if (I.Ready) ma_engine_uninit(&I.Engine);
    }

    bool AudioEngine::IsReady() const { return m_Impl->Ready; }

    void AudioEngine::Play(const std::string& clip, float volume, float pitch, AudioBus bus) {
        Impl& I = *m_Impl;
        I.NoteStart(clip, bus, false, glm::vec3(0.0f), 0.0f, entt::null);
        I.ReapOneShots();
        if (I.OneShots.size() >= kMaxOneShots) return;
        if (auto v = I.Load(clip, false, bus)) I.StartOneShot(std::move(v), volume, pitch);
    }

    void AudioEngine::PlayAt(const std::string& clip, const glm::vec3& position, float volume, float pitch, AudioBus bus) {
        Impl& I = *m_Impl;
        I.NoteStart(clip, bus, true, position, 40.0f, entt::null);
        I.ReapOneShots();
        if (I.OneShots.size() >= kMaxOneShots) return;
        if (auto v = I.Load(clip, true, bus)) {
            I.Place(*v, position);
            ma_sound_set_min_distance(&v->Sound, 2.0f);       // one-shots carry well: full volume nearby
            ma_sound_set_max_distance(&v->Sound, 40.0f);
            const float occ = I.Blocked(position);            // tested once, as it starts
            I.SetOcclusion(*v, occ);
            I.StartOneShot(std::move(v), volume * (1.0f - (1.0f - kClosedGain) * occ), pitch);
        }
    }

    void AudioEngine::Update(Scene& scene, float dt) {
        Impl& I = *m_Impl;
        if (!I.Ready) {                  // no device: still note what was asked to start (subtitles)
            auto& r = scene.Registry();
            for (entt::entity e : I.PendingPlay)
                if (r.valid(e) && r.all_of<AudioSourceComponent>(e)) {
                    const AudioSourceComponent& a = r.get<AudioSourceComponent>(e);
                    I.NoteStart(a.Clip, ValidBus(a.Bus), a.Spatial, glm::vec3(scene.GetWorldMatrix(e)[3]), a.MaxDistance, e);
                }
            I.PendingPlay.clear();
            return;
        }
        I.ReapOneShots();
        auto& reg = scene.Registry();
        I.UpdateReverb(scene, dt);
        for (auto& v : I.OneShots) I.SetSend(*v, v->Send);   // bus faders moved

        for (auto it = I.Sources.begin(); it != I.Sources.end();) {
            if (!reg.valid(it->first) || !reg.all_of<AudioSourceComponent>(it->first)) it = I.Sources.erase(it);
            else ++it;
        }

        for (auto [e, t, a] : reg.view<TransformComponent, AudioSourceComponent>().each()) {
            Source& src = I.Sources[e];
            const AudioBus bus = ValidBus(a.Bus);
            const bool fresh = !src.V || src.Clip != a.Clip;
            bool resume = false;                 // a bus change: carry on where the old voice was
            ma_uint64 cursor = 0;
            if (!fresh && src.Bus != bus) {
                resume = ma_sound_is_playing(&src.V->Sound) == MA_TRUE;
                ma_sound_get_cursor_in_pcm_frames(&src.V->Sound, &cursor);
                src.V = I.Load(a.Clip, true, bus);
                src.Bus = bus;
                if (!src.V) continue;
                if (cursor > 0) ma_sound_seek_to_pcm_frame(&src.V->Sound, cursor);
            }
            else if (fresh) {
                src.V = I.Load(a.Clip, true, bus);   // spatialisation is switched per frame in Apply
                src.Clip = a.Clip;
                src.Bus = bus;
                if (!src.V) continue;
            }
            const glm::vec3 pos = glm::vec3(scene.GetWorldMatrix(e)[3]);              // world position (parents included)
            Impl::Apply(&src.V->Sound, a, pos);
            // Occlusion (eased towards the share of rays blocked, only while it is heard: playing, 3D, within reach) and,
            // when blocked, the way round a corner (where it is heard from)
            {
                const float g = I.Spatialize(*src.V, pos, a.Spatial ? a.Occlusion : 0.0f, a.Around, a.MaxDistance,
                    ma_sound_is_playing(&src.V->Sound) == MA_TRUE, dt);
                ma_sound_set_volume(&src.V->Sound, std::max(a.Volume, 0.0f) * g);
            }
            I.SetSend(*src.V, a.Spatial ? a.Reverb : 0.0f);
            if (fresh && (a.PlayOnStart || I.PendingPlay.count(e))) { ma_sound_start(&src.V->Sound); I.NoteStart(a.Clip, bus, a.Spatial, pos, a.MaxDistance, e); }
            else if (I.PendingPlay.count(e)) { ma_sound_seek_to_pcm_frame(&src.V->Sound, 0); ma_sound_start(&src.V->Sound); I.NoteStart(a.Clip, bus, a.Spatial, pos, a.MaxDistance, e); }
            else if (resume) ma_sound_start(&src.V->Sound);
        }
        I.PendingPlay.clear();
        for (auto& v : I.OneShots)               // 3D one-shots: binaural follows the listener turning
            if (v && v->HasWorld) I.Place(*v, v->World);
        I.UpdateVehicles(scene, dt);
        I.UpdateMusic(dt);
    }

    void AudioEngine::PlaySource(entt::entity e) { m_Impl->PendingPlay.insert(e); }   // applied by Update

    void AudioEngine::StopSource(entt::entity e) {
        m_Impl->PendingPlay.erase(e);
        auto it = m_Impl->Sources.find(e);
        if (it != m_Impl->Sources.end() && it->second.V) {
            ma_sound_stop(&it->second.V->Sound);
            ma_sound_seek_to_pcm_frame(&it->second.V->Sound, 0);
        }
    }

    bool AudioEngine::IsSourcePlaying(entt::entity e) const {
        if (m_Impl->PendingPlay.count(e)) return true;
        auto it = m_Impl->Sources.find(e);
        return it != m_Impl->Sources.end() && it->second.V && ma_sound_is_playing(&it->second.V->Sound);
    }

    bool AudioEngine::SourceTime(entt::entity e, float& seconds) const {
        auto it = m_Impl->Sources.find(e);
        if (it == m_Impl->Sources.end() || !it->second.V || !ma_sound_is_playing(&it->second.V->Sound)) return false;
        float cur = 0.0f;
        if (ma_sound_get_cursor_in_seconds(&it->second.V->Sound, &cur) != MA_SUCCESS) return false;
        seconds = cur;
        return true;
    }

    bool AudioEngine::DecodeMono(const std::string& clip, uint32_t rate, std::vector<float>& out) const {
        out.clear();
        const std::string path = Mounts::File(m_Impl->AssetDir, Localization::Get().AssetPath(clip));
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 1, rate);
        ma_decoder dec;
        if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) return false;
        float buf[4096];
        for (;;) {
            ma_uint64 read = 0;
            if (ma_decoder_read_pcm_frames(&dec, buf, 4096, &read) != MA_SUCCESS || read == 0) break;
            out.insert(out.end(), buf, buf + read);
            if (read < 4096) break;
        }
        ma_decoder_uninit(&dec);
        return !out.empty();
    }

    void AudioEngine::StopAll(bool music) {
        Impl& I = *m_Impl;
        ClearEffects();
        I.Reverb = AudioReverb{};            // no room sound until the zones are seen again
        I.ResetSlots();
        I.OneShots.clear();
        I.Sources.clear();
        I.Vehicles.clear();
        I.PendingPlay.clear();
        if (music) {
            I.Music.reset();
            I.MusicFading.clear();
            I.MusicEvents.clear();
            I.Intensity = I.IntensityTarget = 0.0f;
            I.IntensityRate = 0.0f;
            I.LayerFade = 1.0f;
        }
        I.TestPaused = false;
        SetPaused(false);
    }

    // A stopped group node doesn't pull its sounds, so they hold their place until it starts again
    void AudioEngine::SetPaused(bool paused) {
        m_Impl->AppPaused = paused;
        ApplyPause(paused || m_Impl->TestPaused);
    }

    void AudioEngine::SetTestPaused(bool paused) {
        m_Impl->TestPaused = paused;
        ApplyPause(paused || m_Impl->AppPaused);
    }

    void AudioEngine::ApplyPause(bool paused) {
        Impl& I = *m_Impl;
        if (!I.Ready || paused == I.Paused) return;
        const ma_uint64 engineNow = ma_engine_get_time_in_pcm_frames(&I.Engine);
        if (paused) I.UpdateMusic(0.0f);         // bars / starts that played before the pause are reported now, not during it
        if (paused) I.PauseAt = engineNow;
        else I.ShiftMusic(engineNow > I.PauseAt ? engineNow - I.PauseAt : 0);   // before Paused changes (PauseAt = where it stood)
        I.Paused = paused;
        for (int i = 0; i < kAudioBusCount; i++) {
            if ((AudioBus)i == AudioBus::UI) continue;
            if (paused) ma_sound_group_stop(&I.Groups[i]);
            else        ma_sound_group_start(&I.Groups[i]);
        }
        // the send pulls the 3D voices too: stopped with them (a sound pulled by neither holds its place)
        if (I.SendReady) {
            ma_node_set_state(&I.SendIn, paused ? ma_node_state_stopped : ma_node_state_started);
            for (ReverbSlot& s : I.Slots) if (s.Ready) ma_node_set_state(&s.Node.Base, paused ? ma_node_state_stopped : ma_node_state_started);
        }
    }

    bool AudioEngine::IsPaused() const { return m_Impl->Paused; }

    void AudioEngine::SetListener(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up) {
        m_Impl->Listener = position;
        m_Impl->ListenerFwd = forward;
        m_Impl->ListenerUp = up;
        if (!m_Impl->Ready) return;
        ma_engine_listener_set_position(&m_Impl->Engine, 0, position.x, position.y, position.z);
        ma_engine_listener_set_direction(&m_Impl->Engine, 0, forward.x, forward.y, forward.z);
        ma_engine_listener_set_world_up(&m_Impl->Engine, 0, up.x, up.y, up.z);
    }

    void AudioEngine::SetMasterVolume(float volume) { AudioMix m = m_Impl->Mix; m.Master = volume; m_Impl->SetMix(m); }
    float AudioEngine::GetMasterVolume() const { return m_Impl->Mix.Master; }
    void AudioEngine::SetMasterMuted(bool muted) { AudioMix m = m_Impl->Mix; m.MasterMuted = muted; m_Impl->SetMix(m); }
    bool AudioEngine::IsMasterMuted() const { return m_Impl->Mix.MasterMuted; }

    void AudioEngine::SetBusVolume(AudioBus bus, float volume) {
        AudioMix m = m_Impl->Mix;
        m.Volume[(int)ValidBus(bus)] = volume;
        m_Impl->SetMix(m);
    }
    float AudioEngine::GetBusVolume(AudioBus bus) const { return m_Impl->Mix.Volume[(int)ValidBus(bus)]; }
    void AudioEngine::SetBusMuted(AudioBus bus, bool muted) {
        AudioMix m = m_Impl->Mix;
        m.Muted[(int)ValidBus(bus)] = muted;
        m_Impl->SetMix(m);
    }
    bool AudioEngine::IsBusMuted(AudioBus bus) const { return m_Impl->Mix.Muted[(int)ValidBus(bus)]; }

    void AudioEngine::SetMix(const AudioMix& mix) { m_Impl->SetMix(mix); }
    const AudioMix& AudioEngine::GetMix() const { return m_Impl->Mix; }
    uint32_t AudioEngine::Revision() const { return m_Impl->Revision; }

    void AudioEngine::SetBusEffects(AudioBus bus, const AudioBusEffects& fx) {
        Impl& I = *m_Impl;
        const int b = (int)ValidBus(bus);
        AudioBusEffects c = fx;
        c.LowPass = c.LowPass > 0.0f ? std::clamp(c.LowPass, 20.0f, 20000.0f) : 0.0f;
        c.ReverbWet = std::clamp(c.ReverbWet, 0.0f, 1.0f);
        c.ReverbRoom = std::clamp(c.ReverbRoom, 0.0f, 1.0f);
        c.ReverbDamping = std::clamp(c.ReverbDamping, 0.0f, 1.0f);
        c.EchoWet = std::clamp(c.EchoWet, 0.0f, 1.0f);
        c.EchoDelay = std::clamp(c.EchoDelay, 0.01f, 2.0f);
        c.EchoDecay = std::clamp(c.EchoDecay, 0.0f, 0.95f);
        if (c == I.Effects[b]) return;
        I.Effects[b] = c;
        std::lock_guard<std::mutex> lock(I.Fx[b].M);
        I.Fx[b].Wanted = c;
        I.Fx[b].Version.fetch_add(1, std::memory_order_release);
    }

    const AudioBusEffects& AudioEngine::GetBusEffects(AudioBus bus) const { return m_Impl->Effects[(int)ValidBus(bus)]; }

    void AudioEngine::ClearEffects() { for (int i = 0; i < kAudioBusCount; i++) SetBusEffects((AudioBus)i, AudioBusEffects{}); }

    float AudioEngine::BusLevel(AudioBus bus) const {
        return m_Impl->FxReady ? m_Impl->Fx[(int)ValidBus(bus)].Peak.load(std::memory_order_relaxed) : 0.0f;
    }

    void AudioEngine::SetOcclusionQuery(OcclusionQuery query) { m_Impl->Occlude = std::move(query); }

    float AudioEngine::SourceOcclusion(entt::entity e) const {
        auto it = m_Impl->Sources.find(e);
        return it != m_Impl->Sources.end() && it->second.V ? it->second.V->Occlusion : 0.0f;
    }

    const AudioReverb& AudioEngine::CurrentReverb() const { return m_Impl->Reverb; }
    float AudioEngine::ReverbLevel() const {
        float level = 0.0f;
        for (const ReverbSlot& s : m_Impl->Slots) if (s.Ready) level = std::max(level, s.Fx.Peak.load(std::memory_order_relaxed));
        return level;
    }

    std::vector<AudioReverbSlot> AudioEngine::ReverbSlots() const {
        std::vector<AudioReverbSlot> out;
        for (const ReverbSlot& s : m_Impl->Slots) {
            if (!s.Ready || (s.Zone == entt::null && s.Weight <= 0.0f)) continue;
            AudioReverbSlot r;
            r.Zone = s.Zone; r.Weight = s.Weight;
            r.Wet = s.Want.ReverbWet; r.Room = s.Want.ReverbRoom; r.Damping = s.Want.ReverbDamping;
            r.EchoWet = s.Want.EchoWet; r.EchoDelay = s.Want.EchoDelay; r.EchoDecay = s.Want.EchoDecay;
            r.Level = s.Fx.Peak.load(std::memory_order_relaxed);
            out.push_back(r);
        }
        return out;
    }

    AudioSourcePath AudioEngine::SourcePath(entt::entity e) const {
        auto it = m_Impl->Sources.find(e);
        return it != m_Impl->Sources.end() && it->second.V ? it->second.V->Path : AudioSourcePath{};
    }

    bool AudioEngine::Binaural(entt::entity e, AudioBinaural& out) const {
        auto it = m_Impl->Sources.find(e);
        if (it == m_Impl->Sources.end() || !it->second.V) return false;
        const Voice& v = *it->second.V;
        out = AudioBinaural{};
        out.On = v.HrtfReady && v.Hrtf.On.load();
        glm::vec3 d(v.Hrtf.X.load(), v.Hrtf.Y.load(), v.Hrtf.Z.load());
        if (!out.On && v.HasWorld) {             // what it would be
            const glm::vec3 rel = v.World - m_Impl->Listener;
            if (glm::length(rel) > 1e-4f) d = m_Impl->ToListenerSpace(glm::normalize(rel));
        }
        if (glm::length(d) > 1e-5f) d = glm::normalize(d);
        out.Azimuth = glm::degrees(std::atan2(d.x, -d.z));
        out.Elevation = glm::degrees(std::asin(std::clamp(d.y, -1.0f, 1.0f)));
        float delay, alpha;
        HrtfEar(d, 0, delay, alpha); out.DelayLeft = delay * 1000.0f; out.AlphaLeft = alpha;
        HrtfEar(d, 1, delay, alpha); out.DelayRight = delay * 1000.0f; out.AlphaRight = alpha;
        out.PeakLeft = v.Hrtf.PeakL.load();
        out.PeakRight = v.Hrtf.PeakR.load();
        return true;
    }
    void AudioEngine::SetStreamThreshold(uint64_t bytes) { m_Impl->StreamBytes = bytes; }
    uint64_t AudioEngine::StreamThreshold() const { return m_Impl->StreamBytes; }
    int AudioEngine::StreamingVoices() { return g_Streaming.load(); }
    bool AudioEngine::SourceStreaming(entt::entity e) const {
        auto it = m_Impl->Sources.find(e);
        return it != m_Impl->Sources.end() && it->second.V && it->second.V->Streamed;
    }

    void AudioEngine::SetVehicleQuery(VehicleQuery query) { m_Impl->VehicleQ = std::move(query); }

    bool AudioEngine::VehicleSound(entt::entity e, float& pitch, float& volume, float& skid) const {
        auto it = m_Impl->Vehicles.find(e);
        if (it == m_Impl->Vehicles.end()) return false;
        pitch = std::max(it->second.Pitch, 0.0f);
        volume = it->second.Volume;
        skid = it->second.SkidVolume;
        return true;
    }

    bool AudioEngine::PlayMusic(const std::string& path, const MusicPlayOptions& o, std::string* error) {
        Impl& I = *m_Impl;
        if (o.Intensity >= 0.0f) { I.Intensity = I.IntensityTarget = std::clamp(o.Intensity, 0.0f, 1.0f); }
        if (I.Music && !I.Music->Stopping && I.Music->Def.Path == path) { I.Music->Volume = std::max(o.Volume, 0.0f); return true; }
        if (!I.Ready) { if (error) *error = "no audio device"; return false; }
        MusicTrackDef def;
        if (!I.LoadTrack(path, def, error)) return false;
        auto m = std::make_unique<MusicTrack>();
        m->Def = def;
        m->Volume = std::max(o.Volume, 0.0f);
        for (const MusicLayerDef& l : def.Layers) {
            auto v = I.Load(l.Sound, false, AudioBus::Music);
            if (v) {
                ma_sound_set_looping(&v->Sound, def.Loop ? MA_TRUE : MA_FALSE);
                ma_sound_set_volume(&v->Sound, 0.0f);
            }
            m->Voices.push_back(std::move(v));
            m->Override.push_back(1.0f);
            m->Level.push_back(MusicLayerWeight(l, I.Intensity));
        }
        Voice* lead = m->Lead();
        if (!lead) { if (error) *error = "none of the music's sounds load ('" + path + "')"; return false; }
        float len = 0.0f;
        ma_sound_get_length_in_seconds(&lead->Sound, &len);
        m->Length = len;
        for (auto& v : m->Voices) {
            float l2 = 0.0f;
            if (v && ma_sound_get_length_in_seconds(&v->Sound, &l2) == MA_SUCCESS && std::fabs(l2 - len) > 0.01f)
                ENGINE_WARN("Music '{}': its layers differ in length ({:.3f} s vs {:.3f} s): they drift apart when looping", path, l2, len);
        }
        const ma_uint64 at = I.Boundary(o.Sync);
        I.RetireCurrent(at, o.Fade);
        m->StartAt = at;
        m->FadeAt = at;
        m->FadeLen = (ma_uint64)(std::max(o.Fade, 0.0f) * I.Rate());
        m->FadeFrom = m->FadeLen > 0 ? 0.0f : 1.0f;
        m->FadeTo = 1.0f;
        for (auto& v : m->Voices) if (v) { ma_sound_set_start_time_in_pcm_frames(&v->Sound, at); ma_sound_start(&v->Sound); }
        I.Music = std::move(m);
        return true;
    }

    void AudioEngine::StopMusic(float fade, MusicSync sync) {
        Impl& I = *m_Impl;
        if (!I.Ready || !I.Music) return;
        I.RetireCurrent(I.Boundary(sync), fade);
    }

    void AudioEngine::SetMusicIntensity(float intensity, float seconds) {
        Impl& I = *m_Impl;
        I.IntensityTarget = std::clamp(intensity, 0.0f, 1.0f);
        I.IntensityRate = seconds > 0.0f ? 1.0f / seconds : 0.0f;
        I.LayerFade = std::max(seconds, 0.0f);
    }

    bool AudioEngine::SetMusicLayer(const std::string& layer, float volume, float seconds) {
        Impl& I = *m_Impl;
        if (!I.Music) return false;
        for (size_t i = 0; i < I.Music->Def.Layers.size(); i++)
            if (I.Music->Def.Layers[i].Name == layer) {
                I.Music->Override[i] = std::max(volume, 0.0f);
                I.LayerFade = std::max(seconds, 0.0f);
                return true;
            }
        return false;
    }

    bool AudioEngine::PlayStinger(const std::string& path, MusicSync sync, float volume, std::string* error) {
        Impl& I = *m_Impl;
        if (!I.Ready) { if (error) *error = "no audio device"; return false; }
        I.ReapOneShots();
        auto v = I.Load(path, false, AudioBus::Music);
        if (!v) { if (error) *error = "can't load '" + path + "'"; return false; }
        ma_sound_set_volume(&v->Sound, std::max(volume, 0.0f));
        v->StartAt = I.Boundary(sync);
        ma_sound_set_start_time_in_pcm_frames(&v->Sound, v->StartAt);
        ma_sound_start(&v->Sound);
        I.OneShots.push_back(std::move(v));
        return true;
    }

    MusicState AudioEngine::GetMusicState() const {
        const Impl& I = *m_Impl;
        MusicState s;
        s.Intensity = I.Intensity;
        s.IntensityTarget = I.IntensityTarget;
        s.Fading = (int)I.MusicFading.size();
        if (!I.Music) return s;
        const MusicTrack& m = *I.Music;
        s.Track = m.Def.Path;
        const bool started = m.Started || I.Now() >= m.StartAt;   // (now, not as of the last Update)
        s.Pending = !started;
        s.Playing = started && !m.Stopping;
        s.Time = started ? m.LiveTime() : 0.0;
        s.Length = (float)m.Length;
        s.Bpm = m.Def.Bpm;
        s.BeatsPerBar = m.Def.BeatsPerBar;
        const double beats = s.Time * m.Def.Bpm / 60.0;
        s.Beat = (int)std::floor(beats + 1e-6);
        s.Bar = s.Beat / std::max(m.Def.BeatsPerBar, 1);
        for (size_t i = 0; i < m.Def.Layers.size(); i++)
            s.Layers.push_back({ m.Def.Layers[i].Name, m.Level[i], MusicLayerWeight(m.Def.Layers[i], I.IntensityTarget) * m.Override[i] });
        return s;
    }

    std::vector<MusicEvent> AudioEngine::TakeMusicEvents() { std::vector<MusicEvent> e; e.swap(m_Impl->MusicEvents); return e; }

    uint32_t AudioEngine::VoiceCount() const {
        uint32_t n = (uint32_t)(m_Impl->OneShots.size() + m_Impl->Sources.size());
        for (const auto& [e, v] : m_Impl->Vehicles) n += (v.Engine ? 1 : 0) + (v.Skid ? 1 : 0);
        if (m_Impl->Music) for (const auto& v : m_Impl->Music->Voices) n += v ? 1 : 0;
        for (const auto& m : m_Impl->MusicFading) for (const auto& v : m->Voices) n += v ? 1 : 0;
        return n;
    }

    uint32_t AudioEngine::VoiceCount(AudioBus bus) const {
        uint32_t n = 0;
        for (const auto& v : m_Impl->OneShots) if (v->Bus == bus) n++;
        for (const auto& [e, s] : m_Impl->Sources) if (s.V && s.Bus == bus) n++;
        if (bus == AudioBus::SFX) for (const auto& [e, v] : m_Impl->Vehicles) n += (v.Engine ? 1 : 0) + (v.Skid ? 1 : 0);
        if (bus == AudioBus::Music) {
            if (m_Impl->Music) for (const auto& v : m_Impl->Music->Voices) n += v ? 1 : 0;
            for (const auto& m : m_Impl->MusicFading) for (const auto& v : m->Voices) n += v ? 1 : 0;
        }
        return n;
    }

} // namespace Engine

namespace Engine {
    std::vector<AudioStarted> AudioEngine::TakeStarted() { return std::exchange(m_Impl->Started, {}); }
    glm::vec3 AudioEngine::ListenerPosition() const { return m_Impl->Listener; }
    glm::vec3 AudioEngine::ListenerForward() const { return m_Impl->ListenerFwd; }
}
