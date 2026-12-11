#pragma once
// Motion matching (roadmap Phase 3 item 8): instead of a hand-made graph of states and blends, every frame of a set of
// clips goes into a database of features (where the feet and hips are and how they move, and where the body will be
// and face over the next second), and the character plays whichever frame best matches its current pose and the path
// it is asked to take, jumping there with a short cross-fade (MotionMatchingComponent, run by the script engine).
#include <glm/glm.hpp>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class Model;
    struct MotionMatchingComponent;

    struct MotionDatabase {
        static constexpr float kFps = 30.0f;                       // frames a second taken from each clip
        static constexpr int kFuture = 3;                          // trajectory points
        static constexpr float kFutureTimes[kFuture] = { 0.33f, 0.67f, 1.0f };

        struct ClipInfo {
            std::string Name;
            int Index = -1;               // in the model
            float Duration = 0.0f;
            int First = 0, Count = 0;     // its frames
            bool RootMotion = false;      // the clip moves its root bone (else it is in place)
            glm::vec3 Velocity{ 0.0f };   // in place: the body's velocity (entity space), measured from planted feet or given
            float Speed = 0.0f;           // |Velocity| (root motion: the mean speed of the root)
        };
        struct Frame { int Clip = 0; float Time = 0.0f; };

        std::vector<ClipInfo> Clips;
        std::vector<int> Bones;                                    // feature bones (model nodes)
        std::vector<std::string> BoneNames;
        std::vector<Frame> Frames;
        int Dim = 0;                                               // features a frame
        std::vector<float> Features;                               // Frames x Dim, normalised and weighted
        std::vector<float> Mean, Scale;                            // raw -> normalised: (x - Mean) * Scale
        std::vector<glm::vec3> BodyVelocity;                       // per frame: the body's velocity in it (facing +Z)
        glm::vec3 Forward{ 0.0f, 0.0f, 1.0f };                     // the way the model walks (entity space, level)

        // Feature layout: per bone position (3), per bone velocity (3), trajectory positions (2 each), directions (2 each)
        int PoseDims() const { return (int)Bones.size() * 6; }
        int TrajectoryOffset() const { return PoseDims(); }

        // The nearest frame to a normalised query (Dim floats); its cost (squared distance). -1 if empty.
        int Nearest(const float* query, float& cost) const;
        float Cost(int frame, const float* query) const;
        // The frame of a clip at a time (nearest sample; looping)
        int FrameAt(int clip, float time) const;
        int ClipByName(const std::string& name) const;
        // Raw trajectory features (positions, then directions, entity frame at the start) into normalised ones
        void NormaliseTrajectory(const float* raw, float* out) const;
    };

    // Build the database of a skinned model's clips with the component's settings (clips, bones, clip speeds, weights).
    // localOffset: the Mesh Renderer's (model space -> entity space). Null + error when nothing can be built.
    std::shared_ptr<const MotionDatabase> BuildMotionDatabase(const Model& model, const glm::mat4& localOffset,
        const MotionMatchingComponent& settings, std::string& error);

    // The feature bones picked when none are named: the topmost node of each chain named like a foot, paw, ankle or
    // hand (four-legged models), and the hips (hip / pelvis)
    std::vector<int> AutoMotionBones(const Model& model);

} // namespace Engine
