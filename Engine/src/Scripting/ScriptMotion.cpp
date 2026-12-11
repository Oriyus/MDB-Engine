// Motion matching: MotionMatchingComponent's runtime (the search every few frames, turning to face the way it goes) and
// its Lua bindings: e.motion, e:add_motion_matching, motion.* (part of ScriptEngine: see ScriptEngineImpl.h; the
// database is Animation/MotionMatching.h)
#include "Scripting/ScriptEngineImpl.h"
#include <cfloat>
#include <glm/gtc/constants.hpp>

namespace Engine {

    namespace {
        glm::vec3 Level(glm::vec3 v) { v.y = 0.0f; return v; }
        float YawOf(const glm::vec3& f) { return std::atan2(f.x, f.z); }
        float WrapAngle(float a) {
            while (a > glm::pi<float>()) a -= glm::two_pi<float>();
            while (a < -glm::pi<float>()) a += glm::two_pi<float>();
            return a;
        }
        glm::vec3 Unturn(const glm::vec3& v, float yaw) {
            const float c = std::cos(yaw), s = std::sin(yaw);
            return glm::vec3(v.x * c - v.z * s, v.y, v.x * s + v.z * c);
        }
    }

    std::shared_ptr<const MotionDatabase> ScriptEngine::Impl::MotionDbFor(entt::entity e, const MotionMatchingComponent& mm,
        const MeshRendererComponent& mr, std::string* error) {
        const Model* model = dynamic_cast<const Model*>(mr.Geometry.get());
        if (!model || !model->IsSkinned()) { if (error) *error = "its mesh isn't an animated model"; return nullptr; }
        // the key: the model, its placement and every setting the database depends on
        const uint64_t serial = model->Serial();           // not the address: a freed model's may come back
        std::string key((const char*)&serial, sizeof(serial));
        key.append((const char*)&mr.LocalOffset, sizeof(glm::mat4));
        for (const auto& c : mm.Clips) key += "|c" + c;
        for (const auto& b : mm.Bones) key += "|b" + b;
        for (const auto& [n, v] : mm.ClipSpeeds) key += "|s" + n + "=" + std::to_string(v);
        const float w[] = { mm.PoseWeight, mm.VelocityWeight, mm.TrajectoryWeight, mm.FacingWeight };
        key.append((const char*)w, sizeof(w));
        if (auto it = MotionDbs.find(key); it != MotionDbs.end()) {
            if (!it->second && error) *error = "its database can't be built (see the Console)";
            return it->second;
        }
        std::string err;
        const auto t0 = std::chrono::steady_clock::now();
        auto db = BuildMotionDatabase(*model, mr.LocalOffset, mm, err);
        const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const std::string name = ActiveScene && ActiveScene->Registry().valid(e) ? ActiveScene->Registry().get<TagComponent>(e).Tag : "?";
        if (db) {
            std::string speeds;
            for (const auto& c : db->Clips) speeds += (speeds.empty() ? "" : ", ") + c.Name + " " + std::to_string(c.Speed).substr(0, 4) + " m/s";
            ENGINE_INFO("Motion matching: '{}': {} frames of {} clips ({}), {} bones, built in {:.1f} ms", name, db->Frames.size(),
                db->Clips.size(), speeds, db->Bones.size(), ms);
        }
        else {
            ENGINE_WARN("Motion matching: '{}': {}", name, err);
            if (error) *error = err;
        }
        MotionDbs[key] = db;
        return db;
    }

    // One search: the frame nearest the pose now and the wanted path; jump there (cross-fade) when it is clearly better
    // than going on. Returns whether it jumped.
    bool ScriptEngine::Impl::MotionSearch(Scene& scene, entt::entity e, MotionMatchingComponent& mm, AnimatorComponent& an,
        const MotionDatabase& db, bool force) {
        const int clip = db.ClipByName(an.ActiveClip);
        const bool playing = clip >= 0 && an.Clip == an.ActiveClip;
        const int now = playing ? db.FrameAt(clip, an.Time) : -1;
        std::vector<float> q(db.Dim, 0.0f);
        if (now >= 0) std::copy_n(&db.Features[(size_t)now * db.Dim], db.PoseDims(), q.begin());   // the pose it is in

        // The wanted path, in the frame where the character faces +Z: velocity eases from how it moves now to the wanted
        // one (half way every ResponseTime), the facing likewise
        const glm::mat4 world = scene.GetWorldMatrix(e);
        glm::vec3 facing = Level(glm::mat3(world) * db.Forward);
        if (glm::length(facing) < 1e-4f) facing = glm::vec3(0, 0, 1);
        const float yaw = YawOf(facing);
        glm::vec3 want = mm.Velocity;
        if (mm.FollowCharacter && Physics && scene.Registry().all_of<CharacterControllerComponent>(e)) want = Physics->GetCharacterState(e).Steer;
        want = Level(want);
        glm::vec3 wantFacing = glm::length(Level(mm.Facing)) > 1e-4f ? Level(mm.Facing) : (glm::length(want) > 0.1f ? want : facing);
        const float turn = WrapAngle(YawOf(wantFacing) - yaw);
        const glm::vec3 v0 = Unturn(Level(mm.Measured), yaw), vd = Unturn(want, yaw);
        const float k = 0.6931f / std::max(mm.ResponseTime, 0.01f);
        float raw[MotionDatabase::kFuture * 4];
        for (int j = 0; j < MotionDatabase::kFuture; j++) {
            const float tau = MotionDatabase::kFutureTimes[j];
            const float ease = (1.0f - std::exp(-k * tau)) / k;
            const glm::vec3 p = vd * tau + (v0 - vd) * ease;
            raw[j * 2 + 0] = p.x;
            raw[j * 2 + 1] = p.z;
            const float a = turn * (1.0f - std::exp(-k * tau));
            raw[MotionDatabase::kFuture * 2 + j * 2 + 0] = std::sin(a);
            raw[MotionDatabase::kFuture * 2 + j * 2 + 1] = std::cos(a);
        }
        db.NormaliseTrajectory(raw, q.data());
        // The feet's velocities as they are: their motion in the frame playing, less that frame's body velocity, plus how
        // the body really moves (playing a standing frame while being walked, the feet move with the body; without this
        // the pose always matched the clip it was in, and with looping clips alone it never left it)
        if (now >= 0) {
            const glm::vec3 fix = v0 - db.BodyVelocity[now];
            const int nb = (int)db.Bones.size();
            for (int b = 0; b < nb; b++)
                for (int a = 0; a < 3; a++) q[nb * 3 + b * 3 + a] += fix[a] * db.Scale[nb * 3 + b * 3 + a];
        }

        float cost = 0.0f;
        const int best = db.Nearest(q.data(), cost);
        const float current = now >= 0 ? db.Cost(now, q.data()) : FLT_MAX;
        mm.Searches++;
        mm.SinceSearch = 0.0f;
        bool jump = best >= 0 && best != now;
        if (jump && now >= 0) {
            const auto& b = db.Frames[best];
            const auto& c = db.Clips[b.Clip];
            float dt = std::abs(b.Time - an.Time);
            dt = std::min(dt, c.Duration - dt);
            if (b.Clip == clip && dt < 0.25f) jump = false;           // the same motion a moment away: go on
            if (cost > current * 0.9f) jump = false;                  // not clearly better
            if (!force && an.Fade < 1.0f) jump = false;               // still fading into the last jump
        }
        if (!jump) { mm.Cost = current; return false; }
        const auto& b = db.Frames[best];
        an.FadeFrom = playing ? an.ActiveClip : std::string();
        an.FadeFromTime = an.Time;
        an.BlendTime = mm.BlendTime;
        an.Fade = an.FadeFrom.empty() || mm.BlendTime <= 0.0f ? 1.0f : 0.0f;
        an.Clip = an.ActiveClip = db.Clips[b.Clip].Name;
        an.Time = b.Time;
        an.Loop = true;
        an.Speed = 1.0f;
        an.Playing = true;
        mm.Cost = cost;
        mm.Jumps++;
        return true;
    }

    void ScriptEngine::Impl::UpdateMotionMatching(Scene& scene, float dt) {
        if (dt <= 0.0f) return;
        auto& reg = scene.Registry();
        for (auto [e, mm, an, mr] : reg.view<MotionMatchingComponent, AnimatorComponent, MeshRendererComponent>().each()) {
            if (!mm.Enabled || !an.Graph.empty()) continue;
            auto db = MotionDbFor(e, mm, mr);
            if (!db || db->Frames.empty()) continue;

            // how it moves (level), eased over a few frames
            const glm::mat4 world = scene.GetWorldMatrix(e);
            const glm::vec3 pos = glm::vec3(world[3]);
            if (mm.HasLast) mm.Measured = glm::mix(mm.Measured, Level(pos - mm.LastPos) / dt, 1.0f - std::exp(-dt / 0.06f));
            mm.LastPos = pos;
            mm.HasLast = true;

            // turn towards the wanted facing
            if (mm.Turn) {
                glm::vec3 want = mm.Velocity;
                if (mm.FollowCharacter && Physics && reg.all_of<CharacterControllerComponent>(e)) want = Physics->GetCharacterState(e).Steer;
                want = Level(want);
                const glm::vec3 wantFacing = glm::length(Level(mm.Facing)) > 1e-4f ? Level(mm.Facing) : want;
                const glm::vec3 facing = Level(glm::mat3(world) * db->Forward);
                if (glm::length(wantFacing) > 0.1f && glm::length(facing) > 1e-4f) {
                    const float diff = WrapAngle(YawOf(wantFacing) - YawOf(facing));
                    const float maxStep = glm::radians(mm.TurnSpeed) * dt;
                    const float step = std::clamp(diff, -maxStep, maxStep);
                    if (std::abs(step) > 1e-5f) {
                        glm::vec3 p, s;
                        glm::quat r;
                        Scene::Decompose(world, p, r, s);
                        scene.SetWorldRotation(e, glm::angleAxis(step, glm::vec3(0, 1, 0)) * r);
                    }
                }
            }

            mm.SinceSearch += dt;
            const bool playing = db->ClipByName(an.ActiveClip) >= 0 && an.Clip == an.ActiveClip;
            if (!playing || mm.SinceSearch >= mm.SearchInterval) MotionSearch(scene, e, mm, an, *db, !playing);
        }
    }

    void ScriptEngine::Impl::BindMotionApi() {
        sol::state& lua = *Lua;
        auto comp = [](const MotionRef& m) -> MotionMatchingComponent& { return m.E.Get<MotionMatchingComponent>(); };
        auto strings = [this](const std::vector<std::string>& v) {
            sol::table t = Lua->create_table();
            for (size_t i = 0; i < v.size(); i++) t[i + 1] = v[i];
            return t;
        };
        auto readStrings = [](const sol::table& t) {
            std::vector<std::string> v;
            for (size_t i = 1; i <= t.size(); i++) v.push_back(t.get<std::string>(i));
            return v;
        };
        auto dbOf = [this](const MotionRef& m, std::string& err) -> std::shared_ptr<const MotionDatabase> {
            const auto* mr = m.E.Owner->Registry().try_get<MeshRendererComponent>(m.E.Handle);
            if (!mr) { err = "no Mesh Renderer"; return nullptr; }
            return MotionDbFor(m.E.Handle, m.E.Get<MotionMatchingComponent>(), *mr, &err);
        };

        lua.new_usertype<MotionRef>("MotionMatching", sol::no_constructor,
            "enabled", sol::property([comp](const MotionRef& m) { return comp(m).Enabled; }, [comp](const MotionRef& m, bool v) { comp(m).Enabled = v; }),
            // the wanted velocity (m/s, world; with follow_character its controller's move is used instead)
            "velocity", sol::property([comp](const MotionRef& m) { return comp(m).Velocity; }, [comp](const MotionRef& m, const glm::vec3& v) { comp(m).Velocity = v; }),
            // the wanted facing (a direction; 0 = along the velocity)
            "facing", sol::property([comp](const MotionRef& m) { return comp(m).Facing; }, [comp](const MotionRef& m, const glm::vec3& v) { comp(m).Facing = v; }),
            "follow_character", sol::property([comp](const MotionRef& m) { return comp(m).FollowCharacter; }, [comp](const MotionRef& m, bool v) { comp(m).FollowCharacter = v; }),
            "turn", sol::property([comp](const MotionRef& m) { return comp(m).Turn; }, [comp](const MotionRef& m, bool v) { comp(m).Turn = v; }),
            "turn_speed", sol::property([comp](const MotionRef& m) { return comp(m).TurnSpeed; }, [comp](const MotionRef& m, float v) { comp(m).TurnSpeed = std::max(v, 0.0f); }),
            "search_interval", sol::property([comp](const MotionRef& m) { return comp(m).SearchInterval; }, [comp](const MotionRef& m, float v) { comp(m).SearchInterval = std::clamp(v, 0.0f, 2.0f); }),
            "blend_time", sol::property([comp](const MotionRef& m) { return comp(m).BlendTime; }, [comp](const MotionRef& m, float v) { comp(m).BlendTime = std::clamp(v, 0.0f, 2.0f); }),
            "response_time", sol::property([comp](const MotionRef& m) { return comp(m).ResponseTime; }, [comp](const MotionRef& m, float v) { comp(m).ResponseTime = std::clamp(v, 0.01f, 5.0f); }),
            "pose_weight", sol::property([comp](const MotionRef& m) { return comp(m).PoseWeight; }, [comp](const MotionRef& m, float v) { comp(m).PoseWeight = std::max(v, 0.0f); }),
            "velocity_weight", sol::property([comp](const MotionRef& m) { return comp(m).VelocityWeight; }, [comp](const MotionRef& m, float v) { comp(m).VelocityWeight = std::max(v, 0.0f); }),
            "trajectory_weight", sol::property([comp](const MotionRef& m) { return comp(m).TrajectoryWeight; }, [comp](const MotionRef& m, float v) { comp(m).TrajectoryWeight = std::max(v, 0.0f); }),
            "facing_weight", sol::property([comp](const MotionRef& m) { return comp(m).FacingWeight; }, [comp](const MotionRef& m, float v) { comp(m).FacingWeight = std::max(v, 0.0f); }),
            "clips", sol::property([comp, strings](const MotionRef& m) { return strings(comp(m).Clips); },
                [comp, readStrings](const MotionRef& m, sol::table t) { comp(m).Clips = readStrings(t); }),
            "bones", sol::property([comp, strings](const MotionRef& m) { return strings(comp(m).Bones); },
                [comp, readStrings](const MotionRef& m, sol::table t) { comp(m).Bones = readStrings(t); }),
            // read-only: what it plays, how well that matched, how it moves
            "clip", sol::readonly_property([](const MotionRef& m) { const auto* an = m.E.Owner->Registry().try_get<AnimatorComponent>(m.E.Handle); return an ? an->ActiveClip : std::string(); }),
            "time", sol::readonly_property([](const MotionRef& m) { const auto* an = m.E.Owner->Registry().try_get<AnimatorComponent>(m.E.Handle); return an ? an->Time : 0.0f; }),
            "cost", sol::readonly_property([comp](const MotionRef& m) { return comp(m).Cost; }),
            "searches", sol::readonly_property([comp](const MotionRef& m) { return comp(m).Searches; }),
            "jumps", sol::readonly_property([comp](const MotionRef& m) { return comp(m).Jumps; }),
            "measured", sol::readonly_property([comp](const MotionRef& m) { return comp(m).Measured; }),
            // m:search() -> jumped: search now (needs an Animator and a database)
            "search", [this, dbOf](const MotionRef& m) {
                std::string err;
                auto db = dbOf(m, err);
                if (!db) throw std::runtime_error("motion:search: " + err);
                auto* an = m.E.Owner->Registry().try_get<AnimatorComponent>(m.E.Handle);
                if (!an) throw std::runtime_error("motion:search: the entity has no Animator");
                return MotionSearch(*m.E.Owner, m.E.Handle, m.E.Get<MotionMatchingComponent>(), *an, *db, true);
            },
            // m:database() -> { frames, dim, forward, bones = { names }, clips = { { name, speed, velocity, frames,
            // root_motion, duration } } }, or nil + why
            "database", [this, dbOf, strings](const MotionRef& m) -> std::tuple<sol::object, sol::object> {
                std::string err;
                auto db = dbOf(m, err);
                if (!db) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, err) };
                sol::table t = Lua->create_table();
                t["frames"] = db->Frames.size();
                t["dim"] = db->Dim;
                t["forward"] = db->Forward;
                t["bones"] = strings(db->BoneNames);
                sol::table clips = Lua->create_table();
                for (size_t i = 0; i < db->Clips.size(); i++) {
                    const auto& c = db->Clips[i];
                    sol::table ct = Lua->create_table();
                    ct["name"] = c.Name; ct["speed"] = c.Speed; ct["velocity"] = c.Velocity; ct["frames"] = c.Count;
                    ct["root_motion"] = c.RootMotion; ct["duration"] = c.Duration;
                    clips[i + 1] = ct;
                }
                t["clips"] = clips;
                return { sol::make_object(*Lua, t), sol::make_object(*Lua, sol::lua_nil) };
            });

        sol::usertype<ScriptEntity> ent = lua["Entity"];
        ent["motion"] = sol::readonly_property([](const ScriptEntity& e) -> sol::optional<MotionRef> {
            if (e.Has<MotionMatchingComponent>()) return MotionRef{ e };
            return sol::nullopt;
        });
        // e:add_motion_matching{ clips, bones, clip_speeds = { Walk = 1.2 }, search_interval, blend_time, pose_weight,
        // velocity_weight, trajectory_weight, facing_weight, response_time, follow_character, turn, turn_speed, enabled }
        // (adds an Animator when there is none)
        ent["add_motion_matching"] = [readStrings](const ScriptEntity& e, sol::optional<sol::table> opts) {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            MotionMatchingComponent m;
            if (opts) {
                static const char* known[] = { "clips", "bones", "clip_speeds", "search_interval", "blend_time", "pose_weight", "velocity_weight",
                    "trajectory_weight", "facing_weight", "response_time", "follow_character", "turn", "turn_speed", "enabled" };
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                        throw std::runtime_error("add_motion_matching: unknown key '" + key + "'");
                }
                const sol::table& o = *opts;
                if (auto t = o.get<sol::optional<sol::table>>("clips")) m.Clips = readStrings(*t);
                if (auto t = o.get<sol::optional<sol::table>>("bones")) m.Bones = readStrings(*t);
                if (auto t = o.get<sol::optional<sol::table>>("clip_speeds"))
                    for (auto& [k, v] : *t) m.ClipSpeeds.emplace_back(k.as<std::string>(), std::max(v.as<float>(), 0.0f));
                m.SearchInterval = std::clamp(o.get<sol::optional<float>>("search_interval").value_or(m.SearchInterval), 0.0f, 2.0f);
                m.BlendTime = std::clamp(o.get<sol::optional<float>>("blend_time").value_or(m.BlendTime), 0.0f, 2.0f);
                m.PoseWeight = std::max(o.get<sol::optional<float>>("pose_weight").value_or(m.PoseWeight), 0.0f);
                m.VelocityWeight = std::max(o.get<sol::optional<float>>("velocity_weight").value_or(m.VelocityWeight), 0.0f);
                m.TrajectoryWeight = std::max(o.get<sol::optional<float>>("trajectory_weight").value_or(m.TrajectoryWeight), 0.0f);
                m.FacingWeight = std::max(o.get<sol::optional<float>>("facing_weight").value_or(m.FacingWeight), 0.0f);
                m.ResponseTime = std::clamp(o.get<sol::optional<float>>("response_time").value_or(m.ResponseTime), 0.01f, 5.0f);
                m.FollowCharacter = o.get<sol::optional<bool>>("follow_character").value_or(true);
                m.Turn = o.get<sol::optional<bool>>("turn").value_or(true);
                m.TurnSpeed = std::max(o.get<sol::optional<float>>("turn_speed").value_or(m.TurnSpeed), 0.0f);
                m.Enabled = o.get<sol::optional<bool>>("enabled").value_or(true);
            }
            auto& reg = e.Owner->Registry();
            if (!reg.all_of<AnimatorComponent>(e.Handle)) reg.emplace<AnimatorComponent>(e.Handle);
            reg.emplace_or_replace<MotionMatchingComponent>(e.Handle, m);
            return MotionRef{ e };
        };

        sol::table motion = lua.create_named_table("motion");
        // motion.bones(e) -> the bones it would compare when none are named (feet / paws / hands + hips)
        motion.set_function("bones", [strings](const ScriptEntity& e) {
            const auto* mr = e.Valid() ? e.Owner->Registry().try_get<MeshRendererComponent>(e.Handle) : nullptr;
            const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
            if (!model) throw std::runtime_error("motion.bones: the entity has no model");
            std::vector<std::string> out;
            const auto names = model->NodeNames();
            for (int b : AutoMotionBones(*model)) out.push_back(names[b]);
            return strings(out);
        });
    }

} // namespace Engine
