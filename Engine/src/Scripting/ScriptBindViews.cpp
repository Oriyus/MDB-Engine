// Lua bindings: component views (particles, trail, animator, audio source) (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindViewsApi() {
        sol::state& lua = *Lua;
        (void)lua;
        // ---- the Animator view handed out by e.animator
        // ---- the Particle Emitter view handed out by e.particles
        lua.new_usertype<ParticlesRef>("ParticleEmitter", sol::no_constructor,
            "emitting", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Emitting; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().Emitting = v; }),
            "rate", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Rate; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Rate = std::max(v, 0.0f); }),
            "fade_in", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().FadeIn; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().FadeIn = std::max(v, 0.0f); }),
            "softness", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Softness; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Softness = std::max(v, 0.0f); }),
            "emission", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Emission; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Emission = std::max(v, 0.0f); }),
            "gravity_scale", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().GravityScale; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().GravityScale = v; }),
            // colours: rgb (sRGB-style, like the pickers) + a separate alpha
            "start_color", sol::property(
                [](const ParticlesRef& p) { return glm::vec3(p.E.Get<ParticleEmitterComponent>().StartColor); },
                [](const ParticlesRef& p, const glm::vec3& v) { auto& c = p.E.Get<ParticleEmitterComponent>().StartColor; c = glm::vec4(v, c.a); }),
            "end_color", sol::property(
                [](const ParticlesRef& p) { return glm::vec3(p.E.Get<ParticleEmitterComponent>().EndColor); },
                [](const ParticlesRef& p, const glm::vec3& v) { auto& c = p.E.Get<ParticleEmitterComponent>().EndColor; c = glm::vec4(v, c.a); }),
            "count", sol::readonly_property([](const ParticlesRef& p) {     // a GPU emitter's: as read back, a few frames late
                const auto& pe = p.E.Get<ParticleEmitterComponent>();
                return (int)pe.Particles.size() + (pe.Gpu ? (int)pe.GpuAlive : 0);
            }),
            // the height of its lowest live particle (world; GPU emitters: read back a few frames late), nil with none
            "lowest", sol::readonly_property([this](const ParticlesRef& p) -> sol::optional<float> {
                const auto& pe = p.E.Get<ParticleEmitterComponent>();
                if (pe.Gpu && pe.Particles.empty()) { if (pe.GpuAlive) return pe.GpuLowest; return sol::nullopt; }
                if (pe.Particles.empty()) return sol::nullopt;
                const glm::mat4 world = ActiveScene->GetWorldMatrix(p.E.Handle);
                float low = 1e30f;
                for (const Particle& q : pe.Particles) low = std::min(low, pe.WorldSpace ? q.Position.y : (world * glm::vec4(q.Position, 1.0f)).y);
                return low;
            }),
            "gpu", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Gpu; },
                [](const ParticlesRef& p, bool v) { auto& pe = p.E.Get<ParticleEmitterComponent>(); if (pe.Gpu != v) { pe.Gpu = v; pe.GpuReset = true; } }),
            "max_particles", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().MaxParticles; },
                [](const ParticlesRef& p, int v) { p.E.Get<ParticleEmitterComponent>().MaxParticles = std::max(v, 1); }),
            "turbulence", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Turbulence; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Turbulence = v; }),
            "turbulence_scale", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().TurbulenceScale; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().TurbulenceScale = std::max(v, 0.01f); }),
            "stretch", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Stretch; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Stretch = std::max(v, 0.0f); }),
            "collide", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Collide; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().Collide = v; }),
            "bounce", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Bounce; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().Bounce = std::clamp(v, 0.0f, 1.0f); }),
            "lit", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Lit; },
                [](const ParticlesRef& p, sol::object v) {
                    p.E.Get<ParticleEmitterComponent>().Lit = v.is<bool>() ? (v.as<bool>() ? 1.0f : 0.0f) : std::clamp(v.as<float>(), 0.0f, 1.0f);
                }),
            "lit_per_pixel", sol::property(                  // lit per pixel on a ball-shaped normal (with lit > 0; desktop)
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().PerPixel; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().PerPixel = v; }),
            "cast_shadows", sol::property(                   // shadows in the sun's cascades, as dense as the opacity x shadow_density
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().CastShadows; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().CastShadows = v; }),
            "shadow_density", sol::property(
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().ShadowDensity; },
                [](const ParticlesRef& p, float v) { p.E.Get<ParticleEmitterComponent>().ShadowDensity = std::clamp(v, 0.0f, 4.0f); }),
            "sort", sol::property(                           // GPU "over" emitters: back to front (CPU ones always are)
                [](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().GpuSort; },
                [](const ParticlesRef& p, bool v) { p.E.Get<ParticleEmitterComponent>().GpuSort = v; }),
            "on_gpu", sol::readonly_property([](const ParticlesRef& p) { return p.E.Get<ParticleEmitterComponent>().Gpu && GpuParticlesAvailable(); }),
            // tests: the last sorted GPU draw read back: { count, back_to_front, farthest, nearest } (nil: not sorted)
            "gpu_order", [this](const ParticlesRef& p) -> sol::object {
                GpuParticleOrder o;
                if (!ReadGpuParticleOrder(p.E.Get<ParticleEmitterComponent>(), o)) return sol::make_object(*Lua, sol::lua_nil);
                return sol::make_object(*Lua, Lua->create_table_with("count", o.Count, "back_to_front", o.BackToFront,
                    "farthest", o.Farthest, "nearest", o.Nearest));
            },
            "burst", [](const ParticlesRef& p, sol::optional<int> n) {
                auto& pe = p.E.Get<ParticleEmitterComponent>();
                pe.PendingBurst += std::max(0, n.value_or(pe.Burst > 0 ? pe.Burst : 20));
            },
            "clear", [](const ParticlesRef& p) {
                auto& pe = p.E.Get<ParticleEmitterComponent>();
                pe.Particles.clear();
                pe.GpuReset = true;
                pe.GpuSpawn = 0;
            },
            "preset", [](const ParticlesRef& p, const std::string& name) {
                if (!ApplyParticlePreset(p.E.Get<ParticleEmitterComponent>(), name))
                    throw std::runtime_error("unknown particle preset \"" + name + "\"");
            });
        // ---- the Trail view handed out by e.trail
        auto trailF = [](float TrailComponent::* m, float lo) {
            return sol::property([m](const TrailRef& r) { return r.E.Get<TrailComponent>().*m; },
                                 [m, lo](const TrailRef& r, float v) { r.E.Get<TrailComponent>().*m = std::max(v, lo); });
        };
        lua.new_usertype<TrailRef>("Trail", sol::no_constructor,
            "time", trailF(&TrailComponent::Time, 0.01f),
            "width", trailF(&TrailComponent::Width, 0.0f),
            "end_width", trailF(&TrailComponent::EndWidth, 0.0f),
            "emission", trailF(&TrailComponent::Emission, 0.0f),
            "min_distance", trailF(&TrailComponent::MinDistance, 0.001f),
            "color", sol::property(
                [](const TrailRef& r) { return glm::vec3(r.E.Get<TrailComponent>().StartColor); },
                [](const TrailRef& r, const glm::vec3& v) { auto& c = r.E.Get<TrailComponent>().StartColor; c = glm::vec4(v, c.a); }),
            "end_color", sol::property(
                [](const TrailRef& r) { return glm::vec3(r.E.Get<TrailComponent>().EndColor); },
                [](const TrailRef& r, const glm::vec3& v) { auto& c = r.E.Get<TrailComponent>().EndColor; c = glm::vec4(v, c.a); }),
            "alpha", sol::property(
                [](const TrailRef& r) { return r.E.Get<TrailComponent>().StartColor.a; },
                [](const TrailRef& r, float v) { r.E.Get<TrailComponent>().StartColor.a = v; }),
            "end_alpha", sol::property(
                [](const TrailRef& r) { return r.E.Get<TrailComponent>().EndColor.a; },
                [](const TrailRef& r, float v) { r.E.Get<TrailComponent>().EndColor.a = v; }),
            "additive", sol::property(
                [](const TrailRef& r) { return r.E.Get<TrailComponent>().Additive; },
                [](const TrailRef& r, bool v) { r.E.Get<TrailComponent>().Additive = v; }),
            "emitting", sol::property(
                [](const TrailRef& r) { return r.E.Get<TrailComponent>().Emitting; },
                [](const TrailRef& r, bool v) { r.E.Get<TrailComponent>().Emitting = v; }),
            "align", sol::property(
                [](const TrailRef& r) { return std::string(r.E.Get<TrailComponent>().Align == TrailAlign::Local ? "local" : "camera"); },
                [](const TrailRef& r, const std::string& v) {
                    if (v == "camera") r.E.Get<TrailComponent>().Align = TrailAlign::Camera;
                    else if (v == "local") r.E.Get<TrailComponent>().Align = TrailAlign::Local;
                    else throw std::runtime_error("trail align: \"camera\" or \"local\"");
                }),
            "texture", sol::property(
                [this](const TrailRef& r) {
                    const auto& t = r.E.Get<TrailComponent>().Texture;
                    std::string n = t && Resources.TextureName ? Resources.TextureName(t) : std::string();
                    return n.rfind("texture:", 0) == 0 ? n.substr(8) : n;
                },
                [this](const TrailRef& r, const std::string& v) { r.E.Get<TrailComponent>().Texture = v.empty() ? nullptr : LuaDecalTexture(v); }),
            "points", sol::readonly_property([](const TrailRef& r) { return (int)r.E.Get<TrailComponent>().Points.size(); }),
            // its length along the recorded points (metres, from the entity back)
            "length", sol::readonly_property([this](const TrailRef& r) {
                const auto& t = r.E.Get<TrailComponent>();
                glm::vec3 prev = glm::vec3(ActiveScene->GetWorldMatrix(r.E.Handle)[3]);
                float len = 0.0f;
                for (auto it = t.Points.rbegin(); it != t.Points.rend(); ++it) { len += glm::distance(prev, it->Position); prev = it->Position; }
                return len;
            }),
            "clear", [](const TrailRef& r) { r.E.Get<TrailComponent>().Points.clear(); });
        lua.new_usertype<AnimatorRef>("Animator", sol::no_constructor,
            "clip", sol::property(                                // setting it cross-fades to that clip
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Clip; },
                [](const AnimatorRef& a, const std::string& v) { a.E.Get<AnimatorComponent>().Clip = v; }),
            "speed", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Speed; },
                [](const AnimatorRef& a, float v) { a.E.Get<AnimatorComponent>().Speed = v; }),
            "loop", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Loop; },
                [](const AnimatorRef& a, bool v) { a.E.Get<AnimatorComponent>().Loop = v; }),
            "playing", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Playing; },
                [](const AnimatorRef& a, bool v) { a.E.Get<AnimatorComponent>().Playing = v; }),
            "time", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Time; },
                [](const AnimatorRef& a, float v) { a.E.Get<AnimatorComponent>().Time = v; }),
            // root motion: the root bone's sideways movement moves the entity (root_bone "" = automatic)
            "root_motion", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().RootMotion; },
                [](const AnimatorRef& a, bool v) { a.E.Get<AnimatorComponent>().RootMotion = v; }),
            "root_bone", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().RootBone; },
                [](const AnimatorRef& a, const std::string& v) { a.E.Get<AnimatorComponent>().RootBone = v; }),
            "blend_time", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().BlendTime; },
                [](const AnimatorRef& a, float v) { a.E.Get<AnimatorComponent>().BlendTime = std::max(v, 0.0f); }),
            // play(name [, blend seconds]): cross-fade to a clip and make sure it runs
            "play", [](const AnimatorRef& a, const std::string& clip, sol::optional<float> blend) {
                auto& an = a.E.Get<AnimatorComponent>();
                if (blend) an.BlendTime = std::max(*blend, 0.0f);
                an.Clip = clip;
                an.Playing = true;
            },
            "stop", [](const AnimatorRef& a) { a.E.Get<AnimatorComponent>().Playing = false; },
            // ---- animation graph (Animation/AnimGraph.h). graph = "AnimGraphs/x.json" switches to it ("" = back to clip)
            "graph", sol::property(
                [](const AnimatorRef& a) { return a.E.Get<AnimatorComponent>().Graph; },
                [this](const AnimatorRef& a, const std::string& path) {
                    auto& an = a.E.Get<AnimatorComponent>();
                    std::shared_ptr<const AnimGraph> g;
                    if (!path.empty()) {
                        g = Resources.LoadAnimGraph ? Resources.LoadAnimGraph(path) : nullptr;
                        if (!g) throw std::runtime_error("can't load the animation graph \"" + path + "\"");
                    }
                    an.Graph = path;
                    an.GraphData = g;
                    an.GraphLayers.clear();                         // starts in its entry states
                }),
            // set(name, number or bool), get(name) -> number (bools and triggers 0 / 1), trigger(name), reset_trigger(name)
            "set", [](const AnimatorRef& a, const std::string& name, sol::object v) {
                auto& an = a.E.Get<AnimatorComponent>();
                if (an.GraphData && !an.GraphData->FindParam(name))
                    throw std::runtime_error("the animation graph has no parameter \"" + name + "\"");
                if (v.is<bool>()) an.Params[name] = v.as<bool>() ? 1.0f : 0.0f;
                else if (v.is<float>()) an.Params[name] = v.as<float>();
                else throw std::runtime_error("set(name, value): value must be a number or a boolean");
            },
            "get", [](const AnimatorRef& a, const std::string& name) -> float {
                const auto& an = a.E.Get<AnimatorComponent>();
                if (auto it = an.Params.find(name); it != an.Params.end()) return it->second;
                const AnimParam* p = an.GraphData ? an.GraphData->FindParam(name) : nullptr;
                return p ? p->Default : 0.0f;
            },
            "trigger", [](const AnimatorRef& a, const std::string& name) {
                auto& an = a.E.Get<AnimatorComponent>();
                if (an.GraphData && !an.GraphData->FindParam(name))
                    throw std::runtime_error("the animation graph has no parameter \"" + name + "\"");
                an.Params[name] = 1.0f;
            },
            "reset_trigger", [](const AnimatorRef& a, const std::string& name) { a.E.Get<AnimatorComponent>().Params[name] = 0.0f; },
            // state([layer = 1]) -> the current state's name ("" without a graph); state_path([layer]) -> the same down
            // through machine states ("Combat/Attack"); state_time([layer]) -> seconds in the layer's state;
            // phase([layer]) -> 0..1 through it (a machine: through its current state); in_transition([layer]) ->
            // cross-fading into it, or inside a machine it is in; exited([layer]) -> the innermost machine it is in
            // has gone to Exit
            "state", [](const AnimatorRef& a, sol::optional<int> layer) {
                return AnimGraphStateName(a.E.Get<AnimatorComponent>(), (size_t)std::max(layer.value_or(1) - 1, 0));
            },
            "state_path", [](const AnimatorRef& a, sol::optional<int> layer) {
                return AnimGraphStatePath(a.E.Get<AnimatorComponent>(), (size_t)std::max(layer.value_or(1) - 1, 0));
            },
            "exited", [](const AnimatorRef& a, sol::optional<int> layer) {
                const AnimState* s = nullptr;
                const AnimGraphLayerState* rt = nullptr;
                return AnimGraphInnermost(a.E.Get<AnimatorComponent>(), (size_t)std::max(layer.value_or(1) - 1, 0), s, rt) && rt->Exited;
            },
            "state_time", [](const AnimatorRef& a, sol::optional<int> layer) {
                const auto& an = a.E.Get<AnimatorComponent>();
                const size_t l = (size_t)std::max(layer.value_or(1) - 1, 0);
                return l < an.GraphLayers.size() ? an.GraphLayers[l].StateTime : 0.0f;
            },
            "phase", [](const AnimatorRef& a, sol::optional<int> layer) {
                const auto& an = a.E.Get<AnimatorComponent>();
                const size_t l = (size_t)std::max(layer.value_or(1) - 1, 0);
                return l < an.GraphLayers.size() ? an.GraphLayers[l].Phase : 0.0f;
            },
            "in_transition", [](const AnimatorRef& a, sol::optional<int> layer) {
                const auto& an = a.E.Get<AnimatorComponent>();
                const size_t l = (size_t)std::max(layer.value_or(1) - 1, 0);
                if (l >= an.GraphLayers.size()) return false;
                for (const AnimGraphLayerState* r = &an.GraphLayers[l]; r; r = r->Sub.empty() ? nullptr : &r->Sub.front())
                    if (r->Fade < 1.0f) return true;
                return false;
            },
            // blend_weights([layer = 1]) -> { [clip] = weight } of the current state with the parameters now
            // (a clip state: its clip at 1; summed when a blend uses a clip twice; empty without a graph)
            "blend_weights", [this](const AnimatorRef& a, sol::optional<int> layer) {
                const auto& an = a.E.Get<AnimatorComponent>();
                sol::table out = Lua->create_table();
                const size_t l = (size_t)std::max(layer.value_or(1) - 1, 0);
                const AnimState* s = nullptr;                          // a machine: the state it is in
                const AnimGraphLayerState* rt = nullptr;
                if (!AnimGraphInnermost(an, l, s, rt)) return out;
                std::vector<std::pair<std::string, float>> w;          // nested blends multiplied out
                AnimStateClipWeights(*s, *an.GraphData, an, w);
                for (const auto& [clip, x] : w) if (x > 0.0f) out[clip] = x;
                return out;
            },
            // play_state(name [, layer = 1, blend = 0.2]): go to a state now, whatever the transitions say; a path
            // "Combat/Attack" goes into the machine Combat (unless already in it) and there to Attack
            "play_state", [](const AnimatorRef& a, const std::string& name, sol::optional<int> layer, sol::optional<float> blend) {
                if (!AnimGraphPlayState(a.E.Get<AnimatorComponent>(), (size_t)std::max(layer.value_or(1) - 1, 0), name, blend.value_or(0.2f)))
                    throw std::runtime_error("no state \"" + name + "\" in that layer of the animation graph");
            },
            // ---- IK (1-based): set_ik(n, { type = "look"|"limb"|"chain", bone, target = vec3 or entity, offset = vec3,
            //      weight, max_angle (degrees), chain, pole = vec3 (entity space) }) creates or changes one
            //      (chain: the `chain` bones above `bone` bend so it reaches the target, each at most max_angle off the animation)
            "set_ik", [](const AnimatorRef& a, int n, sol::table opts) {
                auto& iks = a.E.Get<AnimatorComponent>().IK;
                if (n < 1 || n > 8) throw std::runtime_error("IK number must be 1..8");
                if ((int)iks.size() < n) iks.resize(n);
                AnimIK& ik = iks[n - 1];
                if (const auto t = opts.get<sol::optional<std::string>>("type")) {
                    if (*t == "look") ik.Type = IKType::Look;
                    else if (*t == "limb") ik.Type = IKType::Limb;
                    else if (*t == "chain") ik.Type = IKType::Chain;
                    else throw std::runtime_error("IK type must be \"look\", \"limb\" or \"chain\"");
                }
                ik.Bone = opts.get<sol::optional<std::string>>("bone").value_or(ik.Bone);
                sol::object target = opts["target"];
                if (target.is<ScriptEntity>()) {
                    const ScriptEntity t = target.as<ScriptEntity>();
                    if (!t.Valid() || !t.Has<IDComponent>()) throw std::runtime_error("IK target entity no longer exists");
                    ik.TargetID = t.Get<IDComponent>().ID;
                    ik.Target = opts.get<sol::optional<glm::vec3>>("offset").value_or(glm::vec3(0.0f));
                }
                else if (target.is<glm::vec3>()) {
                    ik.TargetID = 0;
                    ik.Target = target.as<glm::vec3>();
                }
                if (const auto w = opts.get<sol::optional<float>>("weight")) ik.Weight = std::clamp(*w, 0.0f, 1.0f);
                ik.MaxAngle = opts.get<sol::optional<float>>("max_angle").value_or(ik.MaxAngle);
                ik.Chain = std::max(1, opts.get<sol::optional<int>>("chain").value_or(ik.Chain));
                ik.Pole = opts.get<sol::optional<glm::vec3>>("pole").value_or(ik.Pole);
            },
            "ik_weight", [](const AnimatorRef& a, int n, float w) {
                auto& iks = a.E.Get<AnimatorComponent>().IK;
                if (n < 1 || n > (int)iks.size()) throw std::runtime_error("no IK " + std::to_string(n));
                iks[n - 1].Weight = std::clamp(w, 0.0f, 1.0f);
            },
            "remove_ik", [](const AnimatorRef& a, int n) {
                auto& iks = a.E.Get<AnimatorComponent>().IK;
                if (n >= 1 && n <= (int)iks.size()) iks.erase(iks.begin() + (n - 1));
            },
            // ---- Foot placement: set_feet{ enabled, bones = { "LeftFoot", ... }, pelvis, weight, ray_up, ray_down,
            //      max_pelvis_drop, align_slope, max_slope (degrees), smoothing, body_pitch, body_roll, max_body_tilt } changes the keys given (bones replaces
            //      the list; enabled defaults to true when bones are given). feet() -> those keys plus, per foot,
            //      lift (m from the origin), ground (true when its ray hit) and normal, and pelvis_drop, fade, pitch, roll (the body's tilt now, degrees).
            "set_feet", [](const AnimatorRef& a, sol::table opts) {
                FootPlacement& f = a.E.Get<AnimatorComponent>().Feet;
                if (const auto bones = opts.get<sol::optional<sol::table>>("bones")) {
                    std::vector<FootIKLeg> legs;
                    for (size_t i = 1; i <= bones->size(); i++) {
                        const auto name = bones->get<sol::optional<std::string>>(i);
                        if (!name) throw std::runtime_error("feet bones must be bone names");
                        FootIKLeg leg{ *name };
                        for (const FootIKLeg& old : f.Feet) if (old.Bone == *name) leg = old;   // keep its smoothing
                        legs.push_back(leg);
                    }
                    f.Feet = std::move(legs);
                    f.Enabled = true;
                }
                f.Enabled = opts.get<sol::optional<bool>>("enabled").value_or(f.Enabled);
                f.Pelvis = opts.get<sol::optional<std::string>>("pelvis").value_or(f.Pelvis);
                if (const auto w = opts.get<sol::optional<float>>("weight")) f.Weight = std::clamp(*w, 0.0f, 1.0f);
                f.RayUp = std::max(0.0f, opts.get<sol::optional<float>>("ray_up").value_or(f.RayUp));
                f.RayDown = std::max(0.0f, opts.get<sol::optional<float>>("ray_down").value_or(f.RayDown));
                f.MaxPelvisDrop = std::max(0.0f, opts.get<sol::optional<float>>("max_pelvis_drop").value_or(f.MaxPelvisDrop));
                f.AlignSlope = std::clamp(opts.get<sol::optional<float>>("align_slope").value_or(f.AlignSlope), 0.0f, 1.0f);
                f.MaxSlope = std::clamp(opts.get<sol::optional<float>>("max_slope").value_or(f.MaxSlope), 0.0f, 89.0f);
                f.Smoothing = std::max(0.0f, opts.get<sol::optional<float>>("smoothing").value_or(f.Smoothing));
                f.BodyPitch = std::clamp(opts.get<sol::optional<float>>("body_pitch").value_or(f.BodyPitch), 0.0f, 1.0f);
                f.BodyRoll = std::clamp(opts.get<sol::optional<float>>("body_roll").value_or(f.BodyRoll), 0.0f, 1.0f);
                f.MaxBodyTilt = std::clamp(opts.get<sol::optional<float>>("max_body_tilt").value_or(f.MaxBodyTilt), 0.0f, 60.0f);
                f.ToeContact = opts.get<sol::optional<bool>>("toe_contact").value_or(f.ToeContact);
            },
            "feet", [this](const AnimatorRef& a) {
                const FootPlacement& f = a.E.Get<AnimatorComponent>().Feet;
                sol::table bones = Lua->create_table(), lift = Lua->create_table(), ground = Lua->create_table(), normal = Lua->create_table();
                sol::table toeLift = Lua->create_table(), toeGround = Lua->create_table(), footPitch = Lua->create_table();
                for (size_t i = 0; i < f.Feet.size(); i++) {
                    bones[i + 1] = f.Feet[i].Bone;
                    lift[i + 1] = f.Feet[i].Lift;
                    ground[i + 1] = f.Feet[i].Ground > 0.5f;
                    normal[i + 1] = f.Feet[i].Normal;
                    toeLift[i + 1] = f.Feet[i].ToeLift;
                    toeGround[i + 1] = f.Feet[i].ToeGround > 0.5f;
                    footPitch[i + 1] = f.Feet[i].FootPitch;
                }
                sol::table t = Lua->create_table_with("enabled", f.Enabled, "bones", bones, "pelvis", f.Pelvis, "weight", f.Weight,
                    "ray_up", f.RayUp, "ray_down", f.RayDown, "max_pelvis_drop", f.MaxPelvisDrop, "align_slope", f.AlignSlope,
                    "max_slope", f.MaxSlope, "smoothing", f.Smoothing);
                t["lift"] = lift; t["ground"] = ground; t["normal"] = normal;
                t["pelvis_drop"] = f.PelvisDrop; t["fade"] = f.Fade;
                t["body_pitch"] = f.BodyPitch; t["body_roll"] = f.BodyRoll; t["max_body_tilt"] = f.MaxBodyTilt;
                t["pitch"] = f.Pitch; t["roll"] = f.Roll;
                t["toe_contact"] = f.ToeContact; t["toe_lift"] = toeLift; t["toe_ground"] = toeGround; t["foot_pitch"] = footPitch;
                return t;
            },
            "ik_count", [](const AnimatorRef& a) { return (int)a.E.Get<AnimatorComponent>().IK.size(); },
            "ik", [this](const AnimatorRef& a, int n) -> sol::object {
                const auto& iks = a.E.Get<AnimatorComponent>().IK;
                if (n < 1 || n > (int)iks.size()) return sol::lua_nil;
                const AnimIK& ik = iks[n - 1];
                sol::table t = Lua->create_table_with("type", ik.Type == IKType::Limb ? "limb" : ik.Type == IKType::Chain ? "chain" : "look", "bone", ik.Bone,
                    "weight", ik.Weight, "max_angle", ik.MaxAngle, "chain", ik.Chain, "pole", ik.Pole);
                // target: always the world point it aims at now; entity + offset when it follows an entity
                if (ik.TargetID != 0) {
                    const entt::entity te = a.E.Owner->FindByID(ik.TargetID);
                    t["offset"] = ik.Target;
                    if (te != entt::null) {
                        t["entity"] = MakeEntity(te);
                        t["target"] = glm::vec3(a.E.Owner->GetWorldMatrix(te)[3]) + ik.Target;
                    }
                }
                else t["target"] = ik.Target;
                return t;
            },
            // the world direction a bone faces (at rest: where the entity faces); nil if no such bone
            "bone_forward", [](const AnimatorRef& a, const std::string& bone) -> sol::optional<glm::vec3> {
                a.E.Get<AnimatorComponent>();
                const glm::vec3 d = a.E.Owner->BoneForward(a.E.Handle, bone);
                if (std::isnan(d.x)) return sol::nullopt;
                return d;
            },
            // where a bone is now, in world space (after layers and IK); nil if there is no such bone
            "bone_position", [](const AnimatorRef& a, const std::string& bone) -> sol::optional<glm::vec3> {
                a.E.Get<AnimatorComponent>();
                const glm::vec3 p = a.E.Owner->BonePosition(a.E.Handle, bone);
                if (std::isnan(p.x)) return sol::nullopt;
                return p;
            },
            // ---- events: add_event(clip, time, name), clear_events([clip]), events() -> { {clip, time, name}, ... }
            "add_event", [](const AnimatorRef& a, const std::string& clip, float time, const std::string& name) {
                a.E.Get<AnimatorComponent>().Events.push_back({ clip, time, name });
            },
            "clear_events", [](const AnimatorRef& a, sol::optional<std::string> clip) {
                auto& evs = a.E.Get<AnimatorComponent>().Events;
                if (!clip) { evs.clear(); return; }
                evs.erase(std::remove_if(evs.begin(), evs.end(), [&](const AnimEvent& e) { return e.Clip == *clip; }), evs.end());
            },
            "events", [this](const AnimatorRef& a) {
                sol::table out = Lua->create_table();
                int n = 1;
                for (const auto& ev : a.E.Get<AnimatorComponent>().Events)
                    out[n++] = Lua->create_table_with("clip", ev.Clip, "time", ev.Time, "name", ev.Name);
                return out;
            },
            // ---- layers (1-based): set_layer(n, { clip, mask, weight, speed, loop }) creates or changes one
            "set_layer", [](const AnimatorRef& a, int n, sol::table opts) {
                auto& layers = a.E.Get<AnimatorComponent>().Layers;
                if (n < 1 || n > 8) throw std::runtime_error("layer number must be 1..8");
                if ((int)layers.size() < n) layers.resize(n);
                AnimLayer& L = layers[n - 1];
                if (const auto c = opts.get<sol::optional<std::string>>("clip")) { if (*c != L.Clip) L.Time = 0.0f; L.Clip = *c; }
                L.Mask = opts.get<sol::optional<std::string>>("mask").value_or(L.Mask);
                if (const auto w = opts.get<sol::optional<float>>("weight")) { L.Weight = std::clamp(*w, 0.0f, 1.0f); L.TargetWeight = -1.0f; }
                L.Speed = opts.get<sol::optional<float>>("speed").value_or(L.Speed);
                L.Loop = opts.get<sol::optional<bool>>("loop").value_or(L.Loop);
                L.Additive = opts.get<sol::optional<bool>>("additive").value_or(L.Additive);
            },
            // layer_weight(n, weight [, seconds]): set it now, or fade to it over that many seconds
            "layer_weight", [](const AnimatorRef& a, int n, float w, sol::optional<float> seconds) {
                auto& layers = a.E.Get<AnimatorComponent>().Layers;
                if (n < 1 || n > (int)layers.size()) throw std::runtime_error("no layer " + std::to_string(n));
                AnimLayer& L = layers[n - 1];
                w = std::clamp(w, 0.0f, 1.0f);
                if (seconds && *seconds > 0.0f) { L.TargetWeight = w; L.FadeRate = std::abs(w - L.Weight) / *seconds; }
                else { L.Weight = w; L.TargetWeight = -1.0f; }
            },
            "layer", [this](const AnimatorRef& a, int n) -> sol::object {
                const auto& layers = a.E.Get<AnimatorComponent>().Layers;
                if (n < 1 || n > (int)layers.size()) return sol::lua_nil;
                const AnimLayer& L = layers[n - 1];
                return sol::make_object(*Lua, Lua->create_table_with("clip", L.Clip, "mask", L.Mask, "weight", L.Weight,
                    "speed", L.Speed, "loop", L.Loop, "additive", L.Additive, "time", L.Time));
            },
            "remove_layer", [](const AnimatorRef& a, int n) {
                auto& layers = a.E.Get<AnimatorComponent>().Layers;
                if (n >= 1 && n <= (int)layers.size()) layers.erase(layers.begin() + (n - 1));
            },
            "layer_count", [](const AnimatorRef& a) { return (int)a.E.Get<AnimatorComponent>().Layers.size(); },
            // the skeleton's bone (node) names, for layer masks
            "bones", [this](const AnimatorRef& a) {
                sol::table out = Lua->create_table();
                const auto* mr = a.E.Owner->Registry().try_get<MeshRendererComponent>(a.E.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (model) { int n = 1; for (const auto& name : model->NodeNames()) out[n++] = name; }
                return out;
            },
            // clip length in seconds (0 if unknown); no argument: the current clip
            "duration", [](const AnimatorRef& a, sol::optional<std::string> clip) {
                const auto& an = a.E.Get<AnimatorComponent>();
                const auto* mr = a.E.Owner->Registry().try_get<MeshRendererComponent>(a.E.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                return model ? model->AnimationDuration(model->FindAnimation(clip.value_or(an.Clip))) : 0.0f;
            },
            // the clip names the entity's model has
            "clips", [this](const AnimatorRef& a) {
                a.E.Get<AnimatorComponent>();
                sol::table out = Lua->create_table();
                const auto* mr = a.E.Owner->Registry().try_get<MeshRendererComponent>(a.E.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (model) { int n = 1; for (const auto& name : model->AnimationNames()) out[n++] = name; }
                return out;
            });

        lua.new_usertype<AudioRef>("AudioSource", sol::no_constructor,
            "clip", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Clip; },
                [](const AudioRef& a, const std::string& v) { a.E.Get<AudioSourceComponent>().Clip = v; }),
            "volume", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Volume; },
                [](const AudioRef& a, float v) { a.E.Get<AudioSourceComponent>().Volume = v; }),
            "pitch", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Pitch; },
                [](const AudioRef& a, float v) { a.E.Get<AudioSourceComponent>().Pitch = v; }),
            "loop", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Loop; },
                [](const AudioRef& a, bool v) { a.E.Get<AudioSourceComponent>().Loop = v; }),
            "bus", sol::property(
                [](const AudioRef& a) { return std::string(AudioBusName(a.E.Get<AudioSourceComponent>().Bus)); },
                [](const AudioRef& a, const std::string& v) { a.E.Get<AudioSourceComponent>().Bus = LuaAudioBus(v); }),
            "occlusion", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Occlusion; },
                [](const AudioRef& a, float v) { a.E.Get<AudioSourceComponent>().Occlusion = std::clamp(v, 0.0f, 1.0f); }),
            "reverb", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Reverb; },
                [](const AudioRef& a, float v) { a.E.Get<AudioSourceComponent>().Reverb = std::clamp(v, 0.0f, 1.0f); }),
            "around", sol::property(
                [](const AudioRef& a) { return a.E.Get<AudioSourceComponent>().Around; },
                [](const AudioRef& a, bool v) { a.E.Get<AudioSourceComponent>().Around = v; }),
            "occluded", sol::readonly_property([this](const AudioRef& a) {   // how muffled it is now, 0..1
                a.E.Get<AudioSourceComponent>();
                return Audio ? Audio->SourceOcclusion(a.E.Handle) : 0.0f;
            }),
            "playing", sol::readonly_property([this](const AudioRef& a) {
                a.E.Get<AudioSourceComponent>();
                return Audio && Audio->IsSourcePlaying(a.E.Handle);
            }),
            "play", [this](const AudioRef& a) { a.E.Get<AudioSourceComponent>(); if (Audio) Audio->PlaySource(a.E.Handle); },
            "stop", [this](const AudioRef& a) { a.E.Get<AudioSourceComponent>(); if (Audio) Audio->StopSource(a.E.Handle); });

    }

} // namespace Engine
