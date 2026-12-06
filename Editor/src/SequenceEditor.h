#pragma once
#include <imgui.h>
#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include "Runtime/Sequence.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine { class Scene; class ScriptEngine; }

// The Sequencer window: cinematic sequences (Engine/src/Runtime/Sequence.h, Assets/Sequences/*.json) on a timeline.
// Tracks on the left (transform / camera / animation / audio / event / visibility / sequence), their keys as diamonds on the
// right; the playhead on the ruler. Preview applies the sequence at the playhead to the scene (transforms, the camera,
// visibility) and puts everything back when it ends (the scene's undo history waits meanwhile); Camera view looks
// through the sequence's camera. Key (K) keys the selected transform track's entity where it is now: move the
// object (or the camera) at the playhead, then press K. While playing, Play in game runs it through the script engine
// and the playhead follows it; unsaved edits are what plays.
//
// Timeline: click or drag the ruler to move the playhead; click a key to select it, drag to move it in time (snaps to
// 1/30 s, Alt: free); double-click a track row to add a key there; Delete removes the selected key; wheel zooms about
// the pointer, middle or right drag pans. Ctrl+S saves, Ctrl+Z / Ctrl+Y undo / redo while the window has focus.
class SequenceEditor {
public:
    struct Context {
        Engine::Scene* Scene = nullptr;
        entt::entity Selected = entt::null;
        std::vector<entt::entity> Selection;        // every selected entity (K keys each one's transform track)
        bool Playing = false;                       // the game is running (Play mode)
        Engine::ScriptEngine* Scripts = nullptr;
        std::function<std::vector<std::string>(entt::entity)> ClipsOf;   // an animator's clip names
    };

    explicit SequenceEditor(std::string assetDir);

    void Draw(bool* open, const Context& ctx, float dt);
    void Open(const std::string& path);         // "Sequences/intro.json"
    void Reopen(const std::string& path) { Load(path); }
    void New();
    bool IsFocused() const { return m_Focused; }
    bool IsDirty() const;
    const std::string& Path() const { return m_Path; }
    bool SaveIfNamed();

    // Preview: the scene shows the sequence at the playhead. The editor keeps its undo history still meanwhile and ends
    // the preview (everything put back) before Play, saving, loading or undo.
    bool Previewing() const { return m_Previewing; }
    void EndPreview(Engine::Scene& scene);
    bool WantsCameraView() const { return m_Previewing && m_CameraView; }   // look through the sequence's camera
    void PreviewAt(Engine::Scene& scene, float t) { if (!m_Previewing) BeginPreview(scene); m_Time = t; }   // test hook

    // Keys every selected entity's transform track at the playhead (made when missing); how many were keyed
    int KeySelection(const Context& ctx);
    // Recording (Play mode): the selection (else the selected track's entity) recorded through the script engine from
    // the playhead on; finishing merges the tracks in (a track for the same entity loses its keys over that span)
    bool Recording() const { return m_RecordId != 0; }
    bool StartRecording(const Context& ctx);
    void FinishRecording(Engine::ScriptEngine& scripts);   // also called by the editor before Stop
    // Merges recorded transform tracks starting at `start` (one undo step); keys added
    int MergeRecording(std::vector<Engine::SeqTrack> tracks, float start, float length);
    // Test hooks
    Engine::Sequence& Seq() { return m_Seq; }
    void Discard() { m_Seq = Engine::Sequence{}; m_Path.clear(); m_SavedText = Text(); m_SelTrack = m_SelKey = -1; m_Revision++; ResetHistory(); }
    void SetTime(float t) { m_Time = t; }

private:
    // file
    bool Load(const std::string& path);
    bool SaveTo(const std::string& path);
    std::vector<std::string> ListFiles() const;

    // undo
    std::string Text() const;
    void Commit();
    void Undo();
    void Redo();
    void ResetHistory();

    // preview
    void BeginPreview(Engine::Scene& scene);
    void ApplyPreview(Engine::Scene& scene);

    // editing
    void AddTrack(Engine::SeqTrackKind kind, const Context& ctx);
    int AddKey(int track, float t, const Context& ctx);    // index of the new (or updated) key
    void FillKey(const Engine::SeqTrack& track, Engine::SeqKey& k, const Context& ctx, bool fresh) const;
    void DeleteSelectedKey();
    float Snap(float t) const;

    // drawing
    void DrawMenuBar(const Context& ctx);
    void DrawToolbar(const Context& ctx, float dt);
    void DrawTimeline(const Context& ctx);
    void DrawProperties(const Context& ctx);
    void DrawPopups();
    bool InputString(const char* label, std::string& s);
    bool EntityCombo(const char* label, std::string& name, const Context& ctx, bool camerasOnly = false);

    std::string m_AssetDir;
    std::string m_Path;
    Engine::Sequence m_Seq;
    std::string m_SavedText;
    std::vector<std::string> m_History;
    int m_HistoryPos = -1;
    bool m_WantCommit = false;
    int m_Revision = 0;                         // bumps with every change (preview re-applies)

    // view
    float m_Time = 0.0f;                        // the playhead
    float m_ViewStart = -0.3f;                  // seconds at the timeline's left edge (a key at 0 shows whole)
    float m_PxPerSec = 80.0f;
    bool m_PreviewPlaying = false;
    int m_SelTrack = -1, m_SelKey = -1;
    int m_DragTrack = -1, m_DragKey = -1;
    float m_DragGrab = 0.0f;                    // pointer time minus key time when the drag began
    bool m_Scrubbing = false;
    bool m_Focused = false;

    // preview state
    bool m_Previewing = false, m_CameraView = true;
    int m_AppliedRevision = -1;
    float m_AppliedTime = -1.0f;
    struct Saved {
        glm::vec3 Position, Rotation, Scale;
        bool HasCamera = false, Primary = false;
        float Fov = 60.0f;
        bool HasMesh = false, Hidden = false;
    };
    std::unordered_map<uint64_t, Saved> m_Saved;   // by IDComponent: what preview changes, as it was
    // sub-sequences (sequence tracks), read from their files and kept until a file changes; the open file itself: none
    struct CachedSub { std::filesystem::file_time_type Time; std::shared_ptr<const Engine::Sequence> Seq; };
    std::unordered_map<std::string, CachedSub> m_Subs;
    Engine::SeqLoad m_Load;
    std::shared_ptr<const Engine::Sequence> LoadSub(const std::string& path);
    void KeepTargets(Engine::Scene& scene);                // what the preview will change (sub-sequences' targets too)
    bool BezierEditor(glm::vec4& h);                       // the curve of a "bezier" ease, its two handles dragged

    // Curves: the selected transform track's values over time (as it plays: eases, the curved path), keys as points to drag
    // up and down. Channels: position x y z, rotation x y z (degrees), scale x y z, field of view.
public:
    static constexpr int kCurveChannels = 10;
    // A channel's value of the sampled track at t (rotation unwrapped near `near`, degrees)
    static float CurveValue(const Engine::SeqTrack& tr, float t, int channel, float nearValue);
    static glm::vec3 CurveRotation(const Engine::SeqTrack& tr, float t, const glm::vec3& nearDegrees);   // x y z, unwrapped
    static float& KeyChannel(Engine::SeqKey& k, int channel);
    bool CurveView() const { return m_CurveView; }
    void SetCurveView(bool on) { m_CurveView = on; }
    void SetSelection(int track, int key) { m_SelTrack = track; m_SelKey = key; }
    // Test hook: drag a key's channel to a value as the panel does (one undo step); false if not a transform key
    bool SetKeyChannel(int track, int key, int channel, float value);
private:
    void DrawCurves(const Context& ctx);
    bool m_CurveView = false;
    bool m_CurveOn[kCurveChannels] = { true, true, true, false, false, false, false, false, false, false };
    int m_CurveDragKey = -1, m_CurveDragChannel = -1;
    float m_CurveMin = 0.0f, m_CurveMax = 1.0f;            // the value range shown (fitted, frozen while dragging)

    // dialogs
    std::string m_PendingOpen;
    bool m_PendingNew = false, m_AskUnsaved = false, m_AskSaveAs = false;
    char m_SaveAsName[64] = {};
    int m_RecordId = 0;                         // a recording in the script engine (Play mode)
    float m_RecordStart = 0.0f;                 // the playhead when it began
    std::string m_Status;
    float m_StatusUntil = 0.0f;
};
