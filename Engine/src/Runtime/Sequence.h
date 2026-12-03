#pragma once

// Cinematic sequences: a timeline of tracks, played on a scene by SequencePlayer (owned by the script engine, Lua
// sequence.*) and edited in the editor's Sequencer window.
//
// File: Assets/Sequences/<name>.json
//   { "version": 1, "length": seconds,
//     "tracks": [ { "kind": "transform" | "camera" | "animation" | "audio" | "event" | "visibility",
//                   "target": entity name (transform, animation, visibility), "name": label, "spline": bool,
//                   "muted": bool, "keys": [ { "t": seconds, ...kind's fields... } ] } ] }
//   transform:  position [x,y,z], rotation [x,y,z] (degrees, local, as the Inspector shows), scale, fov (cameras,
//               0 = left alone), ease "linear" | "smooth" | "in" | "out" | "step" (how it goes on to the next key),
//               eases { "position" | "rotation" | "scale" | "fov": ease } (that value's own, overriding ease)
//   camera:     camera = the camera entity that becomes the view (a cut)
//   animation:  clip (a clip name, or a state path when the animator has a graph), blend, speed, loop
//   audio:      sound (Assets path), volume, bus, at (an entity: played there; else not positioned)
//   event:      event = name, data = an object (events.emit(name, data + { sequence, time }))
//   visibility: visible (the entity and its children shown or hidden, like e.visible)
// Targets are entity names, or names given bindings when played (sequence.play(path, { bindings = { Hero = e } })).
// Transform values are the target's local transform. Camera cuts make that camera the primary one and count
// Scene::CameraCuts (the apps reset temporal history on a cut); when the sequence ends or is stopped the camera
// that was primary before is put back (unless restore_camera = false).

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>
#include <entt/entt.hpp>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

    class Scene;

    enum class SeqTrackKind { Transform, Camera, Animation, Audio, Event, Visibility };
    enum class SeqEase { Linear, Smooth, Step, In, Out };   // In: starts slow (t x t), Out: ends slow
    enum class SeqValue { Position, Rotation, Scale, Fov };   // a transform key's values (each may have its own ease)
    constexpr int kSeqEases = 5, kSeqValues = 4;

    const char* SeqTrackKindName(SeqTrackKind kind);          // "transform" ...
    bool SeqTrackKindFromName(const std::string& name, SeqTrackKind& out);
    const char* SeqEaseName(SeqEase ease);
    bool SeqEaseFromName(const std::string& name, SeqEase& out);
    const char* SeqValueName(SeqValue v);                    // "position" ...
    float SeqEaseCurve(SeqEase ease, float s);               // 0..1 -> 0..1 (step: 0)
    bool SeqTrackHasTarget(SeqTrackKind kind);               // transform, animation, visibility

    struct SeqKey {
        float Time = 0.0f;
        // transform
        SeqEase Ease = SeqEase::Smooth;
        int8_t Eases[kSeqValues] = { -1, -1, -1, -1 };   // per value (SeqValue): its own ease, -1 = Ease
        SeqEase EaseOf(SeqValue v) const { const int e = Eases[(int)v]; return e < 0 ? Ease : (SeqEase)e; }
        glm::vec3 Position{ 0.0f };
        glm::vec3 Rotation{ 0.0f };     // degrees
        glm::vec3 Scale{ 1.0f };
        float Fov = 0.0f;               // a camera's field of view (0 = left alone)
        // camera: the camera; animation: clip / state; audio: sound; event: name
        std::string Text;
        std::string At;                 // audio: the entity it plays at ("" = not positioned)
        std::string Bus = "sfx";        // audio
        float Value = 1.0f;             // audio volume, animation speed
        float Blend = 0.2f;             // animation cross-fade (seconds)
        bool Flag = true;               // animation loop, visibility shown
        nlohmann::json Data = nlohmann::json::object();   // event data
    };

    struct SeqTrack {
        SeqTrackKind Kind = SeqTrackKind::Transform;
        std::string Target;             // transform / animation / visibility: the entity (a name or a binding)
        std::string Name;               // a label (optional)
        bool Spline = true;             // transform: positions on a Catmull-Rom curve through the keys
        bool Muted = false;
        std::vector<SeqKey> Keys;       // by time
        void Sort();
        std::string Label() const;      // Name, else "Kind: Target"
    };

    struct Sequence {
        float Length = 5.0f;
        std::vector<SeqTrack> Tracks;
        void Sort();
    };

    bool SequenceFromJson(const nlohmann::json& j, Sequence& out, std::string* error = nullptr);
    nlohmann::json SequenceToJson(const Sequence& s);
    bool LoadSequenceFile(const std::string& fullPath, Sequence& out, std::string* error = nullptr);
    bool SaveSequenceFile(const std::string& fullPath, const Sequence& s);   // temp file + rename

    struct SeqPose {
        glm::vec3 Position{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 Scale{ 1.0f };
        float Fov = 0.0f;
    };
    bool SampleTransformTrack(const SeqTrack& track, float t, SeqPose& out);   // false: no keys
    int KeyAtOrBefore(const SeqTrack& track, float t);                          // -1: none

    // A track target's entity: a binding, else the first entity of that name (entt::null if none)
    using SeqResolve = std::function<entt::entity(const std::string& name)>;
    SeqResolve SeqResolveByName(Scene& scene, const std::unordered_map<std::string, entt::entity>* bindings = nullptr);

    // The state of a sequence at t: transforms, the camera, visibility, and (animations = true) the clip each animation
    // track has reached. For seeking and the editor's preview. Returns the camera made primary (entt::null if none).
    entt::entity ApplySequenceState(const Sequence& s, float t, Scene& scene, const SeqResolve& resolve, bool animations);
    // Makes cam the primary camera (others not) and counts a cut if it changed
    void MakePrimaryCamera(Scene& scene, entt::entity cam);
    entt::entity PrimaryCamera(Scene& scene);   // the one the game camera would use

    // Records entities' local transforms while the game runs (Lua sequence.record, the Sequencer's Record) into
    // transform tracks: sampled Rate times a second (and at the start), then thinned (Finish) to the fewest keys whose
    // straight-line interpolation stays within the tolerances of every sample (Douglas-Peucker on time). The keys are
    // linear and the tracks not splined, so playing them back follows the samples.
    class SequenceRecorder {
    public:
        struct Target { std::string Name; entt::entity Entity = entt::null; };
        void Start(Scene& scene, std::vector<Target> targets, float rate);
        void Sample(Scene& scene, float dt);           // dt: real time since the last call
        bool Active() const { return m_Active; }
        float Time() const { return m_Time; }
        size_t Samples() const { return m_Samples.empty() ? 0 : m_Samples.front().size(); }
        // tolerances: metres (position, and scale), degrees (rotation, field of view)
        std::vector<SeqTrack> Finish(float positionTolerance = 0.01f, float angleTolerance = 0.5f);
    private:
        struct Sample_ { float Time; glm::vec3 Position; glm::quat Rotation; glm::vec3 Scale; float Fov; };
        void Take(Scene& scene);
        bool m_Active = false;
        float m_Rate = 30.0f, m_Time = 0.0f, m_SinceSample = 0.0f;
        std::vector<Target> m_Targets;
        std::vector<std::vector<Sample_>> m_Samples;   // per target
    };

    // What a player does for keys it crosses that only a host can do
    struct SequenceHooks {
        std::function<void(const SeqKey&, entt::entity at)> Sound;     // at = entt::null: not positioned
        std::function<void(const std::string& sequence, const SeqKey&)> Event;
    };

    class SequencePlayer {
    public:
        struct Options {
            float Speed = 1.0f;
            float Start = 0.0f;
            bool Loop = false;
            bool RestoreCamera = true;
            std::unordered_map<std::string, entt::entity> Bindings;
        };
        struct Ended { int Id; std::string Name; bool Stopped; };

        int Play(std::shared_ptr<const Sequence> seq, const std::string& name, Scene& scene, const Options& opts);
        bool Stop(int id, Scene& scene);                 // the camera goes back (if asked); no "ended" event
        int StopNamed(const std::string& name, Scene& scene);   // every play of that sequence; how many
        void StopAll(Scene& scene);
        void Clear() { m_Plays.clear(); }                // forget everything (the scene is being restored)
        bool Seek(int id, float t, Scene& scene);        // jump: state applied, keys in between not fired
        bool SetPaused(int id, bool paused);
        bool SetSpeed(int id, float speed);

        // Advance every play by dt; keys crossed fire in time order; finished plays are listed in `ended`
        void Update(Scene& scene, float dt, const SequenceHooks& hooks, std::vector<Ended>& ended);

        bool IsPlaying(int id) const;
        bool IsPlayingNamed(const std::string& name) const;
        float Time(int id) const;                        // -1 if not playing
        float TimeNamed(const std::string& name) const;  // the first play of that sequence, -1 if none
        float Length(int id) const;
        bool Paused(int id) const;
        std::vector<int> Ids() const;
        const std::string* NameOf(int id) const;

    private:
        struct Play_ {
            int Id = 0;
            std::string Name;
            std::shared_ptr<const Sequence> Seq;
            Options Opts;
            float Time = 0.0f;
            bool Fresh = true;           // keys at the start time fire on the first update
            bool Paused = false;
            entt::entity CameraBefore = entt::null;
            bool CameraChanged = false;
        };
        void Advance(Play_& p, Scene& scene, float from, float to, bool inclusiveFrom, const SequenceHooks& hooks);
        void Finish(Play_& p, Scene& scene);
        Play_* Find(int id);
        const Play_* Find(int id) const;

        std::vector<Play_> m_Plays;
        int m_NextId = 1;
    };

} // namespace Engine
