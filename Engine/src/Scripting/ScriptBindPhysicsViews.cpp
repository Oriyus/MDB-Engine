// Lua bindings: component views (camera, joint, cloth, vehicle, ragdoll) (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindPhysicsViewsApi() {
        sol::state& lua = *Lua;
        (void)lua;
        // ---- camera usertype
        lua.new_usertype<CameraRef>("Camera", sol::no_constructor,
            "fov", sol::property(
                [](const CameraRef& c) { return c.E.Get<CameraComponent>().FOV; },
                [](const CameraRef& c, float v) { c.E.Get<CameraComponent>().FOV = v; }),
            "primary", sol::property(
                [](const CameraRef& c) { return c.E.Get<CameraComponent>().Primary; },
                [](const CameraRef& c, bool v) { c.E.Get<CameraComponent>().Primary = v; }),
            "small_objects", sol::property(
                [](const CameraRef& c) { return c.E.Get<CameraComponent>().SmallObjects; },
                [](const CameraRef& c, float v) { c.E.Get<CameraComponent>().SmallObjects = std::max(v, 0.0f); }),
            "grass_distance", sol::property(
                [](const CameraRef& c) { return c.E.Get<CameraComponent>().GrassDistance; },
                [](const CameraRef& c, float v) { c.E.Get<CameraComponent>().GrassDistance = std::max(v, 0.0f); }));

        // Joints (JointComponent): settings, and what the physics world says about it now. Changing type, connected,
        // anchor, axis, limits, spring or collide_connected rebuilds it next step (at the poses then); motor, friction
        // and break force apply at once. broken = false mends a broken joint (rebuilt where the bodies are).
        auto jointTypeName = [](JointType t) {
            static const char* k[] = { "fixed", "point", "hinge", "slider", "distance", "six_axis" };
            return std::string(k[std::clamp((int)t, 0, 5)]);
        };
        auto parseJointType = [](const std::string& s) {
            if (s == "fixed") return JointType::Fixed;
            if (s == "point") return JointType::Point;
            if (s == "hinge") return JointType::Hinge;
            if (s == "slider") return JointType::Slider;
            if (s == "distance") return JointType::Distance;
            if (s == "six_axis") return JointType::SixAxis;
            throw std::runtime_error("unknown joint type '" + s + "' (fixed, point, hinge, slider, distance, six_axis)");
        };
        auto parseMotor = [](const std::string& s) {
            if (s == "off") return JointMotor::Off;
            if (s == "velocity") return JointMotor::Velocity;
            if (s == "position") return JointMotor::Position;
            throw std::runtime_error("unknown joint motor '" + s + "' (off, velocity, position)");
        };
        auto entityID = [](const ScriptEntity& e) -> uint64_t {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            const auto* id = e.Owner->Registry().try_get<IDComponent>(e.Handle);
            return id ? id->ID : 0;
        };
        auto state = [this](const JointRef& j) { return Physics ? Physics->GetJointState(j.E.Handle) : JointState{}; };
        lua.new_usertype<JointRef>("Joint", sol::no_constructor,
            "type", sol::property(
                [jointTypeName](const JointRef& j) { return jointTypeName(j.E.Get<JointComponent>().Type); },
                [parseJointType](const JointRef& j, const std::string& v) { j.E.Get<JointComponent>().Type = parseJointType(v); }),
            "connected", sol::property(
                [this](const JointRef& j) -> sol::object {
                    const uint64_t id = j.E.Get<JointComponent>().ConnectedID;
                    const entt::entity o = id ? j.E.Owner->FindByID(id) : entt::null;
                    return o != entt::null ? MakeEntity(o) : sol::make_object(*Lua, sol::lua_nil);
                },
                [entityID](const JointRef& j, sol::object v) {
                    j.E.Get<JointComponent>().ConnectedID = v.is<ScriptEntity>() ? entityID(v.as<ScriptEntity>()) : 0;
                }),
            "anchor", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Anchor; },
                [](const JointRef& j, const glm::vec3& v) { j.E.Get<JointComponent>().Anchor = v; }),
            "connected_anchor", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().ConnectedAnchor; },
                [](const JointRef& j, const glm::vec3& v) { j.E.Get<JointComponent>().ConnectedAnchor = v; }),
            "axis", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Axis; },
                [](const JointRef& j, const glm::vec3& v) { j.E.Get<JointComponent>().Axis = v; }),
            // { min, max } (degrees for a hinge, metres otherwise), or nil for none
            "limits", sol::property(
                [this](const JointRef& j) -> sol::object {
                    const auto& c = j.E.Get<JointComponent>();
                    if (!c.Limits) return sol::make_object(*Lua, sol::lua_nil);
                    return sol::make_object(*Lua, Lua->create_table_with(1, c.LimitMin, 2, c.LimitMax));
                },
                [](const JointRef& j, sol::object v) {
                    auto& c = j.E.Get<JointComponent>();
                    if (v.is<sol::table>()) {
                        sol::table t = v.as<sol::table>();
                        c.Limits = true;
                        c.LimitMin = t.get<sol::optional<float>>(1).value_or(c.LimitMin);
                        c.LimitMax = t.get<sol::optional<float>>(2).value_or(c.LimitMax);
                    }
                    else c.Limits = false;
                }),
            "motor", sol::property(
                [](const JointRef& j) { static const char* k[] = { "off", "velocity", "position" }; return std::string(k[(int)j.E.Get<JointComponent>().Motor]); },
                [parseMotor](const JointRef& j, const std::string& v) { j.E.Get<JointComponent>().Motor = parseMotor(v); }),
            "motor_target", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().MotorTarget; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().MotorTarget = v; }),
            "motor_force", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().MotorForce; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().MotorForce = std::max(v, 0.0f); }),
            "friction", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Friction; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().Friction = std::max(v, 0.0f); }),
            "spring", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Spring; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().Spring = std::max(v, 0.0f); }),
            "damping", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Damping; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().Damping = std::max(v, 0.0f); }),
            "break_force", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().BreakForce; },
                [](const JointRef& j, float v) { j.E.Get<JointComponent>().BreakForce = std::max(v, 0.0f); }),
            "collide_connected", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().CollideConnected; },
                [](const JointRef& j, bool v) { j.E.Get<JointComponent>().CollideConnected = v; }),
            "broken", sol::property(
                [](const JointRef& j) { return j.E.Get<JointComponent>().Broken; },
                [](const JointRef& j, bool v) { j.E.Get<JointComponent>().Broken = v; }),
            // What the physics world says (last fixed step); 0 / false until Play builds it
            "active", sol::readonly_property([state](const JointRef& j) { return state(j).Active; }),
            "angle", sol::readonly_property([state](const JointRef& j) { return state(j).Angle; }),
            "position", sol::readonly_property([state](const JointRef& j) { return state(j).Position; }),
            "length", sol::readonly_property([state](const JointRef& j) { return state(j).Length; }),
            "force", sol::readonly_property([state](const JointRef& j) { return state(j).Force; }),
            // six-axis: { move_x = "locked" | "free" | { min, max }, ... } (setting merges the axes given)
            "axes", sol::property(
                [this](const JointRef& j) {
                    const auto& c = j.E.Get<JointComponent>();
                    sol::table t = Lua->create_table();
                    for (int i = 0; i < 6; i++) {
                        if (c.SixMode[i] == JointAxisMode::Limited) t[kSixAxisNames[i]] = Lua->create_table_with(1, c.SixMin[i], 2, c.SixMax[i]);
                        else t[kSixAxisNames[i]] = c.SixMode[i] == JointAxisMode::Free ? "free" : "locked";
                    }
                    return t;
                },
                [](const JointRef& j, const sol::table& t) { SetSixAxes(j.E.Get<JointComponent>(), t); }),
            "offset", sol::readonly_property([state](const JointRef& j) { return state(j).Offset; }),
            "turn", sol::readonly_property([state](const JointRef& j) { return state(j).Turn; }));

        // Cloth (ClothComponent): settings (a shape setting rebuilds it next step; damping, friction, pressure, wind and
        // gravity are live) and the simulated state (Play only; world space, after the last fixed step)
        auto cstate = [this](const ClothRef& c) { ClothState s; bool on = Physics && Physics->GetClothState(c.E.Handle, s); return std::make_pair(on, s); };
#define MDB_CLOTH_FLOAT(name, field, lo, hi) \
            name, sol::property([](const ClothRef& c) { return c.E.Get<ClothComponent>().field; }, \
                                [](const ClothRef& c, float x) { c.E.Get<ClothComponent>().field = std::clamp(x, lo, hi); })
        lua.new_usertype<ClothRef>("Cloth", sol::no_constructor,
            "shape", sol::property([](const ClothRef& c) { return std::string(ClothShapeName(c.E.Get<ClothComponent>().Shape)); },
                [](const ClothRef& c, const std::string& s) { if (!ClothShapeFromName(s, c.E.Get<ClothComponent>().Shape)) throw std::runtime_error("cloth.shape: \"cloth\" or \"ball\""); }),
            "pin", sol::property([](const ClothRef& c) { return std::string(ClothPinName(c.E.Get<ClothComponent>().Pin)); },
                [](const ClothRef& c, const std::string& s) { if (!ClothPinFromName(s, c.E.Get<ClothComponent>().Pin)) throw std::runtime_error("cloth.pin: none, top, top_corners, corners or left"); }),
            "width", sol::property([](const ClothRef& c) { return c.E.Get<ClothComponent>().Size.x; },
                [](const ClothRef& c, float v) { c.E.Get<ClothComponent>().Size.x = std::max(v, 0.01f); }),
            "height", sol::property([](const ClothRef& c) { return c.E.Get<ClothComponent>().Size.y; },
                [](const ClothRef& c, float v) { c.E.Get<ClothComponent>().Size.y = std::max(v, 0.01f); }),
            "segments", sol::property([](const ClothRef& c) { return (int)c.E.Get<ClothComponent>().Segments; },
                [](const ClothRef& c, int v) { c.E.Get<ClothComponent>().Segments = (uint32_t)std::clamp(v, 2, 64); }),
            MDB_CLOTH_FLOAT("mass", Mass, 0.001f, 1e6f),
            MDB_CLOTH_FLOAT("stiffness", Stiffness, 0.0f, 1.0f),
            MDB_CLOTH_FLOAT("bend", Bend, 0.0f, 1.0f),
            MDB_CLOTH_FLOAT("damping", Damping, 0.0f, 1e3f),
            MDB_CLOTH_FLOAT("friction", Friction, 0.0f, 10.0f),
            MDB_CLOTH_FLOAT("pressure", Pressure, 0.0f, 1e3f),
            MDB_CLOTH_FLOAT("thickness", Thickness, 0.0f, 1.0f),
            MDB_CLOTH_FLOAT("wind", Wind, -100.0f, 100.0f),
            MDB_CLOTH_FLOAT("gravity_scale", GravityScale, -100.0f, 100.0f),
            MDB_CLOTH_FLOAT("tear", Tear, 0.0f, 100.0f),
            MDB_CLOTH_FLOAT("buoyancy", Buoyancy, 0.0f, 100.0f),
            "triangles", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Triangles; }),
            "torn", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Torn; }),
            // tear out the triangles round a world point (next step), e.g. a blade or a shot; false if not simulated
            "tear_at", [this](const ClothRef& c, const glm::vec3& p, sol::optional<float> r) {
                return Physics && Physics->TearCloth(c.E.Handle, p, r.value_or(0.15f));
            },
            "active", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).first; }),
            "vertices", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Vertices; }),
            "pinned", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Pinned; }),
            "center", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Center; }),
            "velocity", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Velocity; }),
            "min", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Min; }),
            "max", sol::readonly_property([cstate](const ClothRef& c) { return cstate(c).second.Max; }),
            "vertex", [this](const ClothRef& c, int i) -> sol::optional<glm::vec3> {   // 1-based, world
                glm::vec3 p;
                if (Physics && i >= 1 && Physics->ClothVertex(c.E.Handle, (uint32_t)(i - 1), p)) return p;
                return sol::nullopt;
            },
            "add_impulse", [this](const ClothRef& c, const glm::vec3& imp) { if (Physics) Physics->AddClothImpulse(c.E.Handle, imp); });
#undef MDB_CLOTH_FLOAT

        // Vehicles (VehicleComponent): driving inputs (live), settings (changing them rebuilds the vehicle next step) and
        // what the physics world says (last fixed step). Wheel indices start at 1.
        auto vstate = [this](const VehicleRef& v) { return Physics ? Physics->GetVehicleState(v.E.Handle) : VehicleState{}; };
        auto wheelIndex = [](const VehicleState& s, int i) {
            if (i < 1 || i > (int)s.Contact.size()) throw std::runtime_error("vehicle: no wheel " + std::to_string(i));
            return (size_t)(i - 1);
        };
#define MDB_VEH_FLOAT(name, field, lo, hi) \
            name, sol::property([](const VehicleRef& v) { return v.E.Get<VehicleComponent>().field; }, \
                                [](const VehicleRef& v, float x) { v.E.Get<VehicleComponent>().field = std::clamp(x, lo, hi); })
        lua.new_usertype<VehicleRef>("Vehicle", sol::no_constructor,
            MDB_VEH_FLOAT("throttle", Throttle, -1.0f, 1.0f),
            MDB_VEH_FLOAT("steer", Steering, -1.0f, 1.0f),
            MDB_VEH_FLOAT("brake", Brake, 0.0f, 1.0f),
            MDB_VEH_FLOAT("handbrake", Handbrake, 0.0f, 1.0f),
            MDB_VEH_FLOAT("max_steer", MaxSteer, 0.0f, 89.0f),
            MDB_VEH_FLOAT("engine_torque", EngineTorque, 0.0f, 1e7f),
            MDB_VEH_FLOAT("max_rpm", MaxRpm, 1100.0f, 1e5f),
            MDB_VEH_FLOAT("brake_torque", BrakeTorque, 0.0f, 1e7f),
            MDB_VEH_FLOAT("handbrake_torque", HandbrakeTorque, 0.0f, 1e7f),
            MDB_VEH_FLOAT("grip", Grip, 0.0f, 100.0f),
            MDB_VEH_FLOAT("anti_roll", AntiRoll, 0.0f, 1e7f),
            MDB_VEH_FLOAT("max_tilt", MaxTilt, 1.0f, 180.0f),
            MDB_VEH_FLOAT("engine_volume", EngineVolume, 0.0f, 10.0f),
            MDB_VEH_FLOAT("idle_pitch", IdlePitch, 0.05f, 8.0f),
            MDB_VEH_FLOAT("max_pitch", MaxPitch, 0.05f, 8.0f),
            MDB_VEH_FLOAT("skid_volume", SkidVolume, 0.0f, 10.0f),
            "engine_sound", sol::property([](const VehicleRef& v) { return v.E.Get<VehicleComponent>().EngineSound; },
                                          [](const VehicleRef& v, const std::string& s) { v.E.Get<VehicleComponent>().EngineSound = s; }),
            "skid_sound", sol::property([](const VehicleRef& v) { return v.E.Get<VehicleComponent>().SkidSound; },
                                        [](const VehicleRef& v, const std::string& s) { v.E.Get<VehicleComponent>().SkidSound = s; }),
            // what its sounds play at now: engine pitch and volume, the tyres' volume (0 without sounds / not driving)
            "engine_pitch", sol::readonly_property([this](const VehicleRef& v) {
                float p = 0, vol = 0, s = 0; v.E.Get<VehicleComponent>();
                return Audio && Audio->VehicleSound(v.E.Handle, p, vol, s) ? p : 0.0f; }),
            "engine_level", sol::readonly_property([this](const VehicleRef& v) {
                float p = 0, vol = 0, s = 0; v.E.Get<VehicleComponent>();
                return Audio && Audio->VehicleSound(v.E.Handle, p, vol, s) ? vol : 0.0f; }),
            "skid_level", sol::readonly_property([this](const VehicleRef& v) {
                float p = 0, vol = 0, s = 0; v.E.Get<VehicleComponent>();
                return Audio && Audio->VehicleSound(v.E.Handle, p, vol, s) ? s : 0.0f; }),
            // a copy of the wheels ({ position, radius, ... }); assign a list to replace them
            "wheels", sol::property(
                [this](const VehicleRef& v) {
                    sol::table list = Lua->create_table();
                    int n = 1;
                    for (const auto& w : v.E.Get<VehicleComponent>().Wheels) {
                        sol::table t = Lua->create_table();
                        t["position"] = w.Position;
                        t["radius"] = w.Radius;
                        t["width"] = w.Width;
                        t["suspension"] = Lua->create_table_with(1, w.SuspensionMin, 2, w.SuspensionMax);
                        t["frequency"] = w.SuspensionFrequency;
                        t["damping"] = w.SuspensionDamping;
                        t["steer"] = w.Steer;
                        t["drive"] = w.Drive;
                        t["handbrake"] = w.Handbrake;
                        const entt::entity o = w.Visual ? v.E.Owner->FindByID(w.Visual) : entt::null;
                        if (o != entt::null) t["visual"] = MakeEntity(o);
                        list[n++] = t;
                    }
                    return list;
                },
                [](const VehicleRef& v, const sol::table& t) {
                    std::vector<VehicleWheel> wheels;
                    for (size_t i = 1; i <= t.size(); i++) wheels.push_back(WheelFromLua(t.get<sol::table>(i)));
                    v.E.Get<VehicleComponent>().Wheels = std::move(wheels);
                }),
            "active", sol::readonly_property([vstate](const VehicleRef& v) { return vstate(v).Active; }),
            "speed", sol::readonly_property([vstate](const VehicleRef& v) { return vstate(v).Speed; }),
            "rpm", sol::readonly_property([vstate](const VehicleRef& v) { return vstate(v).Rpm; }),
            "gear", sol::readonly_property([vstate](const VehicleRef& v) { return vstate(v).Gear; }),
            "grounded", sol::readonly_property([vstate](const VehicleRef& v) {     // how many wheels touch the ground
                int n = 0;
                for (bool c : vstate(v).Contact) n += c ? 1 : 0;
                return n;
            }),
            "contact", [vstate, wheelIndex](const VehicleRef& v, int i) { const auto s = vstate(v); return (bool)s.Contact[wheelIndex(s, i)]; },
            "suspension", [vstate, wheelIndex](const VehicleRef& v, int i) { const auto s = vstate(v); return s.Suspension[wheelIndex(s, i)]; },
            "ground", [this, vstate, wheelIndex](const VehicleRef& v, int i) -> sol::object {
                const auto s = vstate(v);
                const entt::entity g = s.Ground[wheelIndex(s, i)];
                return g != entt::null ? MakeEntity(g) : sol::make_object(*Lua, sol::lua_nil);
            });
#undef MDB_VEH_FLOAT

        // Reflection probes: the box, its blend, and bake() for a new capture (the scene as it is now; the next frame)
        // Balance (live): balance, balance_limit; read-only balanced, balance_error (m). get_up{ front, back, blend, loop }.
        // e.ragdoll: settings (changes rebuild hitboxes at once; a simulated ragdoll takes them the next time it starts),
        // active (true starts it from the animated pose; false fades back to the animation over blend_out seconds),
        // stop([seconds]), add_impulse(impulse [, bone [, point]]), fit() (parts from the skeleton again), and the
        // read-only weight (1 simulated .. 0 animated), simulated, velocity (m/s, the mean of its parts).
        // Powered (live): motor, motor_frequency, hold, set_strength(bone, s) / strength(bone); read-only held (simulated
        // with hold > 0), pose_error (m: the posture, relative to the root part) / place_error (m: in the world), body_forward / body_up (the
        // entity's +Z / +Y as the root part carries them; nil unless simulated) and heading (the yaw, radians like
        // e.rotation.y, that faces body_forward along the ground, or body_up when forward points up or down)
        lua.new_usertype<RagdollRef>("Ragdoll", sol::no_constructor,
            "active", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Active; },
                [](const RagdollRef& r, bool v) { r.E.Get<RagdollComponent>().Active = v; }),
            "motor", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Motor; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Motor = std::clamp(v, 0.0f, 1.0f); }),
            "motor_frequency", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().MotorFrequency; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().MotorFrequency = std::clamp(v, 0.5f, 30.0f); }),
            "hold", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Hold; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Hold = std::clamp(v, 0.0f, 1.0f); }),
            "balance", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Balance; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Balance = std::clamp(v, 0.0f, 1.0f); }),
            "balance_limit", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().BalanceLimit; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().BalanceLimit = std::max(v, 0.01f); }),
            "buoyancy", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Buoyancy; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Buoyancy = std::max(v, 0.0f); }),
            "balanced", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                float err;
                return Physics && Physics->GetRagdollBalance(r.E.Handle, err);
            }),
            "balance_error", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                float err = 0.0f;
                if (Physics) Physics->GetRagdollBalance(r.E.Handle, err);
                return err;
            }),
            // Stepping (live, with balance): stepping, step_trigger, step_length, step_time, step_height; read-only steps
            // (taken since it was built), step_foot (the bone of the foot in the air, or nil), planted (feet held where
            // steps put them), feet (the foot bones)
            "stepping", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Stepping; },
                [](const RagdollRef& r, bool v) { r.E.Get<RagdollComponent>().Stepping = v; }),
            "step_trigger", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().StepTrigger; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().StepTrigger = std::max(v, 0.005f); }),
            "step_length", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().StepLength; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().StepLength = std::max(v, 0.01f); }),
            "step_time", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().StepTime; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().StepTime = std::max(v, 0.05f); }),
            "step_height", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().StepHeight; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().StepHeight = std::max(v, 0.0f); }),
            "steps", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                PhysicsWorld::RagdollSteps s;
                if (Physics) Physics->GetRagdollSteps(r.E.Handle, s);
                return s.Steps;
            }),
            "step_foot", sol::readonly_property([this](const RagdollRef& r) -> sol::optional<std::string> {
                r.E.Get<RagdollComponent>();
                PhysicsWorld::RagdollSteps s;
                if (Physics && Physics->GetRagdollSteps(r.E.Handle, s) && !s.Foot.empty()) return s.Foot;
                return sol::nullopt;
            }),
            "planted", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                PhysicsWorld::RagdollSteps s;
                return Physics && Physics->GetRagdollSteps(r.E.Handle, s) && s.Planted;
            }),
            "feet", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                PhysicsWorld::RagdollSteps s;
                if (Physics) Physics->GetRagdollSteps(r.E.Handle, s);
                sol::table t = Lua->create_table();
                for (size_t i = 0; i < s.Feet.size(); i++) t[i + 1] = s.Feet[i];
                return t;
            }),
            // Full-body IK (powered ragdolls): reach(bone, point | entity [, { weight = 0..1, chain = "limb" | "body" | n,
            // offset = vec3 (with an entity) }]) keeps bringing that part there (one goal per bone; again replaces it);
            // release([bone]) drops one / all; goals() lists them; part_position(bone) -> where the part's body is and
            // where the drive wants it (nil unless simulated)
            "reach", [](const RagdollRef& r, const std::string& bone, sol::object target, sol::optional<sol::table> opts) {
                auto& rc = r.E.Get<RagdollComponent>();
                bool known = false;
                for (const auto& p : rc.Parts) if (p.Bone == bone) known = true;
                if (!known) {
                    const auto* mr = r.E.Owner->Registry().try_get<MeshRendererComponent>(r.E.Handle);
                    const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                    known = model && model->FindNode(bone) >= 0;
                }
                if (!known) throw std::runtime_error("ragdoll:reach: no bone '" + bone + "'");
                RagdollComponent::Goal g;
                g.Bone = bone;
                if (target.is<ScriptEntity>()) {
                    const ScriptEntity t = target.as<ScriptEntity>();
                    if (!t.Valid() || !t.Has<IDComponent>()) throw std::runtime_error("ragdoll:reach: the entity no longer exists");
                    g.Target = t.Get<IDComponent>().ID;
                }
                else if (target.is<glm::vec3>()) g.Point = target.as<glm::vec3>();
                else throw std::runtime_error("ragdoll:reach: the target is a vec3 or an entity");
                if (opts) {
                    for (const auto& [k, v] : *opts) {
                        const std::string key = k.as<std::string>();
                        if (key == "weight") g.Weight = std::clamp(v.as<float>(), 0.0f, 1.0f);
                        else if (key == "offset" && g.Target != 0) g.Point = v.as<glm::vec3>();
                        else if (key == "chain") {
                            if (v.is<std::string>()) {
                                const std::string c = v.as<std::string>();
                                if (c == "limb") g.Chain = 0;
                                else if (c == "body") g.Chain = -1;
                                else throw std::runtime_error("ragdoll:reach: chain is \"limb\", \"body\" or a number of parts");
                            }
                            else g.Chain = std::max(v.as<int>(), 1);
                        }
                        else throw std::runtime_error("ragdoll:reach: unknown option '" + key + "'");
                    }
                }
                for (auto& old : rc.Goals) if (old.Bone == bone) { old = g; return; }
                rc.Goals.push_back(g);
            },
            "release", [](const RagdollRef& r, sol::optional<std::string> bone) {
                auto& goals = r.E.Get<RagdollComponent>().Goals;
                if (!bone) { goals.clear(); return; }
                goals.erase(std::remove_if(goals.begin(), goals.end(), [&](const auto& g) { return g.Bone == *bone; }), goals.end());
            },
            "goals", [this](const RagdollRef& r) {
                sol::table list = Lua->create_table();
                int i = 1;
                for (const auto& g : r.E.Get<RagdollComponent>().Goals) {
                    sol::table t = Lua->create_table();
                    t["bone"] = g.Bone;
                    t["weight"] = g.Weight;
                    t["chain"] = g.Chain;
                    if (g.Target != 0) {
                        const entt::entity o = r.E.Owner->FindByID(g.Target);
                        if (o != entt::null) t["target"] = MakeEntity(o);
                        t["offset"] = g.Point;
                    }
                    else t["point"] = g.Point;
                    list[i++] = t;
                }
                return list;
            },
            "part_position", [this](const RagdollRef& r, const std::string& bone) -> std::tuple<sol::object, sol::object> {
                r.E.Get<RagdollComponent>();
                glm::vec3 p, t;
                if (!Physics || !Physics->GetRagdollPart(r.E.Handle, bone, p, &t))
                    return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, sol::lua_nil) };
                return { sol::make_object(*Lua, p), sol::make_object(*Lua, t) };
            },
            // get_up{ front = clip or state, back = clip or state, blend = seconds, loop = false }: stop the ragdoll, turn
            // the entity to face the way the body lies (heading), and play the clip for how it lies ("back": its up
            // points down; else "front"; one missing = the other), as a graph state if the animator runs a graph.
            // Returns "front" / "back" (nil when not simulated). The bodies fade into the clip over blend (blend_out).
            "get_up", [this](const RagdollRef& r, sol::optional<sol::table> opts) -> sol::object {
                auto& rc = r.E.Get<RagdollComponent>();
                glm::vec3 f, u;
                if (!Physics || !rc.Active || !Physics->GetRagdollFacing(r.E.Handle, f, u)) return sol::make_object(*Lua, sol::lua_nil);
                const bool back = u.y < 0.0f;
                const glm::vec3 d = std::abs(f.y) < 0.7f ? f : (back ? -u : u);
                std::optional<std::string> front, backClip;
                float blend = rc.BlendOut;
                bool loop = false;
                if (opts) {
                    if (auto v = opts->get<sol::optional<std::string>>("front")) front = *v;
                    if (auto v = opts->get<sol::optional<std::string>>("back")) backClip = *v;
                    blend = std::max(opts->get<sol::optional<float>>("blend").value_or(blend), 0.0f);
                    loop = opts->get<sol::optional<bool>>("loop").value_or(false);
                }
                auto& t = r.E.Get<TransformComponent>();
                if (glm::length(glm::vec2(d.x, d.z)) > 1e-4f) t.Rotation = glm::vec3(0.0f, std::atan2(d.x, d.z), 0.0f);
                rc.BlendOut = blend;
                rc.Active = false;
                const std::optional<std::string> clip = back ? (backClip ? backClip : front) : (front ? front : backClip);
                if (clip && r.E.Has<AnimatorComponent>()) {
                    auto& an = r.E.Get<AnimatorComponent>();
                    if (an.GraphData) {
                        if (!AnimGraphPlayState(an, 0, *clip, blend))
                            throw std::runtime_error("ragdoll:get_up: no state \"" + *clip + "\" in the animation graph");
                    }
                    else {
                        an.BlendTime = blend;
                        an.Clip = *clip;
                        an.Loop = loop;
                        an.Playing = true;
                    }
                }
                return sol::make_object(*Lua, std::string(back ? "back" : "front"));
            },
            "set_strength", [](const RagdollRef& r, const std::string& bone, float s) {
                for (auto& p : r.E.Get<RagdollComponent>().Parts)
                    if (p.Bone == bone) { p.Strength = std::max(s, 0.0f); return; }
                throw std::runtime_error("ragdoll:set_strength: no part on bone '" + bone + "'");
            },
            "strength", [](const RagdollRef& r, const std::string& bone) {
                for (const auto& p : r.E.Get<RagdollComponent>().Parts) if (p.Bone == bone) return p.Strength;
                throw std::runtime_error("ragdoll:strength: no part on bone '" + bone + "'");
            },
            "held", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics && Physics->RagdollHeld(r.E.Handle);
            }),
            "pose_error", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics ? Physics->GetRagdollPoseError(r.E.Handle, false) : 0.0f;
            }),
            "place_error", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics ? Physics->GetRagdollPoseError(r.E.Handle, true) : 0.0f;
            }),
            "body_forward", sol::readonly_property([this](const RagdollRef& r) -> sol::optional<glm::vec3> {
                r.E.Get<RagdollComponent>();
                glm::vec3 f, u;
                if (Physics && Physics->GetRagdollFacing(r.E.Handle, f, u)) return f;
                return sol::nullopt;
            }),
            "body_up", sol::readonly_property([this](const RagdollRef& r) -> sol::optional<glm::vec3> {
                r.E.Get<RagdollComponent>();
                glm::vec3 f, u;
                if (Physics && Physics->GetRagdollFacing(r.E.Handle, f, u)) return u;
                return sol::nullopt;
            }),
            "heading", sol::readonly_property([this](const RagdollRef& r) -> sol::optional<float> {
                r.E.Get<RagdollComponent>();
                glm::vec3 f, u;
                if (!Physics || !Physics->GetRagdollFacing(r.E.Handle, f, u)) return sol::nullopt;
                const glm::vec3 d = std::abs(f.y) < 0.7f ? f : u;
                return std::atan2(d.x, d.z);
            }),
            "hitboxes", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Hitboxes; },
                [](const RagdollRef& r, bool v) { r.E.Get<RagdollComponent>().Hitboxes = v; }),
            "mass", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Mass; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Mass = std::max(v, 0.1f); }),
            "friction", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Friction; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().Friction = std::max(v, 0.0f); }),
            "joint_friction", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().JointFriction; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().JointFriction = std::max(v, 0.0f); }),
            "blend_out", sol::property(
                [](const RagdollRef& r) { return r.E.Get<RagdollComponent>().BlendOut; },
                [](const RagdollRef& r, float v) { r.E.Get<RagdollComponent>().BlendOut = std::max(v, 0.0f); }),
            "parts", sol::property(
                [this](const RagdollRef& r) { return RagdollPartsTable(r.E.Get<RagdollComponent>()); },
                [](const RagdollRef& r, const sol::table& t) { r.E.Get<RagdollComponent>().Parts = RagdollPartsFrom(t); }),
            "weight", sol::readonly_property([](const RagdollRef& r) { return r.E.Get<RagdollComponent>().Weight; }),
            "simulated", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics && Physics->RagdollSimulated(r.E.Handle);
            }),
            "velocity", sol::readonly_property([this](const RagdollRef& r) {
                r.E.Get<RagdollComponent>();
                return Physics ? Physics->GetRagdollVelocity(r.E.Handle) : glm::vec3(0.0f);
            }),
            "stop", [](const RagdollRef& r, sol::optional<float> seconds) {
                auto& rc = r.E.Get<RagdollComponent>();
                if (seconds) rc.BlendOut = std::max(*seconds, 0.0f);
                rc.Active = false;
            },
            "add_impulse", [this](const RagdollRef& r, const glm::vec3& impulse, sol::optional<std::string> bone, sol::optional<glm::vec3> point) {
                r.E.Get<RagdollComponent>();
                if (Physics) Physics->AddRagdollImpulse(r.E.Handle, impulse, bone.value_or(""), point ? &*point : nullptr);
            },
            "fit", [](const RagdollRef& r) {
                auto& rc = r.E.Get<RagdollComponent>();
                const auto* mr = r.E.Owner->Registry().try_get<MeshRendererComponent>(r.E.Handle);
                const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                if (!model || !model->IsSkinned()) throw std::runtime_error("ragdoll:fit(): the entity needs a skinned model");
                return FitRagdoll(*model, mr->LocalOffset, rc);
            });

    }

} // namespace Engine
