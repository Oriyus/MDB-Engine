#pragma once
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <functional>
#include <string>
#include <vector>

namespace Engine {

    class Scene;
    struct PerceptionComponent;

    // Something heard: a sound that started (ScriptEngine feeds 3D SFX starts) or perception.noise
    struct PerceptionNoise {
        glm::vec3 Position{ 0.0f };
        float Radius = 10.0f;                      // heard within this (x the listener's HearingScale)
        entt::entity Source = entt::null;          // who made it (null: nobody known)
        std::string Kind;                          // "sound" for sounds (the clip in Clip), else the script's word
        std::string Clip;
    };

    // What the system reports (ScriptEngine turns them into events perception_noticed / perception_lost / perception_heard)
    struct PerceptionEvent {
        enum class Type { Noticed, Lost, Heard } What = Type::Noticed;
        entt::entity Entity = entt::null;          // who perceived
        entt::entity Target = entt::null;          // Noticed / Lost: whom; Heard: the noise's source
        glm::vec3 Position{ 0.0f };                // Lost: last known place; Heard: where the noise was
        std::string Sense;                         // Noticed: "sight" or "hearing"
        std::string Kind, Clip;                    // Heard
    };

    // AI perception over every PerceptionComponent (see Components.h): sight looks every LookPeriod seconds per
    // perceiver, hearing takes the noises queued since the last Update. Runs on the main thread in ScriptEngine::Update,
    // before the behaviour trees, so they see this frame's awareness.
    class PerceptionSystem {
    public:
        static constexpr float LookPeriod = 0.1f;
        // true when nothing solid lies between from and to (self ignored; hitting target, or past to, counts as clear)
        using RayClear = std::function<bool(const glm::vec3& from, const glm::vec3& to, entt::entity self, entt::entity target)>;

        void Noise(const PerceptionNoise& n) { m_Noises.push_back(n); }
        void Update(Scene& scene, float dt, const RayClear& clear, std::vector<PerceptionEvent>& out);
        void Clear() { m_Noises.clear(); }

        // How visible target is to self right now (0..1: the share of the three rays that reach it; 0 outside its
        // sight), ignoring teams. distance: eye to the target's origin.
        static float Visibility(Scene& scene, entt::entity self, const PerceptionComponent& p, entt::entity target,
                                const RayClear& clear, float* distance = nullptr);
        static glm::vec3 EyeOf(Scene& scene, entt::entity e, const PerceptionComponent& p);
        // Whether a perceiver of team `seer` perceives `target` (its team set and different)
        static bool Opposed(const std::string& seer, const std::string& target) { return !target.empty() && target != seer; }

    private:
        std::vector<PerceptionNoise> m_Noises;
    };

} // namespace Engine
