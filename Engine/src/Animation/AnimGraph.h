#pragma once
#include "Renderer/Model.h"
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    struct AnimatorComponent;
    struct AnimGraphLayerState;

    // An animation graph (Assets/AnimGraphs/<name>.json, edited in the editor's AnimGraph Editor): parameters, and
    // layers that each run a state machine. An Animator with Graph set plays it instead of its Clip.
    //
    //   Parameters  float, int, bool or trigger (a bool that a transition using it resets). Scripts set them
    //               (e.animator:set("speed", 2), :trigger("jump")); the editor can too while playing.
    //   Layers      the first is the base pose; each further one replaces (or, Additive, adds to) the pose of its
    //               Mask (a bone and everything below it; "" = the whole skeleton) by Weight x WeightParam.
    //   States      play a clip, or a 1D blend space: clips placed along a parameter (walk at 1, run at 4), the two
    //               around its value blended and kept in step (one shared phase, so feet stay matched), or a 2D
    //               blend space: clips placed on a plane of two parameters (strafe x, forward y), weighted by
    //               gradient band interpolation (AnimBlend2DWeights) and kept in step the same way. A blend point
    //               can hold another blend space instead of a clip (a blend tree: walk / run by speed, each of them
    //               a lean left / straight / right by turn); it all flattens into one weighted list of clips that
    //               share the state's phase (AnimStateClipWeights).
    //   Sub-graphs  a Machine state holds a state machine of its own (AnimState::Sub: Entry, Any State, states,
    //               transitions; up to kMaxMachineDepth levels) and plays whatever it is in. Its inner transitions
    //               may go to Exit, which marks the machine done (it keeps playing that state); a transition out of
    //               the machine with an exit time waits for that (any exit time value), one without leaves from
    //               any inner state when its conditions hold. Entering the machine starts it at its entry state.
    //               A machine can be shared: MachineFile names a graph file (marked SubGraph) whose first layer is the
    //               machine, so one Locomotion machine serves many graphs and layers. ResolveAnimGraph (ResourceLibrary
    //               does it when loading) copies it into Sub and adds the file's parameters the graph lacks.
    //   Transitions from a state (or from Any State) to another when all conditions hold and, with an exit time,
    //               once the state's phase has passed it; the two states cross-fade over Duration seconds.
    //               Triggers in the conditions are reset when it is taken. Entering a state sends scripts
    //               on_anim_event(self, "enter", <state name>).
    enum class AnimParamType : int { Float = 0, Int = 1, Bool = 2, Trigger = 3 };
    struct AnimParam {
        std::string Name;
        AnimParamType Type = AnimParamType::Float;
        float Default = 0.0f;
    };

    // Greater / Less / Equal / NotEqual compare with Value; IsTrue / IsFalse test a bool or trigger (or a number != 0)
    enum class AnimCondOp : int { Greater = 0, Less = 1, Equal = 2, NotEqual = 3, IsTrue = 4, IsFalse = 5 };
    struct AnimCondition {
        std::string Param;
        AnimCondOp Op = AnimCondOp::Greater;
        float Value = 0.0f;
    };

    enum class AnimStateKind : int { Clip = 0, Blend1D = 1, Blend2D = 2, Machine = 3 };
    // How a 2D blend weighs its clips (gradient bands, Johansen 2009):
    //   Directional  in polar terms about the origin (speed and heading): for locomotion, where the points are
    //                velocities (idle at 0, walks in four or eight directions, runs further out). Between two
    //                directions the speed is kept, where averaging the vectors would shorten it.
    //   Cartesian    plain X / Y distances: for parameters that aren't a direction (lean x aim, mood x energy)
    enum class AnimBlend2DMode : int { Directional = 0, Cartesian = 1 };

    struct AnimBlendSpace;
    struct AnimBlendPoint {
        std::string Clip;
        float Threshold = 0.0f;          // where along the blend parameter this clip plays alone
        float Speed = 1.0f;              // playback speed of this clip at that point (a nested blend: x its own speeds)
        glm::vec2 Position{ 0.0f };      // Blend2D: where on the (BlendParam, BlendParamY) plane this clip plays alone
        // Cycle offset, 0..1 of the clip, added to the state's shared phase (looping states): lines up clips that
        // start on different feet, so the blend steps with one foot instead of averaging two into a shuffle.
        // (A nested blend: added to its own points' offsets.)
        float Offset = 0.0f;
        // A blend tree: one entry = a blend space plays at this point instead of Clip (its weights times this point's,
        // its clips in step with the rest of the state). Empty = the clip.
        std::vector<AnimBlendSpace> Nested;
        bool IsNested() const { return !Nested.empty(); }
    };
    // A blend space nested at a blend point (Blend1D or Blend2D, with the same meaning as on a state)
    struct AnimBlendSpace {
        AnimStateKind Kind = AnimStateKind::Blend1D;
        std::string BlendParam, BlendParamY;
        AnimBlend2DMode Mode = AnimBlend2DMode::Directional;
        std::vector<AnimBlendPoint> Points;
    };
    constexpr int kMaxBlendDepth = 4;    // nesting levels below a state (deeper ones play nothing; Issues says so)
    struct AnimGraphLayer;
    constexpr int kMaxMachineDepth = 4;  // machines inside machines below a layer (deeper ones play the rest pose)
    struct AnimState {
        int Id = 0;                      // unique in its layer; transitions refer to it
        std::string Name = "State";
        AnimStateKind Kind = AnimStateKind::Clip;
        std::string Clip;                // Clip
        std::string BlendParam;          // Blend1D, and Blend2D's X
        std::string BlendParamY;         // Blend2D's Y
        AnimBlend2DMode Mode = AnimBlend2DMode::Directional;   // Blend2D
        std::vector<AnimBlendPoint> Points;   // Blend1D (any order, sorted by threshold when used) and Blend2D
        bool IsBlend() const { return Kind == AnimStateKind::Blend1D || Kind == AnimStateKind::Blend2D; }
        // Machine: one entry, the state machine it runs (an AnimGraphLayer whose Mask / Weight / Additive / Name are
        // unused). Speed and SpeedParam multiply its states' speeds; Loop is unused.
        std::vector<AnimGraphLayer> Sub;
        bool IsMachine() const { return Kind == AnimStateKind::Machine && !Sub.empty(); }
        // A shared machine: the graph file ("AnimGraphs/x.json") whose first layer it runs. Only the path is saved; Sub is
        // the resolved copy (ResolveAnimGraph), empty in a graph as read from its file (the editor's).
        std::string MachineFile;
        bool IsShared() const { return Kind == AnimStateKind::Machine && !MachineFile.empty(); }
        float Speed = 1.0f;
        std::string SpeedParam;          // optional: the speed is also multiplied by this parameter
        bool Loop = true;
        glm::vec2 Pos{ 0.0f };           // editor canvas position
    };

    struct AnimTransition {
        int From = -1;                   // a state id, or AnyState
        int To = 0;                      // a state id, or Exit (inside a machine)
        float Duration = 0.25f;          // cross-fade seconds
        bool HasExitTime = false;
        float ExitTime = 1.0f;           // the From state's phase (0..1 of its length) it waits for
        std::vector<AnimCondition> Conditions;   // all must hold (none: just the exit time)
        static constexpr int AnyState = -1;
        static constexpr int Exit = -2;
    };

    struct AnimGraphLayer {
        std::string Name = "Base";
        std::string Mask;                // a bone: it and its children ("" = everything); ignored on the base layer
        float Weight = 1.0f;
        std::string WeightParam;         // optional: weight x this parameter (0..1), so scripts can fade the layer
        bool Additive = false;           // add the motion relative to the state's first frame (not on the base layer)
        int Entry = 0;                   // the state it starts in
        std::vector<AnimState> States;
        std::vector<AnimTransition> Transitions;
        glm::vec2 EntryPos{ 40.0f, 80.0f }, AnyPos{ 40.0f, 200.0f };   // editor canvas positions
        glm::vec2 ExitPos{ 40.0f, 320.0f };   // the Exit node (inside a machine)

        const AnimState* Find(int id) const;
        AnimState* Find(int id);
        int NewId() const;
    };

    struct AnimGraph {
        std::vector<AnimParam> Params;
        std::vector<AnimGraphLayer> Layers;
        // Meant to be used inside other graphs (a Machine state's MachineFile): its first layer may go to Exit
        bool SubGraph = false;
        // Resolved graphs: every machine file it uses, directly or through others (not saved)
        std::vector<std::string> Uses;

        const AnimParam* FindParam(const std::string& name) const;
        nlohmann::json ToJson() const;
        static AnimGraph FromJson(const nlohmann::json& j);      // throws on malformed values
        static std::shared_ptr<AnimGraph> Load(const std::string& path, std::string* error = nullptr);
        bool Save(const std::string& path) const;
        // Mistakes worth showing (missing clips or parameters, unreachable states, transitions that never fire).
        // clips: the clips of the model it is meant for (null: not checked). where: "layer:state" per issue (optional).
        std::vector<std::string> Issues(const std::vector<std::string>* clips = nullptr) const;
    };

    // Fill in shared machines (AnimState::MachineFile) with a copy of the first layer of each file `load` returns (itself
    // resolved already), add the parameters of those files that g lacks, and list the files in g.Uses. A file that
    // can't be loaded leaves the state empty (it plays the rest pose) and adds a line to problems.
    void ResolveAnimGraph(AnimGraph& g, const std::function<std::shared_ptr<const AnimGraph>(const std::string&)>& load,
                          std::vector<std::string>* problems = nullptr);

    // Advance a clip's time by `step` seconds and report the events it crossed into an.Fired (an Animator's events,
    // and "end" when a non-looping clip reaches its end). Looping clips wrap in either direction.
    float AdvanceClip(AnimatorComponent& an, const Model& model, int clip, const std::string& clipName,
                      float time, float step, bool loop);

    // The weight of each point (out[i] for points[i], summing to 1) of a 2D blend at `at`. Each point gets a band
    // against every other one (its weight falls to 0 at the other point) and keeps the smallest; beyond the
    // outermost points the nearest keep the weight. Points on the same spot share it.
    void AnimBlend2DWeights(const std::vector<glm::vec2>& points, glm::vec2 at, AnimBlend2DMode mode, std::vector<float>& out);
    // The weight of each of a state's Points with the animator's parameter values now (empty for a clip state); a
    // nested point's weight is its whole blend space's
    void AnimStateWeights(const AnimState& s, const AnimGraph& g, const AnimatorComponent& an, std::vector<float>& out);
    // The same for a nested blend space's points
    void AnimBlendSpaceWeights(const AnimBlendSpace& b, const AnimGraph& g, const AnimatorComponent& an, std::vector<float>& out);
    // Every clip the state plays now with its share (nested blends multiplied out; one clip may come more than once
    // from different branches, summed here). Weights under 0.001 at any level are left out, the rest renormalised.
    void AnimStateClipWeights(const AnimState& s, const AnimGraph& g, const AnimatorComponent& an,
                              std::vector<std::pair<std::string, float>>& out);

    // What the base layer's leading clip did this frame (root motion follows it)
    struct AnimGraphBase {
        int Clip = -1;                   // the clip with the most weight in the base layer's current state
        float PrevTime = 0.0f, Time = 0.0f, Step = 0.0f;   // seconds in that clip
        bool Loop = true;
    };

    // Run an.GraphData for dt seconds (0: just pose it, as in Edit mode): take transitions, advance every layer,
    // and blend the layers into pose (one NodePose per model node). Fills in missing parameters with their
    // defaults and keeps an.GraphLayers (the runtime state) in step with the graph.
    void EvaluateAnimGraph(AnimatorComponent& an, const Model& model, float dt, std::vector<Model::NodePose>& pose,
                           AnimGraphBase& base);

    // The current state's name in layer `layer` ("" if none), for scripts and the editor
    std::string AnimGraphStateName(const AnimatorComponent& an, size_t layer);
    // The same down through machines: "Combat/Attack"
    std::string AnimGraphStatePath(const AnimatorComponent& an, size_t layer);
    // The innermost state playing in the layer and its runtime (a machine's current state, and so on); false if none
    bool AnimGraphInnermost(const AnimatorComponent& an, size_t layer, const AnimState*& state, const AnimGraphLayerState*& rt);
    // Force a state (cross-fade over `blend` seconds); a path "Combat/Attack" enters the machine Combat (unless it
    // is already in it) and then its state Attack. False if no state has that name.
    bool AnimGraphPlayState(AnimatorComponent& an, size_t layer, const std::string& state, float blend);

} // namespace Engine
