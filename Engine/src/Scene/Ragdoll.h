#pragma once
#include "Scene/Components.h"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <string>
#include <vector>

// Ragdolls (RagdollComponent): where each part's body goes for a pose, fitting parts to a skeleton, and posing the
// bones from the bodies. Shared by PhysicsWorld (building the bodies), the editor (drawing them) and Scene (the pose).
namespace Engine {

    class Model;

    // One part's body as it would be built from a pose (world space)
    struct RagdollBodyDesc {
        int Part = 0;                 // index in RagdollComponent::Parts
        int Node = 0;                 // skeleton node
        int Parent = -1;              // index in the desc list (parents come first; -1 = the root)
        glm::vec3 Joint{ 0.0f };      // the bone: where the part hangs from its parent
        glm::vec3 End{ 0.0f };        // the far end of its body
        glm::quat Rotation{ 1, 0, 0, 0 };   // the body's frame: Y along Joint -> End, X following the bone's own X
        glm::vec3 Center{ 0.0f };     // the body's position (its shape is centred on it)
        float HalfLength = 0.0f;      // half of Joint -> End
        float Radius = 0.1f;
        RagdollShape Shape = RagdollShape::Capsule;
        float Mass = 1.0f;            // kg
        glm::mat4 BoneWorld{ 1.0f };  // the bone in world space (scaled like the model)
    };

    // The bodies for rc's parts in a pose (globals: model-space node matrices; modelToWorld: entity world x LocalOffset;
    // worldScale: the entity's scale, for radii and lengths). Parts naming bones the model lacks, or a bone twice, are
    // left out. The part with the topmost bone is the root; every other part hangs from the nearest part above its bone
    // (or from the root). Empty when no part names a bone.
    void RagdollBodies(const Model& model, const std::vector<glm::mat4>& globals, const glm::mat4& modelToWorld,
                       float worldScale, const RagdollComponent& rc, std::vector<RagdollBodyDesc>& out);

    // Fit parts to the model's skeleton at rest (localOffset = the Mesh Renderer's): the pelvis (the first bone where the
    // skeleton branches), every branching bone (a chest), and every bone long enough to be a limb segment; radii from
    // the skinned vertices around each, mass from their volumes, limits by role. Replaces rc.Parts and sets rc.Mass.
    // Returns the number of parts (0: the model has no skeleton).
    int FitRagdoll(const Model& model, const glm::mat4& localOffset, RagdollComponent& rc);

    // Pose the bones from the bodies: each part's node takes rc.PartWorld (world -> model by worldToModel), blended with
    // the animated pose (rc.AnimGlobals) by rc.Weight; the nodes below keep their animated place relative to their
    // parent. Writes globals (model space). Does nothing (returns false) unless the runtime state is complete.
    bool ApplyRagdollPose(const Model& model, const glm::mat4& worldToModel, const RagdollComponent& rc,
                          std::vector<glm::mat4>& globals);

    const char* RagdollShapeName(RagdollShape s);
    bool RagdollShapeFromName(const std::string& name, RagdollShape& out);

} // namespace Engine
