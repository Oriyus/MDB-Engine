// Lua bindings: the Entity usertype (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindEntityApi() {
        sol::state& lua = *Lua;
        (void)lua;
        // ---- Entity
        // World-space direction of a local axis (parents included)
        auto dirOf = [](const ScriptEntity& e, const glm::vec3& local) {
            e.Get<TransformComponent>();                     // throws if the entity is gone
            glm::vec3 p, s;
            glm::quat q;
            Scene::Decompose(e.Owner->GetWorldMatrix(e.Handle), p, q, s);
            return glm::normalize(q * local);
        };

        lua.new_usertype<ScriptEntity>("Entity", sol::no_constructor,
            "valid", &ScriptEntity::Valid,
            "id", sol::readonly_property([](const ScriptEntity& e) { return (uint32_t)entt::to_integral(e.Handle); }),
            "uid", sol::readonly_property([](const ScriptEntity& e) { return (int64_t)e.Owner->GetID(e.Handle); }),
            "transient", sol::property(
                [](const ScriptEntity& e) { return e.Has<TransientComponent>(); },
                [](const ScriptEntity& e, bool v) {
                    if (!e.Valid()) return;
                    if (v) e.Owner->Registry().emplace_or_replace<TransientComponent>(e.Handle);
                    else e.Owner->Registry().remove<TransientComponent>(e.Handle);
                }),
            "name", sol::property(
                [](const ScriptEntity& e) { return e.Get<TagComponent>().Tag; },
                [](const ScriptEntity& e, const std::string& s) { e.Get<TagComponent>().Tag = s; }),
            "position", sol::property(
                [](const ScriptEntity& e) { return e.Get<TransformComponent>().Position; },
                [](const ScriptEntity& e, const glm::vec3& v) { e.Get<TransformComponent>().Position = v; }),
            "rotation", sol::property(
                [](const ScriptEntity& e) { return e.Get<TransformComponent>().Rotation; },
                [](const ScriptEntity& e, const glm::vec3& v) { e.Get<TransformComponent>().Rotation = v; }),
            "scale", sol::property(
                [](const ScriptEntity& e) { return e.Get<TransformComponent>().Scale; },
                [](const ScriptEntity& e, const glm::vec3& v) { e.Get<TransformComponent>().Scale = v; }),
            "forward", sol::readonly_property([dirOf](const ScriptEntity& e) { return dirOf(e, { 0.0f, 0.0f, -1.0f }); }),
            "right", sol::readonly_property([dirOf](const ScriptEntity& e) { return dirOf(e, { 1.0f, 0.0f, 0.0f }); }),
            "up", sol::readonly_property([dirOf](const ScriptEntity& e) { return dirOf(e, { 0.0f, 1.0f, 0.0f }); }),

            // ---- hierarchy: position/rotation/scale above are local to the parent
            "world_position", sol::property(
                [](const ScriptEntity& e) { e.Get<TransformComponent>(); return glm::vec3(e.Owner->GetWorldMatrix(e.Handle)[3]); },
                [](const ScriptEntity& e, const glm::vec3& v) { e.Get<TransformComponent>(); e.Owner->SetWorldPosition(e.Handle, v); }),
            "parent", sol::property(
                [this](const ScriptEntity& e) -> sol::optional<ScriptEntity> {
                    e.Get<TransformComponent>();
                    const entt::entity p = e.Owner->GetParent(e.Handle);
                    if (p == entt::null) return sol::nullopt;
                    return Wrap(p);
                },
                [](const ScriptEntity& e, sol::object parent) {   // nil = no parent; keeps the world placement
                    e.Get<TransformComponent>();
                    entt::entity p = entt::null;
                    if (parent.is<ScriptEntity>()) {
                        p = parent.as<ScriptEntity>().Handle;
                        if (!e.Owner->Registry().valid(p)) throw std::runtime_error("parent entity no longer exists");
                    }
                    else if (parent.valid() && parent.get_type() != sol::type::lua_nil) {
                        throw std::runtime_error("parent must be an entity or nil");
                    }
                    if (!e.Owner->SetParent(e.Handle, p, true)) throw std::runtime_error("that would make a loop of parents");
                }),
            // the bone of the parent's animated model this entity rides (nil / "": none). Its local transform stays
            // what it is at the model's rest pose; the bone's move from rest carries it.
            "parent_bone", sol::property(
                [](const ScriptEntity& e) -> sol::optional<std::string> {
                    e.Get<TransformComponent>();
                    const auto* s = e.Owner->Registry().try_get<BoneSocketComponent>(e.Handle);
                    if (!s || s->Bone.empty()) return sol::nullopt;
                    return s->Bone;
                },
                [](const ScriptEntity& e, sol::object bone) {
                    e.Get<TransformComponent>();
                    auto& reg = e.Owner->Registry();
                    if (!bone.valid() || bone.get_type() == sol::type::lua_nil || (bone.is<std::string>() && bone.as<std::string>().empty())) {
                        reg.remove<BoneSocketComponent>(e.Handle);
                        return;
                    }
                    if (!bone.is<std::string>()) throw std::runtime_error("parent_bone must be a bone name or nil");
                    BoneSocketComponent s;
                    s.Bone = bone.as<std::string>();
                    reg.emplace_or_replace<BoneSocketComponent>(e.Handle, s);
                }),
            "children", [this](const ScriptEntity& e) {
                e.Get<TransformComponent>();
                sol::table out = Lua->create_table();
                int n = 1;
                for (auto c : e.Owner->GetChildren(e.Handle)) out[n++] = Wrap(c);
                return out;
            },

            "mesh", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<MeshRef> {
                if (e.Has<MeshRendererComponent>()) return MeshRef{ e };
                return sol::nullopt;
            }),
            "light", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<LightRef> {
                if (e.Has<PointLightComponent>()) return LightRef{ e };
                return sol::nullopt;
            }),
            "character", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<CharRef> {
                if (e.Has<CharacterControllerComponent>()) return CharRef{ e };
                return sol::nullopt;
            }),
            "add_character", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                CharacterControllerComponent c;
                if (opts) {
                    c.Radius = opts->get<sol::optional<float>>("radius").value_or(c.Radius);
                    c.Height = opts->get<sol::optional<float>>("height").value_or(c.Height);
                    c.Center = opts->get<sol::optional<glm::vec3>>("center").value_or(c.Center);
                    c.MaxSlope = opts->get<sol::optional<float>>("max_slope").value_or(c.MaxSlope);
                    c.StepHeight = opts->get<sol::optional<float>>("step_height").value_or(c.StepHeight);
                    c.StickDown = opts->get<sol::optional<float>>("stick_down").value_or(c.StickDown);
                    c.Mass = opts->get<sol::optional<float>>("mass").value_or(c.Mass);
                    c.PushStrength = opts->get<sol::optional<float>>("push_strength").value_or(c.PushStrength);
                    c.GravityScale = opts->get<sol::optional<float>>("gravity_scale").value_or(c.GravityScale);
                    c.Pushable = opts->get<sol::optional<bool>>("pushable").value_or(c.Pushable);
                    c.Avoid = opts->get<sol::optional<bool>>("avoid").value_or(c.Avoid);
                    c.AvoidPriority = opts->get<sol::optional<float>>("avoid_priority").value_or(c.AvoidPriority);
                    c.AvoidHorizon = opts->get<sol::optional<float>>("avoid_horizon").value_or(c.AvoidHorizon);
                    c.AvoidYield = opts->get<sol::optional<float>>("avoid_yield").value_or(c.AvoidYield);
                    c.Swim = opts->get<sol::optional<bool>>("swim").value_or(c.Swim);
                    c.SwimDepth = std::max(opts->get<sol::optional<float>>("swim_depth").value_or(c.SwimDepth), 0.05f);
                    c.SwimSpeed = std::max(opts->get<sol::optional<float>>("swim_speed").value_or(c.SwimSpeed), 0.0f);
                }
                e.Owner->Registry().emplace_or_replace<CharacterControllerComponent>(e.Handle, c);
                if (Physics) Physics->Invalidate(e.Handle);    // a rigid body of its own is dropped (the character is its body)
                return CharRef{ e };
            },
            "body", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<BodyRef> {
                if (e.Has<RigidBodyComponent>()) return BodyRef{ e };
                return sol::nullopt;
            }),
            "joint", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<JointRef> {
                if (e.Has<JointComponent>()) return JointRef{ e };
                return sol::nullopt;
            }),
            // add_joint{ type = "hinge", connected = other (nil: the world), anchor, axis, connected_anchor,
            //            limits = { min, max }, motor = "velocity", target, force, friction, spring, damping,
            //            break_force, collide_connected }
            "add_joint", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                JointComponent jc;
                if (opts) {
                    const sol::table& o = *opts;
                    const std::string type = o.get<sol::optional<std::string>>("type").value_or("hinge");
                    if (type == "fixed") jc.Type = JointType::Fixed;
                    else if (type == "point") jc.Type = JointType::Point;
                    else if (type == "hinge") jc.Type = JointType::Hinge;
                    else if (type == "slider") jc.Type = JointType::Slider;
                    else if (type == "distance") jc.Type = JointType::Distance;
                    else if (type == "six_axis") jc.Type = JointType::SixAxis;
                    else throw std::runtime_error("add_joint: unknown type '" + type + "' (fixed, point, hinge, slider, distance, six_axis)");
                    if (auto axes = o.get<sol::optional<sol::table>>("axes")) SetSixAxes(jc, *axes);
                    if (auto other = o.get<sol::optional<ScriptEntity>>("connected")) {
                        if (!other->Valid()) throw std::runtime_error("add_joint: the connected entity no longer exists");
                        if (const auto* id = other->Owner->Registry().try_get<IDComponent>(other->Handle)) jc.ConnectedID = id->ID;
                    }
                    jc.Anchor = o.get<sol::optional<glm::vec3>>("anchor").value_or(jc.Anchor);
                    jc.ConnectedAnchor = o.get<sol::optional<glm::vec3>>("connected_anchor").value_or(jc.ConnectedAnchor);
                    jc.Axis = o.get<sol::optional<glm::vec3>>("axis").value_or(jc.Axis);
                    if (auto lim = o.get<sol::optional<sol::table>>("limits")) {
                        jc.Limits = true;
                        jc.LimitMin = lim->get<sol::optional<float>>(1).value_or(jc.LimitMin);
                        jc.LimitMax = lim->get<sol::optional<float>>(2).value_or(jc.LimitMax);
                    }
                    if (auto m = o.get<sol::optional<std::string>>("motor")) {
                        if (*m == "velocity") jc.Motor = JointMotor::Velocity;
                        else if (*m == "position") jc.Motor = JointMotor::Position;
                        else if (*m == "off") jc.Motor = JointMotor::Off;
                        else throw std::runtime_error("add_joint: unknown motor '" + *m + "' (off, velocity, position)");
                    }
                    jc.MotorTarget = o.get<sol::optional<float>>("target").value_or(jc.MotorTarget);
                    jc.MotorForce = std::max(o.get<sol::optional<float>>("force").value_or(jc.MotorForce), 0.0f);
                    jc.Friction = std::max(o.get<sol::optional<float>>("friction").value_or(jc.Friction), 0.0f);
                    jc.Spring = std::max(o.get<sol::optional<float>>("spring").value_or(jc.Spring), 0.0f);
                    jc.Damping = std::max(o.get<sol::optional<float>>("damping").value_or(jc.Damping), 0.0f);
                    jc.BreakForce = std::max(o.get<sol::optional<float>>("break_force").value_or(jc.BreakForce), 0.0f);
                    jc.CollideConnected = o.get<sol::optional<bool>>("collide_connected").value_or(false);
                }
                e.Owner->Registry().emplace_or_replace<JointComponent>(e.Handle, jc);
                return JointRef{ e };
            },
            "vehicle", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<VehicleRef> {
                if (e.Has<VehicleComponent>()) return VehicleRef{ e };
                return sol::nullopt;
            }),
            // add_vehicle{ wheels = { {...}, ... }, max_steer, engine_torque, max_rpm, brake_torque, handbrake_torque,
            //              grip, anti_roll, max_tilt } on an entity with a dynamic Rigid Body
            "add_vehicle", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                VehicleComponent v;
                if (opts) {
                    static const std::set<std::string> known = { "wheels", "max_steer", "engine_torque", "max_rpm", "brake_torque",
                                                                 "handbrake_torque", "grip", "anti_roll", "max_tilt",
                                                                 "engine_sound", "skid_sound", "engine_volume", "idle_pitch", "max_pitch", "skid_volume" };
                    for (auto& [k, val] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_vehicle: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    if (auto w = opts->get<sol::optional<sol::table>>("wheels"))
                        for (size_t i = 1; i <= w->size(); i++) v.Wheels.push_back(WheelFromLua(w->get<sol::table>(i)));
                    v.MaxSteer = opts->get<sol::optional<float>>("max_steer").value_or(v.MaxSteer);
                    v.EngineTorque = std::max(opts->get<sol::optional<float>>("engine_torque").value_or(v.EngineTorque), 0.0f);
                    v.MaxRpm = std::max(opts->get<sol::optional<float>>("max_rpm").value_or(v.MaxRpm), 1100.0f);
                    v.BrakeTorque = std::max(opts->get<sol::optional<float>>("brake_torque").value_or(v.BrakeTorque), 0.0f);
                    v.HandbrakeTorque = std::max(opts->get<sol::optional<float>>("handbrake_torque").value_or(v.HandbrakeTorque), 0.0f);
                    v.Grip = std::max(opts->get<sol::optional<float>>("grip").value_or(v.Grip), 0.0f);
                    v.AntiRoll = std::max(opts->get<sol::optional<float>>("anti_roll").value_or(v.AntiRoll), 0.0f);
                    v.MaxTilt = std::clamp(opts->get<sol::optional<float>>("max_tilt").value_or(v.MaxTilt), 1.0f, 180.0f);
                    v.EngineSound = opts->get<sol::optional<std::string>>("engine_sound").value_or("");
                    v.SkidSound = opts->get<sol::optional<std::string>>("skid_sound").value_or("");
                    v.EngineVolume = std::max(opts->get<sol::optional<float>>("engine_volume").value_or(v.EngineVolume), 0.0f);
                    v.IdlePitch = std::clamp(opts->get<sol::optional<float>>("idle_pitch").value_or(v.IdlePitch), 0.05f, 8.0f);
                    v.MaxPitch = std::clamp(opts->get<sol::optional<float>>("max_pitch").value_or(v.MaxPitch), 0.05f, 8.0f);
                    v.SkidVolume = std::max(opts->get<sol::optional<float>>("skid_volume").value_or(v.SkidVolume), 0.0f);
                }
                e.Owner->Registry().emplace_or_replace<VehicleComponent>(e.Handle, v);
                return VehicleRef{ e };
            },
            "trail", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<TrailRef> {
                if (e.Has<TrailComponent>()) return TrailRef{ e };
                return sol::nullopt;
            }),
            // add_trail{ time, width, end_width, color, end_color, alpha, end_alpha, emission, min_distance, texture, additive,
            // align = "camera" | "local", emitting }: unknown keys are errors
            "add_trail", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                TrailComponent t;
                if (opts) {
                    static const std::set<std::string> known = { "time", "width", "end_width", "color", "end_color", "alpha", "end_alpha",
                        "emission", "min_distance", "texture", "additive", "align", "emitting" };
                    for (auto& [k, val] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_trail: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    t.Time = std::max(opts->get<sol::optional<float>>("time").value_or(t.Time), 0.01f);
                    t.Width = std::max(opts->get<sol::optional<float>>("width").value_or(t.Width), 0.0f);
                    t.EndWidth = std::max(opts->get<sol::optional<float>>("end_width").value_or(t.EndWidth), 0.0f);
                    if (auto c = opts->get<sol::optional<glm::vec3>>("color")) t.StartColor = glm::vec4(*c, t.StartColor.a);
                    if (auto c = opts->get<sol::optional<glm::vec3>>("end_color")) t.EndColor = glm::vec4(*c, t.EndColor.a);
                    t.StartColor.a = opts->get<sol::optional<float>>("alpha").value_or(t.StartColor.a);
                    t.EndColor.a = opts->get<sol::optional<float>>("end_alpha").value_or(t.EndColor.a);
                    t.Emission = std::max(opts->get<sol::optional<float>>("emission").value_or(t.Emission), 0.0f);
                    t.MinDistance = std::max(opts->get<sol::optional<float>>("min_distance").value_or(t.MinDistance), 0.001f);
                    if (auto tex = opts->get<sol::optional<std::string>>("texture"); tex && !tex->empty()) t.Texture = LuaDecalTexture(*tex);
                    t.Additive = opts->get<sol::optional<bool>>("additive").value_or(t.Additive);
                    if (auto a = opts->get<sol::optional<std::string>>("align")) {
                        if (*a == "camera") t.Align = TrailAlign::Camera;
                        else if (*a == "local") t.Align = TrailAlign::Local;
                        else throw std::runtime_error("add_trail: align \"camera\" or \"local\"");
                    }
                    t.Emitting = opts->get<sol::optional<bool>>("emitting").value_or(t.Emitting);
                }
                e.Owner->Registry().emplace_or_replace<TrailComponent>(e.Handle, t);
                return TrailRef{ e };
            },
            "cloth", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<ClothRef> {
                if (e.Has<ClothComponent>()) return ClothRef{ e };
                return sol::nullopt;
            }),
            // add_cloth{ shape = "cloth"|"ball", width, height, segments, mass, stiffness, bend, damping, friction, pressure,
            //            thickness, wind, gravity_scale, tear, pin = "none"|"top"|"top_corners"|"corners"|"left" } (a Mesh Renderer too)
            "add_cloth", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ClothComponent c;
                if (opts) {
                    static const std::set<std::string> known = { "shape", "width", "height", "segments", "mass", "stiffness", "bend",
                        "damping", "friction", "pressure", "thickness", "wind", "gravity_scale", "pin", "tear", "buoyancy" };
                    for (auto& [k, val] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_cloth: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    if (auto s = opts->get<sol::optional<std::string>>("shape"))
                        if (!ClothShapeFromName(*s, c.Shape)) throw std::runtime_error("add_cloth: shape \"cloth\" or \"ball\"");
                    if (c.Shape == ClothShape::Ball) c.Size = glm::vec2(1.0f), c.Pin = ClothPin::None;
                    if (auto p = opts->get<sol::optional<std::string>>("pin"))
                        if (!ClothPinFromName(*p, c.Pin)) throw std::runtime_error("add_cloth: pin none, top, top_corners, corners or left");
                    c.Size.x = std::max(opts->get<sol::optional<float>>("width").value_or(c.Size.x), 0.01f);
                    c.Size.y = std::max(opts->get<sol::optional<float>>("height").value_or(c.Size.y), 0.01f);
                    c.Segments = std::clamp(opts->get<sol::optional<int>>("segments").value_or((int)c.Segments), 2, 64);
                    c.Mass = std::max(opts->get<sol::optional<float>>("mass").value_or(c.Mass), 0.001f);
                    c.Stiffness = std::clamp(opts->get<sol::optional<float>>("stiffness").value_or(c.Stiffness), 0.0f, 1.0f);
                    c.Bend = std::clamp(opts->get<sol::optional<float>>("bend").value_or(c.Bend), 0.0f, 1.0f);
                    c.Damping = std::max(opts->get<sol::optional<float>>("damping").value_or(c.Damping), 0.0f);
                    c.Friction = std::max(opts->get<sol::optional<float>>("friction").value_or(c.Friction), 0.0f);
                    c.Pressure = std::max(opts->get<sol::optional<float>>("pressure").value_or(c.Pressure), 0.0f);
                    c.Thickness = std::max(opts->get<sol::optional<float>>("thickness").value_or(c.Thickness), 0.0f);
                    c.Wind = opts->get<sol::optional<float>>("wind").value_or(c.Wind);
                    c.GravityScale = opts->get<sol::optional<float>>("gravity_scale").value_or(c.GravityScale);
                    c.Tear = std::max(opts->get<sol::optional<float>>("tear").value_or(c.Tear), 0.0f);
                    c.Buoyancy = std::max(opts->get<sol::optional<float>>("buoyancy").value_or(c.Buoyancy), 0.0f);
                }
                auto& reg = e.Owner->Registry();
                reg.emplace_or_replace<ClothComponent>(e.Handle, c);
                if (!reg.all_of<MeshRendererComponent>(e.Handle)) reg.emplace<MeshRendererComponent>(e.Handle).DoubleSided = c.Shape == ClothShape::Cloth;
                return ClothRef{ e };
            },
            "probe", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<ProbeRef> {
                if (e.Has<ReflectionProbeComponent>()) return ProbeRef{ e };
                return sol::nullopt;
            }),
            "add_probe", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ReflectionProbeComponent p;
                if (opts) {
                    p.Size = glm::max(opts->get<sol::optional<glm::vec3>>("size").value_or(p.Size), glm::vec3(0.01f));
                    p.BlendDistance = std::max(opts->get_or<float>("blend_distance", p.BlendDistance), 0.0f);
                    p.BoxProjection = opts->get_or<bool>("box_projection", p.BoxProjection);
                    p.Intensity = std::max(opts->get_or<float>("intensity", p.Intensity), 0.0f);
                    p.Diffuse = opts->get_or<bool>("diffuse", p.Diffuse);
                    p.Realtime = opts->get_or<bool>("realtime", p.Realtime);
                    p.FacesPerFrame = std::clamp(opts->get_or<int>("faces_per_frame", p.FacesPerFrame), 1, 6);
                    p.Interval = std::max(opts->get_or<float>("interval", p.Interval), 0.0f);
                }
                e.Owner->Registry().emplace_or_replace<ReflectionProbeComponent>(e.Handle, p);
                return ProbeRef{ e };
            },
            "light_volume", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<LightVolumeRef> {
                if (e.Has<LightProbeVolumeComponent>()) return LightVolumeRef{ e };
                return sol::nullopt;
            }),
            "add_light_volume", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                LightProbeVolumeComponent v;
                if (opts) {
                    for (auto& [k, val] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        if (key != "size" && key != "spacing" && key != "blend_distance" && key != "intensity" && key != "validity" &&
                            key != "ignore_moving")
                            throw std::runtime_error("add_light_volume: unknown key '" + key + "'");
                    }
                    v.Size = glm::max(opts->get<sol::optional<glm::vec3>>("size").value_or(v.Size), glm::vec3(0.1f));
                    v.Spacing = std::max(opts->get<sol::optional<float>>("spacing").value_or(v.Spacing), 0.1f);
                    v.BlendDistance = std::max(opts->get<sol::optional<float>>("blend_distance").value_or(v.BlendDistance), 0.0f);
                    v.Intensity = std::max(opts->get<sol::optional<float>>("intensity").value_or(v.Intensity), 0.0f);
                    v.Validity = std::clamp(opts->get<sol::optional<float>>("validity").value_or(v.Validity), 0.0f, 1.0f);
                    v.IgnoreMoving = opts->get<sol::optional<bool>>("ignore_moving").value_or(v.IgnoreMoving);
                }
                e.Owner->Registry().emplace_or_replace<LightProbeVolumeComponent>(e.Handle, v);
                return LightVolumeRef{ e };
            },
            "decal", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<DecalRef> {
                if (e.Has<DecalComponent>()) return DecalRef{ e };
                return sol::nullopt;
            }),
            "add_decal", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                DecalComponent d;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "size", "shape", "texture", "color", "alpha", "thickness", "fill", "softness", "emission", "visible",
                                                       "normal_map", "normal_strength", "on_glass" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                            throw std::runtime_error("add_decal: unknown key '" + key + "'");
                    }
                    d.Size = glm::max(opts->get<sol::optional<glm::vec3>>("size").value_or(d.Size), glm::vec3(0.001f));
                    if (auto s = opts->get<sol::optional<std::string>>("shape")) d.Shape = LuaDecalShape(*s);
                    if (auto t = opts->get<sol::optional<std::string>>("texture")) { d.Texture = LuaDecalTexture(*t); if (d.Texture) d.Shape = Decal::Shape::Texture; }
                    d.Color = opts->get<sol::optional<glm::vec3>>("color").value_or(d.Color);
                    d.Alpha = std::clamp(opts->get<sol::optional<float>>("alpha").value_or(d.Alpha), 0.0f, 1.0f);
                    d.Thickness = std::clamp(opts->get<sol::optional<float>>("thickness").value_or(d.Thickness), 0.0f, 1.0f);
                    d.Fill = std::clamp(opts->get<sol::optional<float>>("fill").value_or(d.Fill), 0.0f, 1.0f);
                    d.Softness = std::clamp(opts->get<sol::optional<float>>("softness").value_or(d.Softness), 0.0f, 1.0f);
                    d.Emission = std::max(opts->get<sol::optional<float>>("emission").value_or(d.Emission), 0.0f);
                    d.Visible = opts->get<sol::optional<bool>>("visible").value_or(true);
                    if (auto nm = opts->get<sol::optional<std::string>>("normal_map")) d.NormalMap = nm->empty() ? nullptr : LuaDecalNormal(*nm);
                    d.NormalStrength = std::clamp(opts->get<sol::optional<float>>("normal_strength").value_or(d.NormalStrength), 0.0f, 4.0f);
                    d.OnGlass = opts->get<sol::optional<bool>>("on_glass").value_or(false);
                }
                e.Owner->Registry().emplace_or_replace<DecalComponent>(e.Handle, d);
                return DecalRef{ e };
            },
            "water", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<WaterRef> {
                if (e.Has<WaterComponent>()) return WaterRef{ e };
                return sol::nullopt;
            }),
            // e:add_water{ width, length, depth, density, drag, angular_drag, current, follow_material, wave_direction,
            //              wavelength, wave_height, wave_speed, caustics, caustic_size, caustic_speed, splashes,
            //              splash_speed, splash_sound } (unknown keys are errors)
            "add_water", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                WaterComponent w;
                if (opts) {
                    static const std::set<std::string> known = { "width", "length", "depth", "density", "drag", "angular_drag",
                        "current", "follow_material", "wave_direction", "wavelength", "wave_height", "wave_speed", "caustics",
                        "caustic_size", "caustic_speed", "splashes", "splash_speed", "splash_sound" };
                    for (auto& [k, v] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_water: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    w.Size.x = std::max(opts->get<sol::optional<float>>("width").value_or(w.Size.x), 0.01f);
                    w.Size.y = std::max(opts->get<sol::optional<float>>("length").value_or(w.Size.y), 0.01f);
                    w.Depth = std::max(opts->get<sol::optional<float>>("depth").value_or(w.Depth), 0.01f);
                    w.Density = std::max(opts->get<sol::optional<float>>("density").value_or(w.Density), 0.0f);
                    w.Drag = std::max(opts->get<sol::optional<float>>("drag").value_or(w.Drag), 0.0f);
                    w.AngularDrag = std::max(opts->get<sol::optional<float>>("angular_drag").value_or(w.AngularDrag), 0.0f);
                    w.Current = opts->get<sol::optional<glm::vec3>>("current").value_or(w.Current);
                    w.FollowMaterial = opts->get<sol::optional<bool>>("follow_material").value_or(w.FollowMaterial);
                    if (auto d = opts->get<sol::optional<glm::vec3>>("wave_direction")) w.WaveDirection = { d->x, d->z };
                    w.Wavelength = std::max(opts->get<sol::optional<float>>("wavelength").value_or(w.Wavelength), 0.01f);
                    w.WaveHeight = std::max(opts->get<sol::optional<float>>("wave_height").value_or(w.WaveHeight), 0.0f);
                    w.WaveSpeed = opts->get<sol::optional<float>>("wave_speed").value_or(w.WaveSpeed);
                    w.Caustics = std::max(opts->get<sol::optional<float>>("caustics").value_or(w.Caustics), 0.0f);
                    w.CausticSize = std::max(opts->get<sol::optional<float>>("caustic_size").value_or(w.CausticSize), 0.05f);
                    w.CausticSpeed = opts->get<sol::optional<float>>("caustic_speed").value_or(w.CausticSpeed);
                    w.Splashes = opts->get<sol::optional<bool>>("splashes").value_or(w.Splashes);
                    w.SplashSpeed = std::max(opts->get<sol::optional<float>>("splash_speed").value_or(w.SplashSpeed), 0.0f);
                    w.SplashSound = opts->get<sol::optional<std::string>>("splash_sound").value_or(w.SplashSound);
                }
                e.Owner->Registry().emplace_or_replace<WaterComponent>(e.Handle, w);
                return WaterRef{ e };
            },
            "spline", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<SplineRef> {
                if (e.Has<SplineComponent>()) return SplineRef{ e };
                return sol::nullopt;
            }),
            // e:add_spline{ points = { vec3, ... } (the entity's space), closed } (unknown keys are errors)
            "add_spline", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                SplineComponent s;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        if (key != "points" && key != "closed") throw std::runtime_error("add_spline: unknown key '" + key + "'");
                    }
                    if (auto pts = opts->get<sol::optional<sol::table>>("points")) {
                        s.Points.clear();
                        for (size_t i = 1; i <= pts->size(); i++) {
                            auto p = pts->get<sol::optional<glm::vec3>>(i);
                            if (!p) throw std::runtime_error("add_spline: point " + std::to_string(i) + " is not a vec3");
                            s.Points.push_back(*p);
                        }
                    }
                    s.Closed = opts->get<sol::optional<bool>>("closed").value_or(false);
                }
                e.Owner->Registry().emplace_or_replace<SplineComponent>(e.Handle, s);
                return SplineRef{ e };
            },
            "road", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<RoadRef> {
                if (e.Has<RoadComponent>()) return RoadRef{ e };
                return sol::nullopt;
            }),
            // e:add_road{ kind = "road" | "river", width, lift, conform, step, uv_length, falloff, depth, flow, material }:
            // also a spline if it has none, a Mesh Renderer (material: the given one, else Materials/road.mat or, for a
            // river, Materials/water.mat) and, for a river, Water (so it floats things). Unknown keys / kinds are errors.
            "add_road", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                RoadComponent r;
                std::string material;
                if (opts) {
                    static const std::set<std::string> known = { "kind", "width", "lift", "conform", "step", "uv_length",
                        "falloff", "depth", "flow", "material" };
                    for (auto& [k, v] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("add_road: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    if (auto kind = opts->get<sol::optional<std::string>>("kind"))
                        if (!RoadKindFromName(*kind, r.Kind)) throw std::runtime_error("add_road: unknown kind '" + *kind + "' (road, river)");
                    r.Width = std::max(opts->get<sol::optional<float>>("width").value_or(r.Width), 0.01f);
                    r.Lift = opts->get<sol::optional<float>>("lift").value_or(r.Lift);
                    r.Conform = opts->get<sol::optional<bool>>("conform").value_or(r.Conform);
                    r.Step = std::clamp(opts->get<sol::optional<float>>("step").value_or(r.Step), 0.25f, 10.0f);
                    r.UVLength = std::max(opts->get<sol::optional<float>>("uv_length").value_or(r.UVLength), 0.01f);
                    r.Falloff = std::max(opts->get<sol::optional<float>>("falloff").value_or(r.Falloff), 0.0f);
                    r.Depth = std::max(opts->get<sol::optional<float>>("depth").value_or(r.Depth), 0.01f);
                    r.Flow = opts->get<sol::optional<float>>("flow").value_or(r.Flow);
                    material = opts->get<sol::optional<std::string>>("material").value_or("");
                }
                auto& reg = e.Owner->Registry();
                if (!reg.all_of<SplineComponent>(e.Handle)) reg.emplace<SplineComponent>(e.Handle);
                const bool river = r.Kind == RoadKind::River;
                if (material.empty() && !reg.all_of<MeshRendererComponent>(e.Handle)) material = river ? "Materials/water.mat" : "Materials/road.mat";
                auto& mr = reg.get_or_emplace<MeshRendererComponent>(e.Handle);
                if (!material.empty()) mr.Materials = { MaterialSlotFor(material) };
                if (river) { mr.Alpha = AlphaMode::Blend; mr.CastShadows = false; }   // see-through water
                if (river && !reg.all_of<WaterComponent>(e.Handle)) reg.emplace<WaterComponent>(e.Handle);
                reg.emplace_or_replace<RoadComponent>(e.Handle, r);
                return RoadRef{ e };
            },
            "reverb_zone", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<ReverbZoneRef> {
                if (e.Has<ReverbZoneComponent>()) return ReverbZoneRef{ e };
                return sol::nullopt;
            }),
            "add_reverb_zone", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ReverbZoneComponent z;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "size", "blend_distance", "wet", "room", "damping", "echo_wet", "echo_delay", "echo_decay" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                            throw std::runtime_error("add_reverb_zone: unknown key '" + key + "'");
                    }
                    z.Size = glm::max(opts->get<sol::optional<glm::vec3>>("size").value_or(z.Size), glm::vec3(0.01f));
                    z.BlendDistance = std::max(opts->get<sol::optional<float>>("blend_distance").value_or(z.BlendDistance), 0.0f);
                    z.Wet = std::clamp(opts->get<sol::optional<float>>("wet").value_or(z.Wet), 0.0f, 1.0f);
                    z.Room = std::clamp(opts->get<sol::optional<float>>("room").value_or(z.Room), 0.0f, 1.0f);
                    z.Damping = std::clamp(opts->get<sol::optional<float>>("damping").value_or(z.Damping), 0.0f, 1.0f);
                    z.EchoWet = std::clamp(opts->get<sol::optional<float>>("echo_wet").value_or(z.EchoWet), 0.0f, 1.0f);
                    z.EchoDelay = std::clamp(opts->get<sol::optional<float>>("echo_delay").value_or(z.EchoDelay), 0.01f, 2.0f);
                    z.EchoDecay = std::clamp(opts->get<sol::optional<float>>("echo_decay").value_or(z.EchoDecay), 0.0f, 0.95f);
                }
                e.Owner->Registry().emplace_or_replace<ReverbZoneComponent>(e.Handle, z);
                return ReverbZoneRef{ e };
            },
            "perception", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<PerceptionRef> {
                if (e.Has<PerceptionComponent>()) return PerceptionRef{ e };
                return sol::nullopt;
            }),
            // add_perception{ team, sight, sight_range, sight_angle, near_range, eye_height, target_height, notice,
            //                 hearing, hearing_scale, memory, enabled } (unknown key = error)
            "add_perception", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                PerceptionComponent p;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "team", "sight", "sight_range", "sight_angle", "near_range", "eye_height",
                                                       "target_height", "notice", "hearing", "hearing_scale", "memory", "enabled" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                            throw std::runtime_error("add_perception: unknown key '" + key + "'");
                    }
                    p.Team = opts->get<sol::optional<std::string>>("team").value_or(p.Team);
                    p.Sight = opts->get<sol::optional<bool>>("sight").value_or(p.Sight);
                    p.SightRange = std::max(opts->get<sol::optional<float>>("sight_range").value_or(p.SightRange), 0.0f);
                    p.SightAngle = std::clamp(opts->get<sol::optional<float>>("sight_angle").value_or(p.SightAngle), 0.0f, 360.0f);
                    p.NearRange = std::max(opts->get<sol::optional<float>>("near_range").value_or(p.NearRange), 0.0f);
                    p.EyeHeight = opts->get<sol::optional<float>>("eye_height").value_or(p.EyeHeight);
                    p.TargetHeight = std::max(opts->get<sol::optional<float>>("target_height").value_or(p.TargetHeight), 0.0f);
                    p.Notice = std::max(opts->get<sol::optional<float>>("notice").value_or(p.Notice), 0.01f);
                    p.Hearing = opts->get<sol::optional<bool>>("hearing").value_or(p.Hearing);
                    p.HearingScale = std::max(opts->get<sol::optional<float>>("hearing_scale").value_or(p.HearingScale), 0.0f);
                    p.Memory = std::max(opts->get<sol::optional<float>>("memory").value_or(p.Memory), 0.0f);
                    p.Enabled = opts->get<sol::optional<bool>>("enabled").value_or(p.Enabled);
                }
                e.Owner->Registry().emplace_or_replace<PerceptionComponent>(e.Handle, p);
                return PerceptionRef{ e };
            },
            "lip_sync", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<LipSyncRef> {
                if (e.Has<LipSyncComponent>()) return LipSyncRef{ e };
                return sol::nullopt;
            }),
            // add_lip_sync{ source = "Speaker", strength = 1, smoothing = 0.05, auto = true, visemes = { A = { closed = 1 } } }
            "add_lip_sync", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                LipSyncComponent l;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "source", "strength", "smoothing", "auto", "visemes" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                            throw std::runtime_error("add_lip_sync: unknown key '" + key + "'");
                    }
                    l.Source = opts->get<sol::optional<std::string>>("source").value_or("");
                    l.Strength = std::clamp(opts->get<sol::optional<float>>("strength").value_or(l.Strength), 0.0f, 4.0f);
                    l.Smoothing = std::clamp(opts->get<sol::optional<float>>("smoothing").value_or(l.Smoothing), 0.0f, 1.0f);
                    l.Auto = opts->get<sol::optional<bool>>("auto").value_or(true);
                    if (auto t = opts->get<sol::optional<sol::table>>("visemes")) l.Visemes = LuaVisemes(*t);
                }
                e.Owner->Registry().emplace_or_replace<LipSyncComponent>(e.Handle, l);
                return LipSyncRef{ e };
            },
            "map_marker", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<MapMarkerRef> {
                if (e.Has<MapMarkerComponent>()) return MapMarkerRef{ e };
                return sol::nullopt;
            }),
            "add_map_marker", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                MapMarkerComponent m;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "icon", "color", "label", "size", "world", "map", "height", "range", "edge", "visible" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* x) { return key == x; }) == std::end(known))
                            throw std::runtime_error("add_map_marker: unknown key '" + key + "'");
                    }
                    m.Icon = opts->get<sol::optional<std::string>>("icon").value_or(m.Icon);
                    m.Color = opts->get<sol::optional<glm::vec3>>("color").value_or(m.Color);
                    m.Label = opts->get<sol::optional<std::string>>("label").value_or("");
                    m.Size = std::clamp(opts->get<sol::optional<float>>("size").value_or(1.0f), 0.05f, 20.0f);
                    m.World = opts->get<sol::optional<bool>>("world").value_or(true);
                    m.Map = opts->get<sol::optional<bool>>("map").value_or(true);
                    m.Height = opts->get<sol::optional<float>>("height").value_or(m.Height);
                    m.Range = std::max(opts->get<sol::optional<float>>("range").value_or(0.0f), 0.0f);
                    m.Edge = opts->get<sol::optional<bool>>("edge").value_or(false);
                    m.Visible = opts->get<sol::optional<bool>>("visible").value_or(true);
                }
                e.Owner->Registry().emplace_or_replace<MapMarkerComponent>(e.Handle, m);
                return MapMarkerRef{ e };
            },
            "nav_link", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<NavLinkRef> {
                if (e.Has<NavLinkComponent>()) return NavLinkRef{ e };
                return sol::nullopt;
            }),
            "add_nav_link", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                NavLinkComponent n;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        static const char* known[] = { "to", "end", "bidirectional", "cost", "kind", "enabled", "door", "auto_open", "open_delay", "hold_open" };
                        if (std::find_if(std::begin(known), std::end(known), [&](const char* x) { return key == x; }) == std::end(known))
                            throw std::runtime_error("add_nav_link: unknown key '" + key + "'");
                    }
                    if (auto to = opts->get<sol::optional<glm::vec3>>("to"))   // a world point
                        n.End = glm::vec3(glm::inverse(e.Owner->GetWorldMatrix(e.Handle)) * glm::vec4(*to, 1.0f));
                    n.End = opts->get<sol::optional<glm::vec3>>("end").value_or(n.End);
                    n.Bidirectional = opts->get<sol::optional<bool>>("bidirectional").value_or(true);
                    n.Cost = std::max(opts->get<sol::optional<float>>("cost").value_or(0.0f), 0.0f);
                    n.Kind = opts->get<sol::optional<std::string>>("kind").value_or(n.Kind);
                    n.Enabled = opts->get<sol::optional<bool>>("enabled").value_or(true);
                    n.Door = opts->get<sol::optional<bool>>("door").value_or(false);
                    n.AutoOpen = opts->get<sol::optional<bool>>("auto_open").value_or(false);
                    n.OpenDelay = std::max(opts->get<sol::optional<float>>("open_delay").value_or(0.5f), 0.0f);
                    n.HoldOpen = std::max(opts->get<sol::optional<float>>("hold_open").value_or(2.0f), 0.0f);
                    if (n.AutoOpen) n.Door = true;
                }
                e.Owner->Registry().emplace_or_replace<NavLinkComponent>(e.Handle, n);
                return NavLinkRef{ e };
            },
            "ragdoll", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<RagdollRef> {
                if (e.Has<RagdollComponent>()) return RagdollRef{ e };
                return sol::nullopt;
            }),
            // add_ragdoll{ mass, friction, joint_friction, blend_out, hitboxes, active, motor, motor_frequency, hold,
            //   parts = { { bone, ... }, ... } }:
            // without parts they are fitted to the skeleton. Needs a skinned model; adds an Animator if there is none.
            "add_ragdoll", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                auto& reg = e.Owner->Registry();
                const auto* mr = reg.try_get<MeshRendererComponent>(e.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (!model || !model->IsSkinned()) throw std::runtime_error("add_ragdoll: the entity needs a skinned model (a mesh with bones)");
                RagdollComponent rc;
                if (opts && opts->get<sol::optional<sol::table>>("parts")) rc.Parts = RagdollPartsFrom(opts->get<sol::table>("parts"));
                else if (FitRagdoll(*model, mr->LocalOffset, rc) == 0) throw std::runtime_error("add_ragdoll: no bones to fit parts to");
                if (opts) {
                    rc.Mass = std::max(opts->get<sol::optional<float>>("mass").value_or(rc.Mass), 0.1f);
                    rc.Friction = std::max(opts->get<sol::optional<float>>("friction").value_or(rc.Friction), 0.0f);
                    rc.JointFriction = std::max(opts->get<sol::optional<float>>("joint_friction").value_or(rc.JointFriction), 0.0f);
                    rc.BlendOut = std::max(opts->get<sol::optional<float>>("blend_out").value_or(rc.BlendOut), 0.0f);
                    rc.Hitboxes = opts->get<sol::optional<bool>>("hitboxes").value_or(false);
                    rc.Active = opts->get<sol::optional<bool>>("active").value_or(false);
                    rc.Motor = std::clamp(opts->get<sol::optional<float>>("motor").value_or(rc.Motor), 0.0f, 1.0f);
                    rc.MotorFrequency = std::clamp(opts->get<sol::optional<float>>("motor_frequency").value_or(rc.MotorFrequency), 0.5f, 30.0f);
                    rc.Hold = std::clamp(opts->get<sol::optional<float>>("hold").value_or(rc.Hold), 0.0f, 1.0f);
                    rc.Balance = std::clamp(opts->get<sol::optional<float>>("balance").value_or(rc.Balance), 0.0f, 1.0f);
                    rc.BalanceLimit = std::max(opts->get<sol::optional<float>>("balance_limit").value_or(rc.BalanceLimit), 0.01f);
                    rc.Stepping = opts->get<sol::optional<bool>>("stepping").value_or(false);
                    rc.StepTrigger = std::max(opts->get<sol::optional<float>>("step_trigger").value_or(rc.StepTrigger), 0.005f);
                    rc.StepLength = std::max(opts->get<sol::optional<float>>("step_length").value_or(rc.StepLength), 0.01f);
                    rc.StepTime = std::max(opts->get<sol::optional<float>>("step_time").value_or(rc.StepTime), 0.05f);
                    rc.StepHeight = std::max(opts->get<sol::optional<float>>("step_height").value_or(rc.StepHeight), 0.0f);
                    rc.Buoyancy = std::max(opts->get<sol::optional<float>>("buoyancy").value_or(rc.Buoyancy), 0.0f);
                }
                if (!reg.all_of<AnimatorComponent>(e.Handle)) reg.emplace<AnimatorComponent>(e.Handle);
                reg.emplace_or_replace<RagdollComponent>(e.Handle, rc);
                return RagdollRef{ e };
            },
            "camera", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<CameraRef> {
                if (e.Has<CameraComponent>()) return CameraRef{ e };
                return sol::nullopt;
            }),
            "add_camera", [](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                CameraComponent c;
                if (opts) {
                    c.FOV = opts->get_or<float>("fov", c.FOV);
                    c.Near = opts->get_or<float>("near", c.Near);
                    c.Far = opts->get_or<float>("far", c.Far);
                    c.Primary = opts->get_or<bool>("primary", c.Primary);
                    c.SmallObjects = std::max(opts->get_or<float>("small_objects", c.SmallObjects), 0.0f);
                    c.GrassDistance = std::max(opts->get_or<float>("grass_distance", c.GrassDistance), 0.0f);
                }
                e.Owner->Registry().emplace_or_replace<CameraComponent>(e.Handle, c);
                return CameraRef{ e };
            },
            // Turn so local -Z (forward) points at target. `up` defaults to world up.
            // Shown or hidden (runtime, not saved): the entity and every mesh below it; hidden ones cast no shadow.
            // Reading it says whether the entity's own mesh (or, without one, its first child's) is shown.
            "visible", sol::property(
                [](const ScriptEntity& e) {
                    if (!e.Valid()) return false;
                    std::vector<entt::entity> todo{ e.Handle };
                    for (size_t i = 0; i < todo.size(); i++) {
                        if (auto* mr = e.Owner->Registry().try_get<MeshRendererComponent>(todo[i])) return !mr->Hidden;
                        for (entt::entity child : e.Owner->GetChildren(todo[i])) todo.push_back(child);
                    }
                    return true;
                },
                [](const ScriptEntity& e, bool v) {
                    if (!e.Valid()) return;
                    std::vector<entt::entity> todo{ e.Handle };
                    for (size_t i = 0; i < todo.size(); i++) {
                        if (auto* mr = e.Owner->Registry().try_get<MeshRendererComponent>(todo[i])) mr->Hidden = !v;
                        for (entt::entity child : e.Owner->GetChildren(todo[i])) todo.push_back(child);
                    }
                }),
            // A hit flash: the entity and every mesh below it glow `color` and fade back over `seconds`
            "flash", [](const ScriptEntity& e, sol::optional<glm::vec3> color, sol::optional<float> seconds, sol::optional<float> strength) {
                if (!e.Valid()) return;
                const glm::vec3 c = glm::pow(glm::clamp(color.value_or(glm::vec3(1.0f)), glm::vec3(0.0f), glm::vec3(1.0f)), glm::vec3(2.2f))
                    * std::max(0.0f, strength.value_or(3.0f));
                const float t = std::max(0.01f, seconds.value_or(0.25f));
                std::vector<entt::entity> todo{ e.Handle };
                for (size_t i = 0; i < todo.size(); i++) {
                    if (auto* mr = e.Owner->Registry().try_get<MeshRendererComponent>(todo[i])) {
                        mr->FlashColor = c;
                        mr->FlashTime = mr->FlashDuration = t;
                    }
                    for (entt::entity child : e.Owner->GetChildren(todo[i])) todo.push_back(child);
                }
            },
            "look_at", [](const ScriptEntity& e, const glm::vec3& target, sol::optional<glm::vec3> up) {
                e.Get<TransformComponent>();
                const glm::vec3 d = target - glm::vec3(e.Owner->GetWorldMatrix(e.Handle)[3]);   // in world space
                if (glm::dot(d, d) < 1e-10f) return;
                const glm::vec3 dir = glm::normalize(d);
                glm::vec3 u = up ? glm::normalize(*up) : glm::vec3(0.0f, 1.0f, 0.0f);
                if (std::abs(glm::dot(dir, u)) > 0.999f) u = glm::vec3(0.0f, 0.0f, 1.0f);   // looking straight up/down
                e.Owner->SetWorldRotation(e.Handle, glm::quatLookAt(dir, u));
            },
            "particles", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<ParticlesRef> {
                if (e.Has<ParticleEmitterComponent>()) return ParticlesRef{ e };
                return sol::nullopt;
            }),
            // add_particles("Fire") or add_particles{ preset = "Fire", rate, burst, texture, additive, emitting }
            "add_particles", [this](const ScriptEntity& e, sol::object opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ParticleEmitterComponent pe;
                if (opts.is<std::string>()) {
                    if (!ApplyParticlePreset(pe, opts.as<std::string>())) throw std::runtime_error("unknown particle preset");
                }
                else if (opts.is<sol::table>()) {
                    sol::table t = opts.as<sol::table>();
                    if (auto pr = t.get<sol::optional<std::string>>("preset"); pr && !ApplyParticlePreset(pe, *pr))
                        throw std::runtime_error("unknown particle preset \"" + *pr + "\"");
                    pe.Rate = t.get<sol::optional<float>>("rate").value_or(pe.Rate);
                    pe.Burst = t.get<sol::optional<int>>("burst").value_or(pe.Burst);
                    pe.Emitting = t.get<sol::optional<bool>>("emitting").value_or(pe.Emitting);
                    pe.Additive = t.get<sol::optional<bool>>("additive").value_or(pe.Additive);
                    pe.Gpu = t.get<sol::optional<bool>>("gpu").value_or(pe.Gpu);
                    pe.MaxParticles = std::max(1, t.get<sol::optional<int>>("max_particles").value_or(pe.MaxParticles));
                    pe.Turbulence = t.get<sol::optional<float>>("turbulence").value_or(pe.Turbulence);
                    pe.TurbulenceScale = std::max(0.01f, t.get<sol::optional<float>>("turbulence_scale").value_or(pe.TurbulenceScale));
                    pe.Stretch = std::max(0.0f, t.get<sol::optional<float>>("stretch").value_or(pe.Stretch));
                    pe.Collide = t.get<sol::optional<bool>>("collide").value_or(pe.Collide);
                    pe.Bounce = std::clamp(t.get<sol::optional<float>>("bounce").value_or(pe.Bounce), 0.0f, 1.0f);
                    if (sol::object lit = t["lit"]; lit.valid())     // a number 0..1, or true / false
                        pe.Lit = lit.is<bool>() ? (lit.as<bool>() ? 1.0f : 0.0f) : std::clamp(lit.as<float>(), 0.0f, 1.0f);
                    pe.GpuSort = t.get<sol::optional<bool>>("sort").value_or(pe.GpuSort);
                    pe.PerPixel = t.get<sol::optional<bool>>("lit_per_pixel").value_or(pe.PerPixel);
                    pe.CastShadows = t.get<sol::optional<bool>>("cast_shadows").value_or(pe.CastShadows);
                    pe.ShadowDensity = std::clamp(t.get<sol::optional<float>>("shadow_density").value_or(pe.ShadowDensity), 0.0f, 4.0f);
                    // ranges: { min, max } or one number
                    auto range = [&](const char* key, glm::vec2& out) {
                        sol::object o = t[key];
                        if (o.is<float>()) out = glm::vec2(o.as<float>());
                        else if (o.is<sol::table>()) {
                            sol::table r = o.as<sol::table>();
                            out = glm::vec2(r.get_or(1, out.x), r.get_or(2, r.get_or(1, out.y)));
                        }
                    };
                    range("lifetime", pe.Lifetime);
                    range("speed", pe.Speed);
                    if (auto v = t.get<sol::optional<glm::vec3>>("direction")) pe.Direction = *v;
                    pe.Spread = t.get<sol::optional<float>>("spread").value_or(pe.Spread);
                    pe.GravityScale = t.get<sol::optional<float>>("gravity_scale").value_or(pe.GravityScale);
                    pe.Drag = t.get<sol::optional<float>>("drag").value_or(pe.Drag);
                    range("size", pe.Size);
                    if (auto s = t.get<sol::optional<std::string>>("shape")) {
                        if (*s == "point") pe.Shape = EmitShape::Point;
                        else if (*s == "sphere") pe.Shape = EmitShape::Sphere;
                        else if (*s == "box") pe.Shape = EmitShape::Box;
                        else throw std::runtime_error("add_particles: shape \"point\", \"sphere\" or \"box\"");
                    }
                    if (auto v = t.get<sol::optional<glm::vec3>>("shape_size")) pe.ShapeSize = *v;
                    else if (auto r = t.get<sol::optional<float>>("shape_size")) pe.ShapeSize = glm::vec3(*r);
                    if (auto tex = t.get<sol::optional<std::string>>("texture"))
                        pe.Texture = Resources.FindTexture ? Resources.FindTexture(*tex) : nullptr;
                }
                e.Owner->Registry().emplace_or_replace<ParticleEmitterComponent>(e.Handle, pe);
                return ParticlesRef{ e };
            },
            "animator", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<AnimatorRef> {
                if (e.Has<AnimatorComponent>()) return AnimatorRef{ e };
                return sol::nullopt;
            }),
            "add_animator", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                AnimatorComponent a;
                if (opts) {
                    a.Clip = opts->get_or<std::string>("clip", a.Clip);
                    a.Speed = opts->get_or<float>("speed", a.Speed);
                    a.Loop = opts->get_or<bool>("loop", a.Loop);
                    a.BlendTime = opts->get_or<float>("blend", a.BlendTime);
                    a.Graph = opts->get_or<std::string>("graph", a.Graph);   // an animation graph instead of a clip
                    if (!a.Graph.empty()) {
                        a.GraphData = Resources.LoadAnimGraph ? Resources.LoadAnimGraph(a.Graph) : nullptr;
                        if (!a.GraphData) throw std::runtime_error("can't load the animation graph \"" + a.Graph + "\"");
                    }
                }
                e.Owner->Registry().emplace_or_replace<AnimatorComponent>(e.Handle, a);
                return AnimatorRef{ e };
            },
            "audio", sol::readonly_property([](const ScriptEntity& e) -> sol::optional<AudioRef> {
                if (e.Has<AudioSourceComponent>()) return AudioRef{ e };
                return sol::nullopt;
            }),
            "add_audio", [this](const ScriptEntity& e, const std::string& clip, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                AudioSourceComponent a;
                a.Clip = clip;
                if (opts) {
                    a.Volume = opts->get_or<float>("volume", a.Volume);
                    a.Pitch = opts->get_or<float>("pitch", a.Pitch);
                    a.Loop = opts->get_or<bool>("loop", a.Loop);
                    a.Spatial = opts->get_or<bool>("spatial", a.Spatial);
                    a.PlayOnStart = opts->get_or<bool>("play", a.PlayOnStart);
                    a.MinDistance = opts->get_or<float>("min_distance", a.MinDistance);
                    a.MaxDistance = opts->get_or<float>("max_distance", a.MaxDistance);
                    if (auto bus = opts->get<sol::optional<std::string>>("bus")) a.Bus = LuaAudioBus(*bus);
                    a.Occlusion = std::clamp(opts->get<sol::optional<float>>("occlusion").value_or(a.Occlusion), 0.0f, 1.0f);
                    a.Reverb = std::clamp(opts->get<sol::optional<float>>("reverb").value_or(a.Reverb), 0.0f, 1.0f);
                    a.Around = opts->get<sol::optional<bool>>("around").value_or(a.Around);
                }
                e.Owner->Registry().emplace_or_replace<AudioSourceComponent>(e.Handle, a);
                if (Audio && a.PlayOnStart) Audio->PlaySource(e.Handle);   // also restarts a replaced source
                return AudioRef{ e };
            },

            "has", [](const ScriptEntity& e, const std::string& kind) {
                if (!e.Valid()) return false;
                if (kind == "mesh")   return e.Has<MeshRendererComponent>();
                if (kind == "body")   return e.Has<RigidBodyComponent>();
                if (kind == "character") return e.Has<CharacterControllerComponent>();
                if (kind == "light")  return e.Has<PointLightComponent>();
                if (kind == "sun")    return e.Has<DirectionalLightComponent>();
                if (kind == "script") return e.Has<ScriptComponent>();
                if (kind == "spin")   return e.Has<SpinComponent>();
                if (kind == "orbit")  return e.Has<OrbitComponent>();
                if (kind == "camera") return e.Has<CameraComponent>();
                if (kind == "audio")  return e.Has<AudioSourceComponent>();
                if (kind == "collider") return e.Has<ColliderComponent>();
                if (kind == "animator") return e.Has<AnimatorComponent>();
                if (kind == "particles") return e.Has<ParticleEmitterComponent>();
                if (kind == "probe") return e.Has<ReflectionProbeComponent>();
                if (kind == "light_volume") return e.Has<LightProbeVolumeComponent>();
                if (kind == "reverb_zone") return e.Has<ReverbZoneComponent>();
                if (kind == "perception") return e.Has<PerceptionComponent>();
                if (kind == "lip_sync") return e.Has<LipSyncComponent>();
                if (kind == "water") return e.Has<WaterComponent>();
                if (kind == "fracture") return e.Has<FractureComponent>();
                if (kind == "motion_matching") return e.Has<MotionMatchingComponent>();
                if (kind == "spline") return e.Has<SplineComponent>();
                if (kind == "road") return e.Has<RoadComponent>();
                if (kind == "nav_link") return e.Has<NavLinkComponent>();
                if (kind == "map_marker") return e.Has<MapMarkerComponent>();
                if (kind == "decal") return e.Has<DecalComponent>();
                if (kind == "behavior") return e.Has<BehaviorTreeComponent>();
                if (kind == "joint") return e.Has<JointComponent>();
                if (kind == "vehicle") return e.Has<VehicleComponent>();
                if (kind == "cloth") return e.Has<ClothComponent>();
                if (kind == "trail") return e.Has<TrailComponent>();
                if (kind == "ragdoll") return e.Has<RagdollComponent>();
                throw std::runtime_error("unknown component kind '" + kind + "'");
            },
            "remove", [](const ScriptEntity& e, const std::string& kind) {
                if (!e.Valid()) return;
                auto& reg = e.Owner->Registry();
                if (kind == "mesh")        reg.remove<MeshRendererComponent>(e.Handle);
                else if (kind == "body")   reg.remove<RigidBodyComponent>(e.Handle);
                else if (kind == "character") reg.remove<CharacterControllerComponent>(e.Handle);
                else if (kind == "light")  reg.remove<PointLightComponent>(e.Handle);
                else if (kind == "sun")    reg.remove<DirectionalLightComponent>(e.Handle);
                else if (kind == "script") reg.remove<ScriptComponent>(e.Handle);
                else if (kind == "spin")   reg.remove<SpinComponent>(e.Handle);
                else if (kind == "orbit")  reg.remove<OrbitComponent>(e.Handle);
                else if (kind == "camera") reg.remove<CameraComponent>(e.Handle);
                else if (kind == "audio")  reg.remove<AudioSourceComponent>(e.Handle);
                else if (kind == "collider") reg.remove<ColliderComponent>(e.Handle);
                else if (kind == "animator") reg.remove<AnimatorComponent>(e.Handle);
                else if (kind == "particles") reg.remove<ParticleEmitterComponent>(e.Handle);
                else if (kind == "probe") reg.remove<ReflectionProbeComponent>(e.Handle);
                else if (kind == "light_volume") reg.remove<LightProbeVolumeComponent>(e.Handle);
                else if (kind == "reverb_zone") reg.remove<ReverbZoneComponent>(e.Handle);
                else if (kind == "perception") reg.remove<PerceptionComponent>(e.Handle);
                else if (kind == "lip_sync") reg.remove<LipSyncComponent>(e.Handle);
                else if (kind == "water") reg.remove<WaterComponent>(e.Handle);
                else if (kind == "fracture") reg.remove<FractureComponent>(e.Handle);
                else if (kind == "motion_matching") reg.remove<MotionMatchingComponent>(e.Handle);
                else if (kind == "spline") reg.remove<SplineComponent>(e.Handle);
                else if (kind == "road") reg.remove<RoadComponent>(e.Handle);
                else if (kind == "nav_link") reg.remove<NavLinkComponent>(e.Handle);
                else if (kind == "map_marker") reg.remove<MapMarkerComponent>(e.Handle);
                else if (kind == "decal") reg.remove<DecalComponent>(e.Handle);
                else if (kind == "behavior") reg.remove<BehaviorTreeComponent>(e.Handle);   // UpdateBehaviors stops the run
                else if (kind == "joint") reg.remove<JointComponent>(e.Handle);
                else if (kind == "vehicle") reg.remove<VehicleComponent>(e.Handle);
                else if (kind == "trail") reg.remove<TrailComponent>(e.Handle);
                else if (kind == "cloth") reg.remove<ClothComponent>(e.Handle);   // (the Mesh Renderer stays, with the last shape)
                else if (kind == "ragdoll") reg.remove<RagdollComponent>(e.Handle);
                else throw std::runtime_error("unknown component kind '" + kind + "'");
            },

            "add_mesh", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                MeshRendererComponent mr;
                const std::string geo = opts ? opts->get_or<std::string>("geometry", "cube") : "cube";
                mr.Geometry = Resources.FindGeometry ? Resources.FindGeometry(geo) : nullptr;
                if (!mr.Geometry) throw std::runtime_error("unknown geometry '" + geo + "'");
                if (opts) {
                    // The look lives in material files now; these went with it
                    for (const char* moved : { "texture", "unlit", "specular" })
                        if (opts->get<sol::object>(moved).valid())
                            throw std::runtime_error(std::string("add_mesh: '") + moved + "' is a material value now: give a material file (material = \"Materials/x.mat\")");
                    // Per-object overrides of the material's values
                    if (const auto v = opts->get<sol::optional<glm::vec3>>("color")) mr.Overrides.Color = *v;
                    if (const auto v = opts->get<sol::optional<glm::vec3>>("emissive")) mr.Overrides.Emissive = *v;
                    if (const auto v = opts->get<sol::optional<float>>("metallic")) mr.Overrides.Metallic = std::clamp(*v, 0.0f, 1.0f);
                    if (const auto v = opts->get<sol::optional<float>>("roughness")) mr.Overrides.Roughness = std::clamp(*v, 0.0f, 1.0f);
                    if (const auto am = opts->get<sol::optional<std::string>>("alpha_mode")) mr.Alpha = AlphaModeFromString(*am);
                    if (const auto op = opts->get<sol::optional<float>>("opacity")) {
                        mr.Opacity = std::clamp(*op, 0.0f, 1.0f);
                        if (mr.Opacity < 1.0f && mr.Alpha == AlphaMode::Opaque) mr.Alpha = AlphaMode::Blend;
                    }
                    mr.AlphaCutoff = opts->get<sol::optional<float>>("alpha_cutoff").value_or(mr.AlphaCutoff);
                    mr.CastShadows = opts->get<sol::optional<bool>>("cast_shadows").value_or(mr.CastShadows);
                    mr.Static = opts->get<sol::optional<bool>>("static").value_or(mr.Static);
                    mr.DoubleSided = opts->get<sol::optional<bool>>("double_sided").value_or(mr.DoubleSided);
                    mr.Wind = std::max(opts->get<sol::optional<float>>("wind").value_or(mr.Wind), 0.0f);
                    if (const auto lods = opts->get<sol::optional<sol::table>>("lods")) mr.Lods = ParseLods(*lods);
                    mr.CullDistance = std::max(opts->get<sol::optional<float>>("cull_distance").value_or(0.0f), 0.0f);
                    mr.ImpostorDistance = std::max(opts->get<sol::optional<float>>("impostor_distance").value_or(0.0f), 0.0f);
                    if (const auto mats = opts->get<sol::optional<sol::table>>("materials")) mr.Materials = ParseMaterialSlots(*mats);
                    else if (const auto mat = opts->get<sol::optional<std::string>>("material"); mat && !mat->empty())
                        mr.Materials.assign(std::max<size_t>(mr.Geometry->SubmeshCount(), 1), MaterialSlotFor(*mat));
                    // fit = metres: a model file is scaled and centred to that size (models come in any units)
                    if (const auto fit = opts->get<sol::optional<float>>("fit")) {
                        if (const auto* model = dynamic_cast<const Model*>(mr.Geometry.get())) {
                            mr.LocalOffset = model->GetGroundedMatrix(*fit);   // feet on the entity's origin
                            mr.UseModelMaterials = model->HasTexturedMaterials();
                        }
                    }
                }
                // A model file with levels of detail inside gets them, unless the script gave its own (after fit: the
                // distances follow the model's placed size)
                if (const auto* model = dynamic_cast<const Model*>(mr.Geometry.get()); model && (!opts || !opts->get<sol::optional<sol::table>>("lods")))
                    AssignModelLods(mr, *model);
                if (opts) if (const sol::object gen = (*opts)["generate_lods"]; gen.valid() && gen != sol::lua_nil && !(gen.is<bool>() && !gen.as<bool>()))
                    GenerateLods(mr, gen);
                // Vegetation with wind weights in its vertices sways unless the script chose a wind amount
                if (const auto* model = dynamic_cast<const Model*>(mr.Geometry.get()); model && model->HasVertexWind() && (!opts || !opts->get<sol::optional<float>>("wind")))
                    mr.Wind = 1.0f;
                e.Owner->Registry().emplace_or_replace<MeshRendererComponent>(e.Handle, mr);
                return MeshRef{ e };
            },
            "add_body", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                RigidBodyComponent rb;
                if (opts) {
                    rb.Type = ParseBodyType(opts->get_or<std::string>("type", "dynamic"));
                    const std::string shape = opts->get_or<std::string>("shape", "box");
                    if (shape == "sphere") rb.Shape = ColliderShape::Sphere;
                    else if (shape == "convex") rb.Shape = ColliderShape::ConvexHull;   // from the entity's mesh
                    else if (shape == "mesh") rb.Shape = ColliderShape::Mesh;           // exact, static/kinematic only
                    else if (shape == "capsule") rb.Shape = ColliderShape::Capsule;     // size = vec3(diameter, height, _)
                    else if (shape == "none") rb.Shape = ColliderShape::None;           // child colliders only
                    else if (shape != "box") throw std::runtime_error("unknown shape '" + shape + "' (box, sphere, capsule, convex, mesh, none)");
                    sol::object size = (*opts)["size"];
                    if (size.is<glm::vec3>())  rb.Size = size.as<glm::vec3>();
                    else if (size.is<float>()) rb.Size = glm::vec3(size.as<float>());
                    rb.Center = opts->get_or<glm::vec3>("center", rb.Center);
                    rb.Mass = opts->get_or<float>("mass", rb.Mass);
                    rb.Friction = opts->get_or<float>("friction", rb.Friction);
                    rb.Restitution = opts->get_or<float>("bounciness", rb.Restitution);
                    rb.IsTrigger = opts->get<sol::optional<bool>>("trigger").value_or(false);
                    rb.LockRotation = opts->get<sol::optional<bool>>("lock_rotation").value_or(false);
                    rb.NavObstacle = opts->get<sol::optional<bool>>("nav_obstacle").value_or(false);
                    rb.DetectKinematic = opts->get<sol::optional<bool>>("detect_kinematic").value_or(false);
                    rb.DetectStatic = opts->get<sol::optional<bool>>("detect_static").value_or(false);
                    rb.Buoyancy = std::max(opts->get<sol::optional<float>>("buoyancy").value_or(rb.Buoyancy), 0.0f);
                    rb.InitialVelocity = opts->get<sol::optional<glm::vec3>>("velocity").value_or(glm::vec3(0.0f));
                }
                e.Owner->Registry().emplace_or_replace<RigidBodyComponent>(e.Handle, rb);
                if (Physics) Physics->Invalidate(e.Handle);   // rebuilt from the new settings on next use
                return BodyRef{ e };
            },
            // An extra shape for the rigid body above this entity (a compound collider)
            "add_collider", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                ColliderComponent c;
                if (opts) {
                    const std::string shape = opts->get_or<std::string>("shape", "box");
                    if (shape == "sphere") c.Shape = ColliderShape::Sphere;
                    else if (shape == "capsule") c.Shape = ColliderShape::Capsule;
                    else if (shape == "convex") c.Shape = ColliderShape::ConvexHull;
                    else if (shape == "mesh") c.Shape = ColliderShape::Mesh;
                    else if (shape != "box") throw std::runtime_error("unknown collider shape '" + shape + "' (box, sphere, capsule, convex, mesh)");
                    sol::object size = (*opts)["size"];
                    if (size.is<glm::vec3>())  c.Size = size.as<glm::vec3>();
                    else if (size.is<float>()) c.Size = glm::vec3(size.as<float>());
                    c.Center = opts->get_or<glm::vec3>("center", c.Center);
                }
                e.Owner->Registry().emplace_or_replace<ColliderComponent>(e.Handle, c);
                // Rebuild the body it belongs to (the nearest ancestor with a RigidBody)
                int guard = 0;
                for (entt::entity p = e.Owner->GetParent(e.Handle); p != entt::null && guard++ < 256; p = e.Owner->GetParent(p))
                    if (e.Owner->Registry().all_of<RigidBodyComponent>(p)) { if (Physics) Physics->Invalidate(p); break; }
            },
            "add_light", [this](const ScriptEntity& e, sol::optional<sol::table> opts) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                PointLightComponent l;
                if (opts) {
                    l.Color = opts->get_or<glm::vec3>("color", l.Color);
                    l.Intensity = opts->get_or<float>("intensity", l.Intensity);
                    l.CastShadows = opts->get_or<bool>("shadows", l.CastShadows);
                    l.Range = std::max(opts->get<sol::optional<float>>("range").value_or(0.0f), 0.0f);
                    l.Radius = std::clamp(opts->get<sol::optional<float>>("radius").value_or(0.0f), 0.0f, 5.0f);
                    l.ContactShadows = opts->get<sol::optional<bool>>("contact_shadows").value_or(true);
                    l.BakedShadows = opts->get<sol::optional<bool>>("baked_shadows").value_or(false);
                    if (auto shape = opts->get<sol::optional<std::string>>("shape")) {
                        if (*shape != "sphere" && *shape != "tube" && *shape != "rect") throw std::runtime_error("add_light: shape is \"sphere\", \"tube\" or \"rect\"");
                        l.Shape = *shape == "tube" ? LightShape::Tube : *shape == "rect" ? LightShape::Rect : LightShape::Sphere;
                    }
                    l.Size.x = std::clamp(opts->get<sol::optional<float>>("width").value_or(l.Size.x), 0.0f, 100.0f);
                    l.Size.y = std::clamp(opts->get<sol::optional<float>>("height").value_or(l.Size.y), 0.0f, 100.0f);
                    l.SpotAngle = std::clamp(opts->get<sol::optional<float>>("spot_angle").value_or(0.0f), 0.0f, 179.0f);
                    l.SpotBlend = std::clamp(opts->get<sol::optional<float>>("spot_blend").value_or(l.SpotBlend), 0.0f, 1.0f);
                    if (auto cookie = opts->get<sol::optional<std::string>>("cookie"); cookie && !cookie->empty()) {
                        l.Cookie = Resources.FindTexture ? Resources.FindTexture("texture:" + *cookie) : nullptr;
                        if (!l.Cookie || !l.Cookie->GetID()) throw std::runtime_error("add_light: no image '" + *cookie + "'");
                    }
                    if (auto prof = opts->get<sol::optional<std::string>>("profile"); prof && !prof->empty()) {
                        l.Profile = Resources.FindTexture ? Resources.FindTexture("texture:" + *prof) : nullptr;
                        if (!l.Profile || !l.Profile->GetID()) throw std::runtime_error("add_light: no profile '" + *prof + "'");
                    }
                    l.CookieColumns = std::clamp(opts->get<sol::optional<int>>("cookie_columns").value_or(1), 1, 64);
                    l.CookieRows = std::clamp(opts->get<sol::optional<int>>("cookie_rows").value_or(1), 1, 64);
                    l.CookieFps = std::clamp(opts->get<sol::optional<float>>("cookie_fps").value_or(0.0f), 0.0f, 240.0f);
                    l.CookieFrame = std::max(opts->get<sol::optional<int>>("cookie_frame").value_or(0), 0);
                }
                e.Owner->Registry().emplace_or_replace<PointLightComponent>(e.Handle, l);
                return LightRef{ e };
            },
            "add_script", [this](const ScriptEntity& e, const std::string& path) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                e.Owner->Registry().emplace_or_replace<ScriptComponent>(e.Handle, ScriptComponent{ path });
                // The old instance may be the one running right now: swap it out once nothing iterates
                PendingRestart.push_back(e.Handle);
            },

            "clone", [this](const ScriptEntity& e) {
                if (!e.Valid()) throw std::runtime_error("entity no longer exists");
                return Wrap(e.Owner->DuplicateEntity(Entity(e.Handle, e.Owner)).GetHandle());
            },
            "destroy", [this](const ScriptEntity& e) { if (e.Valid()) PendingDestroy.push_back(e.Handle); },
            sol::meta_function::equal_to, [](const ScriptEntity& a, const ScriptEntity& b) { return a.Handle == b.Handle; },
            sol::meta_function::to_string, [](const ScriptEntity& e) {
                return e.Valid() ? "Entity(" + e.Get<TagComponent>().Tag + ")" : std::string("Entity(destroyed)");
            });

    }

} // namespace Engine
