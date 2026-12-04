#pragma once
// Cloth and soft bodies on Jolt's soft bodies (ClothComponent; Scene/Cloth builds the shape). Owned by PhysicsWorld
// (PhysicsWorld.cpp calls Sync before the steps, BeforeStep / AfterStep around every fixed step and Write after them).
// Jolt types stay in Cloth.cpp.
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace JPH { class PhysicsSystem; }

namespace Engine {

    class Scene;

    struct ClothState {
        uint32_t Vertices = 0, Pinned = 0;
        glm::vec3 Center{ 0.0f };      // the mean of the vertices (world)
        glm::vec3 Velocity{ 0.0f };    // their mean velocity
        glm::vec3 Min{ 0.0f }, Max{ 0.0f };   // world box
        uint32_t Triangles = 0, Torn = 0;     // left / torn out
    };

    // A cloth started or stopped touching another body (soft body contacts: one per pair, whichever vertices touch)
    struct ClothContactChange {
        entt::entity Cloth = entt::null, Other = entt::null;
        bool Begin = true;
        bool Sensor = false;           // the other body is a sensor (a trigger)
        glm::vec3 Point{ 0.0f }, Normal{ 0.0f };   // the mean of the touching vertices' contact points; normal from the other body
    };

    class ClothSystem {
    public:
        // bodyToEntity: PhysicsWorld's map from body (index + sequence) to entity, kept up to date (ray casts report cloths)
        ClothSystem(JPH::PhysicsSystem& system, uint16_t layer, std::unordered_map<uint32_t, entt::entity>& bodyToEntity);
        ~ClothSystem();
        void Sync(Scene& scene);                     // bodies for new cloths, rebuilt when the shape changed, gone with them
        void BeforeStep(Scene& scene, float dt);     // pins follow the entity, the wind, live settings
        void AfterStep();                            // the vertices' new places
        void Write(Scene& scene, float alpha);       // into the live meshes, between the last two steps
        void Clear();                                // every body gone (Stop)

        bool State(entt::entity e, ClothState& out) const;
        bool VertexPosition(entt::entity e, uint32_t index, glm::vec3& out) const;   // world, after the last step
        void AddImpulse(entt::entity e, const glm::vec3& impulse);   // N*s spread over the free vertices
        // Tear out the triangles whose middle is within `radius` of a world point (after the next step); false if not simulated
        bool TearAt(entt::entity e, const glm::vec3& point, float radius);
        std::vector<ClothContactChange> TakeContacts();   // since the last call (main thread, between steps)

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };

} // namespace Engine
