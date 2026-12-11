#include "Scene/EntityJson.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/SceneSerializer.h"
#include "Scene/Terrain.h"
#include "Scene/Ragdoll.h"
#include "Scene/Cloth.h"
#include "Scene/Spline.h"
#include "Renderer/MaterialAsset.h"
#include "Core/Log.h"

#include <cstdio>

#include <algorithm>

using json = nlohmann::json;

namespace Engine {

    // Alpha modes are saved by name ("opaque", "cutout", "blend")
    static const char* AlphaModeName(AlphaMode m) {
        return m == AlphaMode::Cutout ? "cutout" : m == AlphaMode::Blend ? "blend" : "opaque";
    }
    static AlphaMode AlphaModeFromName(const std::string& s) {
        return s == "cutout" ? AlphaMode::Cutout : s == "blend" ? AlphaMode::Blend : AlphaMode::Opaque;
    }

    json ComponentsToJson(Entity e, const ResourceRegistry& res) {
        json j = json::object();
        if (e.Has<MeshRendererComponent>()) {
            auto& mr = e.Get<MeshRendererComponent>();
            j["meshRenderer"] = {
                { "geometry", res.GeometryName && !e.Has<ClothComponent>() && !e.Has<RoadComponent>() ? res.GeometryName(mr.Geometry) : std::string() },   // (a cloth or road makes its own)
                { "localOffset", mr.LocalOffset },
                { "useModelMaterials", mr.UseModelMaterials },
                { "alphaMode", AlphaModeName(mr.Alpha) },
                { "opacity", mr.Opacity },
                { "alphaCutoff", mr.AlphaCutoff },
                { "castShadows", mr.CastShadows },
                { "static", mr.Static },
            };
            // Only when it sways, so other mesh renderers keep their old JSON (no prefab overrides appear)
            if (mr.Wind != 0.0f) j["meshRenderer"]["wind"] = mr.Wind;
            if (mr.DoubleSided) j["meshRenderer"]["doubleSided"] = true;      // likewise only when set
            if (mr.Overrides.Any()) {                     // a script's per-object values (save games), only when set
                json o = json::object();
                if (mr.Overrides.Color) o["color"] = *mr.Overrides.Color;
                if (mr.Overrides.Emissive) o["emissive"] = *mr.Overrides.Emissive;
                if (mr.Overrides.Metallic) o["metallic"] = *mr.Overrides.Metallic;
                if (mr.Overrides.Roughness) o["roughness"] = *mr.Overrides.Roughness;
                j["meshRenderer"]["overrides"] = std::move(o);
            }
            if (!mr.BlocksGrass) j["meshRenderer"]["blocksGrass"] = false;          // likewise only when changed
            if (mr.GrassMargin != 0.0f) j["meshRenderer"]["grassMargin"] = mr.GrassMargin;
            if (!mr.Lods.empty()) {                       // levels of detail, likewise only when there are any
                json lods = json::array();
                for (const MeshLod& l : mr.Lods)
                    lods.push_back({ { "geometry", res.GeometryName ? res.GeometryName(l.Geometry) : std::string() },{ "distance", l.Distance } });
                j["meshRenderer"]["lods"] = std::move(lods);
            }
            if (mr.CullDistance > 0.0f) j["meshRenderer"]["cullDistance"] = mr.CullDistance;
            if (mr.ImpostorDistance > 0.0f) j["meshRenderer"]["impostorDistance"] = mr.ImpostorDistance;
            if (mr.LightmapScale != 1.0f) j["meshRenderer"]["lightmapScale"] = mr.LightmapScale;
            if (!mr.BlendShapes.empty()) {
                nlohmann::json bs = nlohmann::json::object();
                for (const auto& [name, w] : mr.BlendShapes) bs[name] = w;
                j["meshRenderer"]["blendShapes"] = bs;
            }
            {                                             // material files per part, likewise only when any is set
                size_t n = mr.Materials.size();
                while (n > 0 && mr.Materials[n - 1].Path.empty()) n--;
                if (n > 0) {
                    json mats = json::array();
                    for (size_t i = 0; i < n; i++) mats.push_back(mr.Materials[i].Path);
                    j["meshRenderer"]["materials"] = std::move(mats);
                }
            }
        }
        if (e.Has<PointLightComponent>()) {
            auto& l = e.Get<PointLightComponent>();
            j["pointLight"] = { { "color", l.Color },{ "intensity", l.Intensity },{ "castShadows", l.CastShadows } };
            if (l.Range > 0.0f) j["pointLight"]["range"] = l.Range;
            if (l.Radius > 0.0f) j["pointLight"]["radius"] = l.Radius;
            if (!l.ContactShadows) j["pointLight"]["contactShadows"] = false;
            if (l.BakedShadows) j["pointLight"]["bakedShadows"] = true;
            if (l.Shape != LightShape::Sphere) {
                j["pointLight"]["shape"] = l.Shape == LightShape::Tube ? "tube" : "rect";
                j["pointLight"]["size"] = { l.Size.x, l.Size.y };
            }
            if (l.IsSpot()) { j["pointLight"]["spotAngle"] = l.SpotAngle; j["pointLight"]["spotBlend"] = l.SpotBlend; }
            if (l.Cookie && res.TextureName) {
                j["pointLight"]["cookie"] = res.TextureName(l.Cookie);
                if (l.CookieColumns > 1 || l.CookieRows > 1) j["pointLight"]["cookieGrid"] = { l.CookieColumns, l.CookieRows };
                if (l.CookieFps > 0.0f) j["pointLight"]["cookieFps"] = l.CookieFps;
                if (l.CookieFrame != 0) j["pointLight"]["cookieFrame"] = l.CookieFrame;
            }
            if (l.Profile && res.TextureName) j["pointLight"]["profile"] = res.TextureName(l.Profile);
        }
        if (e.Has<DirectionalLightComponent>()) {
            auto& d = e.Get<DirectionalLightComponent>();
            j["directionalLight"] = { { "color", d.Color },{ "intensity", d.Intensity },{ "castShadows", d.CastShadows } };
        }
        if (e.Has<SpinComponent>())
            j["spin"] = { { "speed", e.Get<SpinComponent>().Speed } };
        if (e.Has<OrbitComponent>()) {
            auto& o = e.Get<OrbitComponent>();
            j["orbit"] = { { "center", o.Center },{ "radius", o.Radius },{ "height", o.Height },
                           { "speed", o.Speed },{ "angle", o.Angle } };
        }
        if (e.Has<RigidBodyComponent>()) {
            auto& rb = e.Get<RigidBodyComponent>();
            j["rigidBody"] = { { "type", (int)rb.Type },{ "shape", (int)rb.Shape },{ "size", rb.Size },
                               { "center", rb.Center },{ "mass", rb.Mass },
                               { "friction", rb.Friction },{ "restitution", rb.Restitution },
                               { "trigger", rb.IsTrigger } };
            if (rb.LockRotation) j["rigidBody"]["lockRotation"] = true;     // only when set (no new prefab overrides)
            if (rb.NavObstacle) j["rigidBody"]["navObstacle"] = true;
            if (rb.IsTrigger && rb.DetectKinematic) j["rigidBody"]["detectKinematic"] = true;
            if (rb.IsTrigger && rb.DetectStatic) j["rigidBody"]["detectStatic"] = true;
            if (rb.Buoyancy != RigidBodyComponent{}.Buoyancy) j["rigidBody"]["buoyancy"] = rb.Buoyancy;
        }
        if (e.Has<CharacterControllerComponent>()) {
            const auto& c = e.Get<CharacterControllerComponent>();
            j["character"] = { { "radius", c.Radius },{ "height", c.Height },{ "center", c.Center },
                               { "maxSlope", c.MaxSlope },{ "stepHeight", c.StepHeight },{ "stickDown", c.StickDown },
                               { "mass", c.Mass },{ "pushStrength", c.PushStrength },{ "gravityScale", c.GravityScale } };
            if (!c.Pushable) j["character"]["pushable"] = false;           // only when off (no new prefab overrides)
            if (c.Avoid) j["character"]["avoid"] = true;
            if (c.AvoidPriority != 0.5f) j["character"]["avoidPriority"] = c.AvoidPriority;
            if (c.AvoidHorizon != 1.5f) j["character"]["avoidHorizon"] = c.AvoidHorizon;
            if (c.AvoidYield != 1.0f) j["character"]["avoidYield"] = c.AvoidYield;
            if (!c.Swim) j["character"]["swim"] = false;
            if (c.SwimDepth != 1.3f) j["character"]["swimDepth"] = c.SwimDepth;
            if (c.SwimSpeed != 0.6f) j["character"]["swimSpeed"] = c.SwimSpeed;
        }
        if (e.Has<ColliderComponent>()) {
            auto& c = e.Get<ColliderComponent>();
            j["collider"] = { { "shape", (int)c.Shape },{ "size", c.Size },{ "center", c.Center } };
        }
        if (e.Has<ParticleEmitterComponent>()) {
            auto& p = e.Get<ParticleEmitterComponent>();
            j["particles"] = {
                { "emitting", p.Emitting },{ "rate", p.Rate },{ "burst", p.Burst },{ "maxParticles", p.MaxParticles },
                { "lifetime", p.Lifetime },{ "speed", p.Speed },{ "direction", p.Direction },{ "spread", p.Spread },
                { "shape", (int)p.Shape },{ "shapeSize", p.ShapeSize },{ "gravityScale", p.GravityScale },{ "drag", p.Drag },
                { "size", p.Size },{ "endSize", p.EndSize },{ "startColor", p.StartColor },{ "endColor", p.EndColor },
                { "emission", p.Emission },{ "spinSpeed", p.SpinSpeed },
                { "texture", res.TextureName ? res.TextureName(p.Texture) : std::string() },
                { "additive", p.Additive },{ "worldSpace", p.WorldSpace },{ "destroyWhenDone", p.DestroyWhenDone } };
            // Only when not the default, so existing emitters keep their JSON (no prefab overrides appear)
            if (p.Softness != ParticleEmitterComponent{}.Softness) j["particles"]["softness"] = p.Softness;
            if (p.FadeIn > 0.0f) j["particles"]["fadeIn"] = p.FadeIn;
            if (p.Sheet != glm::ivec2(1)) j["particles"]["sheet"] = { p.Sheet.x, p.Sheet.y };
            // one number when every particle plays at the same pace, else [min, max]
            if (p.SheetFps.x == p.SheetFps.y) { if (p.SheetFps.x > 0.0f) j["particles"]["sheetFps"] = p.SheetFps.x; }
            else j["particles"]["sheetFps"] = p.SheetFps;
            const ParticleEmitterComponent dp;
            if (p.Gpu) j["particles"]["gpu"] = true;
            if (p.Turbulence != 0.0f) { j["particles"]["turbulence"] = p.Turbulence; j["particles"]["turbulenceScale"] = p.TurbulenceScale; }
            if (p.Stretch > 0.0f) j["particles"]["stretch"] = p.Stretch;
            if (p.Collide) j["particles"]["collide"] = true;
            if (p.Bounce != dp.Bounce) j["particles"]["bounce"] = p.Bounce;
            if (p.Lit > 0.0f) j["particles"]["lit"] = p.Lit;
            if (!p.GpuSort) j["particles"]["gpuSort"] = false;
            if (p.PerPixel) j["particles"]["perPixel"] = true;
            if (p.CastShadows) j["particles"]["castShadows"] = true;
            if (p.ShadowDensity != 1.0f) j["particles"]["shadowDensity"] = p.ShadowDensity;
        }
        if (e.Has<TrailComponent>()) {
            const auto& t = e.Get<TrailComponent>();
            const TrailComponent d;
            json jt = { { "time", t.Time }, { "width", t.Width }, { "endWidth", t.EndWidth }, { "startColor", t.StartColor },
                        { "endColor", t.EndColor } };
            if (t.Emission != d.Emission) jt["emission"] = t.Emission;
            if (t.MinDistance != d.MinDistance) jt["minDistance"] = t.MinDistance;
            if (t.Texture && res.TextureName) jt["texture"] = res.TextureName(t.Texture);
            if (!t.Additive) jt["additive"] = false;
            if (t.Align == TrailAlign::Local) jt["align"] = "local";
            if (!t.Emitting) jt["emitting"] = false;
            j["trail"] = jt;
        }
        if (e.Has<FoliageComponent>()) {
            auto& f = e.Get<FoliageComponent>();
            j["foliage"] = {
                { "size", f.Size },{ "density", f.Density },{ "seed", f.Seed },{ "height", f.Height },
                { "heightVariation", f.HeightVariation },{ "width", f.Width },{ "baseColor", f.BaseColor },
                { "tipColor", f.TipColor },{ "dryColor", f.DryColor },{ "dryAmount", f.DryAmount },
                { "flowerAmount", f.FlowerAmount },{ "roughness", f.Roughness },{ "windStrength", f.WindStrength },
                { "windSpeed", f.WindSpeed },{ "windDirection", f.WindDirection },{ "interaction", f.Interaction },
                { "recovery", f.Recovery },{ "drawDistance", f.DrawDistance },{ "avoidStatic", f.AvoidStatic } };
            // Only when not the default, so existing fields keep their JSON (no prefab overrides appear)
            if (!f.FollowTerrain) j["foliage"]["followTerrain"] = false;
            if (f.TerrainLayer >= 0) j["foliage"]["terrainLayer"] = f.TerrainLayer;
            if (f.GroundShade != 0.6f) j["foliage"]["groundShade"] = f.GroundShade;
        }
        if (e.Has<GrassBlockerComponent>()) {
            auto& b = e.Get<GrassBlockerComponent>();
            static const char* kShapes[] = { "box", "circle", "capsule" };
            j["grassBlocker"] = { { "shape", kShapes[std::clamp((int)b.Shape, 0, 2)] },{ "size", b.Size },{ "softness", b.Softness } };
        }
        if (e.Has<JointComponent>()) {
            auto& jc = e.Get<JointComponent>();
            static const char* kTypes[] = { "fixed", "point", "hinge", "slider", "distance", "six_axis" };
            static const char* kMotors[] = { "off", "velocity", "position" };
            json jj = { { "type", kTypes[std::clamp((int)jc.Type, 0, 5)] },{ "anchor", jc.Anchor },{ "axis", jc.Axis } };
            if (jc.Type == JointType::SixAxis) {        // [mode, min, max] per axis: move x y z, turn x y z
                static const char* kModes[] = { "locked", "limited", "free" };
                json axes = json::array();
                for (int i = 0; i < 6; i++) {
                    const int m = std::clamp((int)jc.SixMode[i], 0, 2);
                    if (jc.SixMode[i] == JointAxisMode::Limited) axes.push_back({ kModes[m], jc.SixMin[i], jc.SixMax[i] });
                    else axes.push_back({ kModes[m] });
                }
                jj["axes"] = axes;
            }
            if (jc.ConnectedID) jj["connected"] = jc.ConnectedID;
            if (jc.ConnectedAnchor != glm::vec3(0.0f)) jj["connectedAnchor"] = jc.ConnectedAnchor;
            if (jc.Limits) jj["limits"] = { jc.LimitMin, jc.LimitMax };
            if (jc.Motor != JointMotor::Off)
                jj["motor"] = { { "mode", kMotors[std::clamp((int)jc.Motor, 0, 2)] },{ "target", jc.MotorTarget },{ "force", jc.MotorForce } };
            if (jc.Friction > 0.0f) jj["friction"] = jc.Friction;
            if (jc.Spring > 0.0f) { jj["spring"] = jc.Spring; jj["damping"] = jc.Damping; }
            if (jc.BreakForce > 0.0f) jj["breakForce"] = jc.BreakForce;
            if (jc.CollideConnected) jj["collideConnected"] = true;
            if (jc.Broken) jj["broken"] = true;
            j["joint"] = jj;
        }
        if (e.Has<RagdollComponent>()) {
            const auto& rc = e.Get<RagdollComponent>();
            const RagdollComponent def;
            const RagdollPart defPart;
            json parts = json::array();
            for (const auto& p : rc.Parts) {
                json jp = { { "bone", p.Bone },{ "radius", p.Radius },{ "mass", p.Mass } };
                if (p.Shape != RagdollShape::Capsule) jp["shape"] = RagdollShapeName(p.Shape);
                if (p.Length > 0.0f) jp["length"] = p.Length;
                if (p.SwingLimit != defPart.SwingLimit) jp["swing"] = p.SwingLimit;
                if (p.TwistMin != defPart.TwistMin || p.TwistMax != defPart.TwistMax) jp["twist"] = { p.TwistMin, p.TwistMax };
                if (p.Strength != defPart.Strength) jp["strength"] = p.Strength;
                parts.push_back(jp);
            }
            json jr = { { "mass", rc.Mass },{ "parts", parts } };
            if (rc.Friction != def.Friction) jr["friction"] = rc.Friction;
            if (rc.JointFriction != def.JointFriction) jr["jointFriction"] = rc.JointFriction;
            if (rc.BlendOut != def.BlendOut) jr["blendOut"] = rc.BlendOut;
            if (rc.Hitboxes) jr["hitboxes"] = true;
            if (rc.Active) jr["active"] = true;
            if (rc.Motor != def.Motor) jr["motor"] = rc.Motor;
            if (rc.MotorFrequency != def.MotorFrequency) jr["motorFrequency"] = rc.MotorFrequency;
            if (rc.Hold != def.Hold) jr["hold"] = rc.Hold;
            if (rc.Balance != def.Balance) jr["balance"] = rc.Balance;
            if (rc.BalanceLimit != def.BalanceLimit) jr["balanceLimit"] = rc.BalanceLimit;
            if (rc.Stepping) jr["stepping"] = true;
            if (rc.StepTrigger != def.StepTrigger) jr["stepTrigger"] = rc.StepTrigger;
            if (rc.StepLength != def.StepLength) jr["stepLength"] = rc.StepLength;
            if (rc.StepTime != def.StepTime) jr["stepTime"] = rc.StepTime;
            if (rc.StepHeight != def.StepHeight) jr["stepHeight"] = rc.StepHeight;
            if (rc.Buoyancy != def.Buoyancy) jr["buoyancy"] = rc.Buoyancy;
            j["ragdoll"] = jr;
        }
        if (e.Has<ReflectionProbeComponent>()) {
            auto& p = e.Get<ReflectionProbeComponent>();
            j["reflectionProbe"] = { { "size", p.Size },{ "blendDistance", p.BlendDistance },{ "boxProjection", p.BoxProjection },
                                     { "intensity", p.Intensity },{ "diffuse", p.Diffuse } };
            if (p.Realtime) j["reflectionProbe"]["realtime"] = true;
            if (p.FacesPerFrame != 1) j["reflectionProbe"]["facesPerFrame"] = p.FacesPerFrame;
            if (p.Interval != 0.0f) j["reflectionProbe"]["interval"] = p.Interval;
        }
        if (e.Has<LightProbeVolumeComponent>()) {
            const auto& v = e.Get<LightProbeVolumeComponent>();
            j["lightVolume"] = { { "size", v.Size },{ "spacing", v.Spacing },{ "blendDistance", v.BlendDistance },{ "intensity", v.Intensity } };
            if (v.Validity != 0.25f) j["lightVolume"]["validity"] = v.Validity;
            if (!v.IgnoreMoving) j["lightVolume"]["ignoreMoving"] = false;
        }
        if (e.Has<VehicleComponent>()) {
            const auto& v = e.Get<VehicleComponent>();
            const VehicleComponent dv;
            const VehicleWheel dw;
            json wheels = json::array();
            for (const auto& w : v.Wheels) {
                json jw = { { "position", w.Position },{ "radius", w.Radius },{ "width", w.Width },
                            { "suspension", { w.SuspensionMin, w.SuspensionMax } } };
                if (w.Visual) jw["visual"] = w.Visual;
                if (w.SuspensionFrequency != dw.SuspensionFrequency) jw["frequency"] = w.SuspensionFrequency;
                if (w.SuspensionDamping != dw.SuspensionDamping) jw["damping"] = w.SuspensionDamping;
                if (w.Steer) jw["steer"] = true;
                if (!w.Drive) jw["drive"] = false;
                if (w.Handbrake) jw["handbrake"] = true;
                wheels.push_back(jw);
            }
            json jv = { { "wheels", wheels } };
            auto opt = [&](const char* k, float a, float b) { if (a != b) jv[k] = a; };
            opt("maxSteer", v.MaxSteer, dv.MaxSteer);
            opt("engineTorque", v.EngineTorque, dv.EngineTorque);
            opt("maxRpm", v.MaxRpm, dv.MaxRpm);
            opt("brakeTorque", v.BrakeTorque, dv.BrakeTorque);
            opt("handbrakeTorque", v.HandbrakeTorque, dv.HandbrakeTorque);
            opt("grip", v.Grip, dv.Grip);
            opt("antiRoll", v.AntiRoll, dv.AntiRoll);
            opt("maxTilt", v.MaxTilt, dv.MaxTilt);
            if (!v.EngineSound.empty()) jv["engineSound"] = v.EngineSound;
            if (!v.SkidSound.empty()) jv["skidSound"] = v.SkidSound;
            opt("engineVolume", v.EngineVolume, dv.EngineVolume);
            opt("idlePitch", v.IdlePitch, dv.IdlePitch);
            opt("maxPitch", v.MaxPitch, dv.MaxPitch);
            opt("skidVolume", v.SkidVolume, dv.SkidVolume);
            j["vehicle"] = jv;
        }
        if (e.Has<ClothComponent>()) {
            const auto& c = e.Get<ClothComponent>();
            const ClothComponent d;
            json jc = json::object();
            jc["shape"] = ClothShapeName(c.Shape);
            jc["size"] = { c.Size.x, c.Size.y };
            auto opt = [&](const char* key, float v, float dv) { if (v != dv) jc[key] = v; };
            if (c.Segments != d.Segments) jc["segments"] = c.Segments;
            opt("mass", c.Mass, d.Mass); opt("stiffness", c.Stiffness, d.Stiffness); opt("bend", c.Bend, d.Bend);
            opt("damping", c.Damping, d.Damping); opt("friction", c.Friction, d.Friction); opt("pressure", c.Pressure, d.Pressure);
            opt("thickness", c.Thickness, d.Thickness); opt("wind", c.Wind, d.Wind); opt("gravityScale", c.GravityScale, d.GravityScale);
            if (c.Pin != d.Pin) jc["pin"] = ClothPinName(c.Pin);
            opt("tear", c.Tear, d.Tear);
            opt("buoyancy", c.Buoyancy, d.Buoyancy);
            j["cloth"] = jc;
        }
        if (e.Has<BehaviorTreeComponent>()) {
            auto& b = e.Get<BehaviorTreeComponent>();
            json jb = { { "tree", b.Path } };
            if (!b.Enabled) jb["enabled"] = false;
            j["behavior"] = jb;
        }
        if (e.Has<LevelStreamComponent>()) {
            auto& l = e.Get<LevelStreamComponent>();
            json jl = { { "scene", l.Scene }, { "size", l.Size }, { "load", l.LoadDistance }, { "unload", l.UnloadDistance } };
            if (!l.Auto) jl["auto"] = false;
            j["levelStream"] = jl;
        }
        if (e.Has<LipSyncComponent>()) {
            const auto& l = e.Get<LipSyncComponent>();
            const LipSyncComponent d;
            json jl = json::object();
            if (!l.Source.empty()) jl["source"] = l.Source;
            if (l.Strength != d.Strength) jl["strength"] = l.Strength;
            if (l.Smoothing != d.Smoothing) jl["smoothing"] = l.Smoothing;
            if (!l.Auto) jl["auto"] = false;
            if (!l.Visemes.empty()) {
                json jv = json::object();
                for (const auto& v : l.Visemes) {
                    json shapes = json::object();
                    for (const auto& [name, w] : v.Shapes) shapes[name] = w;
                    jv[std::string(1, v.Viseme)] = shapes;
                }
                jl["visemes"] = jv;
            }
            j["lipSync"] = jl;
        }
        if (e.Has<ReverbZoneComponent>()) {
            auto& r = e.Get<ReverbZoneComponent>();
            json jr = { { "size", r.Size }, { "blend", r.BlendDistance }, { "wet", r.Wet }, { "room", r.Room }, { "damping", r.Damping } };
            if (r.EchoWet > 0.0f) jr["echo"] = { r.EchoWet, r.EchoDelay, r.EchoDecay };
            j["reverbZone"] = jr;
        }
        if (e.Has<PerceptionComponent>()) {
            const auto& p = e.Get<PerceptionComponent>();
            const PerceptionComponent d;
            json jp = json::object();
            if (!p.Team.empty()) jp["team"] = p.Team;
            if (!p.Enabled) jp["enabled"] = false;
            if (!p.Sight) jp["sight"] = false;
            if (!p.Hearing) jp["hearing"] = false;
            auto opt = [&](const char* key, float v, float dv) { if (v != dv) jp[key] = v; };
            opt("sightRange", p.SightRange, d.SightRange); opt("sightAngle", p.SightAngle, d.SightAngle);
            opt("nearRange", p.NearRange, d.NearRange); opt("eyeHeight", p.EyeHeight, d.EyeHeight);
            opt("targetHeight", p.TargetHeight, d.TargetHeight); opt("notice", p.Notice, d.Notice);
            opt("hearingScale", p.HearingScale, d.HearingScale); opt("memory", p.Memory, d.Memory);
            j["perception"] = jp;
        }
        if (e.Has<WaterComponent>()) {
            const auto& w = e.Get<WaterComponent>();
            const WaterComponent d;
            json jw = { { "size", { w.Size.x, w.Size.y } }, { "depth", w.Depth } };
            auto opt = [&](const char* key, float v, float dv) { if (v != dv) jw[key] = v; };
            opt("density", w.Density, d.Density); opt("drag", w.Drag, d.Drag); opt("angularDrag", w.AngularDrag, d.AngularDrag);
            if (w.Current != d.Current) jw["current"] = w.Current;
            if (!w.FollowMaterial) jw["followMaterial"] = false;
            if (w.WaveDirection != d.WaveDirection) jw["waveDirection"] = { w.WaveDirection.x, w.WaveDirection.y };
            opt("wavelength", w.Wavelength, d.Wavelength); opt("waveHeight", w.WaveHeight, d.WaveHeight); opt("waveSpeed", w.WaveSpeed, d.WaveSpeed);
            opt("caustics", w.Caustics, d.Caustics); opt("causticSize", w.CausticSize, d.CausticSize); opt("causticSpeed", w.CausticSpeed, d.CausticSpeed);
            if (!w.Splashes) jw["splashes"] = false;
            opt("splashSpeed", w.SplashSpeed, d.SplashSpeed);
            if (!w.SplashSound.empty()) jw["splashSound"] = w.SplashSound;
            j["water"] = jw;
        }
        if (e.Has<FractureComponent>()) {
            const auto& f = e.Get<FractureComponent>();
            const FractureComponent d;
            json jf = json::object();
            auto opt = [&](const char* key, float v, float dv) { if (v != dv) jf[key] = v; };
            if (!f.Enabled) jf["enabled"] = false;
            if (f.Pieces != d.Pieces) jf["pieces"] = f.Pieces;
            if (f.Seed != d.Seed) jf["seed"] = f.Seed;
            opt("strength", f.Strength, d.Strength); opt("concentrate", f.Concentrate, d.Concentrate);
            opt("spread", f.Spread, d.Spread); opt("density", f.Density, d.Density);
            opt("pieceLifetime", f.PieceLifetime, d.PieceLifetime); opt("fadeTime", f.FadeTime, d.FadeTime);
            if (f.Depth != d.Depth) jf["depth"] = f.Depth;
            if (!f.InnerMaterial.empty()) jf["innerMaterial"] = f.InnerMaterial;
            opt("innerScale", f.InnerScale, d.InnerScale);
            if (!f.Sound.empty()) jf["sound"] = f.Sound;
            if (!f.Dust) jf["dust"] = false;
            j["fracture"] = jf;
        }
        if (e.Has<MotionMatchingComponent>()) {
            const auto& m = e.Get<MotionMatchingComponent>();
            const MotionMatchingComponent d;
            json jm = json::object();
            auto opt = [&](const char* key, float v, float dv) { if (v != dv) jm[key] = v; };
            if (!m.Enabled) jm["enabled"] = false;
            if (!m.Clips.empty()) jm["clips"] = m.Clips;
            if (!m.Bones.empty()) jm["bones"] = m.Bones;
            if (!m.ClipSpeeds.empty()) {
                json sp = json::object();
                for (const auto& [n, v] : m.ClipSpeeds) sp[n] = v;
                jm["clipSpeeds"] = sp;
            }
            opt("searchInterval", m.SearchInterval, d.SearchInterval); opt("blendTime", m.BlendTime, d.BlendTime);
            opt("poseWeight", m.PoseWeight, d.PoseWeight); opt("velocityWeight", m.VelocityWeight, d.VelocityWeight);
            opt("trajectoryWeight", m.TrajectoryWeight, d.TrajectoryWeight); opt("facingWeight", m.FacingWeight, d.FacingWeight);
            opt("responseTime", m.ResponseTime, d.ResponseTime); opt("turnSpeed", m.TurnSpeed, d.TurnSpeed);
            if (!m.FollowCharacter) jm["followCharacter"] = false;
            if (!m.Turn) jm["turn"] = false;
            j["motionMatching"] = jm;
        }
        if (e.Has<SplineComponent>()) {
            const auto& s = e.Get<SplineComponent>();
            json js = { { "points", s.Points } };
            if (s.Closed) js["closed"] = true;
            j["spline"] = js;
        }
        if (e.Has<RoadComponent>()) {
            const auto& r = e.Get<RoadComponent>();
            const RoadComponent d;
            json jr = { { "kind", RoadKindName(r.Kind) }, { "width", r.Width } };
            auto opt = [&](const char* key, float v, float dv) { if (v != dv) jr[key] = v; };
            opt("lift", r.Lift, d.Lift); opt("step", r.Step, d.Step); opt("uvLength", r.UVLength, d.UVLength);
            opt("falloff", r.Falloff, d.Falloff); opt("depth", r.Depth, d.Depth); opt("flow", r.Flow, d.Flow);
            if (!r.Conform) jr["conform"] = false;
            j["road"] = jr;
        }
        if (e.Has<NavLinkComponent>()) {
            auto& n = e.Get<NavLinkComponent>();
            json jn = { { "end", n.End }, { "kind", n.Kind } };
            if (!n.Bidirectional) jn["bidirectional"] = false;
            if (n.Cost > 0.0f) jn["cost"] = n.Cost;
            if (!n.Enabled) jn["enabled"] = false;
            if (n.Door) {
                jn["door"] = true;
                if (n.AutoOpen) jn["autoOpen"] = true;
                if (n.OpenDelay != 0.5f) jn["openDelay"] = n.OpenDelay;
                if (n.HoldOpen != 2.0f) jn["holdOpen"] = n.HoldOpen;
            }
            j["navLink"] = jn;
        }
        if (e.Has<NetworkComponent>()) {
            const auto& n = e.Get<NetworkComponent>();
            json jn = json::object();
            if (!n.Sync) jn["sync"] = false;
            if (n.Delay != 0.1f) jn["delay"] = n.Delay;
            if (n.Predict > 0.0f) jn["predict"] = n.Predict;
            if (n.Smooth != 0.1f) jn["smooth"] = n.Smooth;
            if (n.HostMoves) jn["authority"] = "host";
            j["network"] = jn;
        }
        if (e.Has<MapMarkerComponent>()) {
            const auto& m = e.Get<MapMarkerComponent>();
            json jm = { { "icon", m.Icon }, { "color", m.Color } };
            if (!m.Label.empty()) jm["label"] = m.Label;
            if (m.Size != 1.0f) jm["size"] = m.Size;
            if (!m.World) jm["world"] = false;
            if (!m.Map) jm["map"] = false;
            if (m.Height != 2.0f) jm["height"] = m.Height;
            if (m.Range > 0.0f) jm["range"] = m.Range;
            if (m.Edge) jm["edge"] = true;
            if (!m.Visible) jm["visible"] = false;
            j["mapMarker"] = jm;
        }
        if (e.Has<DecalComponent>()) {
            auto& d = e.Get<DecalComponent>();
            static const char* kShapes[] = { "circle", "square", "texture" };
            json jd = { { "size", d.Size }, { "shape", kShapes[std::clamp((int)d.Shape, 0, 2)] }, { "color", d.Color }, { "alpha", d.Alpha } };
            if (d.Texture && res.TextureName) jd["texture"] = res.TextureName(d.Texture);
            if (d.Thickness != 0.0f) jd["thickness"] = d.Thickness;
            if (d.Fill != 0.0f) jd["fill"] = d.Fill;
            if (d.Softness != 0.04f) jd["softness"] = d.Softness;
            if (d.Emission != 1.0f) jd["emission"] = d.Emission;
            if (d.NormalMap && res.TextureName) jd["normalMap"] = res.TextureName(d.NormalMap);
            if (d.NormalStrength != 1.0f) jd["normalStrength"] = d.NormalStrength;
            if (d.OnGlass) jd["glass"] = true;
            if (!d.Visible) jd["visible"] = false;
            j["decal"] = jd;
        }
        if (e.Has<NpcComponent>()) {
            auto& n = e.Get<NpcComponent>();
            json jn = { { "id", n.Id } };
            if (n.Ready) {               // alive in a running game: its own state (save games keep it)
                json inv = json::array(), fx = json::array();
                for (const auto& it : n.Inventory)
                    inv.push_back({ { "item", it.Item },{ "count", it.Count },{ "equipped", it.Equipped },{ "drop", it.Drop } });
                for (const auto& ef : n.Effects)
                    fx.push_back({ { "stat", ef.Stat },{ "source", ef.Source },{ "amount", ef.Amount },{ "remaining", ef.Remaining },{ "overTime", ef.OverTime } });
                json stats = json::object();
                for (const auto& [k, v] : n.Stats) stats[k] = v;
                jn["state"] = { { "dead", n.Dead },{ "stats", stats },{ "inventory", inv },{ "effects", fx } };
            }
            j["npc"] = jn;
        }
        if (e.Has<PickupComponent>()) {
            auto& p = e.Get<PickupComponent>();
            j["pickup"] = { { "item", p.Item },{ "count", p.Count } };
        }
        if (e.Has<TerrainComponent>()) {
            auto& t = e.Get<TerrainComponent>();
            json layers = json::array();
            for (const auto& L : t.Layers) {
                json jl = { { "texture", res.TextureName ? res.TextureName(L.Texture) : std::string() },
                            { "color", L.Color },{ "tiling", L.Tiling },{ "roughness", L.Roughness },
                            { "variation", L.Variation } };
                if (!L.NormalMap.empty()) jl["normalMap"] = L.NormalMap;
                if (!L.RoughnessMap.empty()) jl["roughnessMap"] = L.RoughnessMap;
                if (!L.HeightMap.empty()) jl["heightMap"] = L.HeightMap;
                if (L.NormalStrength != 1.0f) jl["normalStrength"] = L.NormalStrength;
                if (L.NormalFlipY) jl["normalFlipY"] = true;
                if (!L.LayerMaterial.Path.empty()) jl["material"] = L.LayerMaterial.Path;
                layers.push_back(jl);
            }
            j["terrain"] = { { "size", t.Size },{ "data", t.DataPath },{ "layers", layers },{ "blend", t.Blend },
                             { "castShadows", t.CastShadows },
                             { "resolution", t.Data ? t.Data->Resolution() : 129u } };
            // The contents' hash: the heights and paint are in their own file, but an edit must still show up as a
            // change (undo history, save-game diffs). Ignored when reading.
            if (t.Data) {
                char hex[17];
                std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)t.Data->Hash());
                j["terrain"]["dataHash"] = hex;
            }
        }
        if (e.Has<AnimatorComponent>()) {
            auto& a = e.Get<AnimatorComponent>();
            j["animator"] = { { "clip", a.Clip },{ "speed", a.Speed },{ "loop", a.Loop },{ "playing", a.Playing },
                              { "blendTime", a.BlendTime } };
            if (!a.Graph.empty()) j["animator"]["graph"] = a.Graph;      // only when set (no new prefab overrides)
            // Only when present, so animators without them keep their old JSON (no prefab overrides appear)
            if (!a.Layers.empty()) {
                json layers = json::array();
                for (const auto& L : a.Layers)
                    layers.push_back({ { "clip", L.Clip },{ "mask", L.Mask },{ "weight", L.Weight },{ "speed", L.Speed },{ "loop", L.Loop },
                                       { "additive", L.Additive } });
                j["animator"]["layers"] = layers;
            }
            if (!a.IK.empty()) {
                json iks = json::array();
                for (const auto& ik : a.IK)
                    iks.push_back({ { "type", ik.Type == IKType::Limb ? "limb" : ik.Type == IKType::Chain ? "chain" : "look" },{ "bone", ik.Bone },
                                    { "targetId", ik.TargetID },{ "target", ik.Target },{ "weight", ik.Weight },
                                    { "maxAngle", ik.MaxAngle },{ "chain", ik.Chain },{ "pole", ik.Pole } });
                j["animator"]["ik"] = iks;
            }
            if (a.Feet.Enabled || !a.Feet.Feet.empty()) {      // whole, only when used
                const FootPlacement& f = a.Feet;
                json feet = json::array();
                for (const auto& leg : f.Feet) feet.push_back(leg.Bone);
                j["animator"]["feet"] = { { "enabled", f.Enabled },{ "bones", feet },{ "pelvis", f.Pelvis },{ "weight", f.Weight },
                    { "rayUp", f.RayUp },{ "rayDown", f.RayDown },{ "maxPelvisDrop", f.MaxPelvisDrop },
                    { "alignSlope", f.AlignSlope },{ "maxSlope", f.MaxSlope },{ "smoothing", f.Smoothing } };
                if (f.BodyPitch != 0.0f) j["animator"]["feet"]["bodyPitch"] = f.BodyPitch;   // only when used
                if (f.BodyRoll != 0.0f) j["animator"]["feet"]["bodyRoll"] = f.BodyRoll;
                if (f.MaxBodyTilt != 25.0f) j["animator"]["feet"]["maxBodyTilt"] = f.MaxBodyTilt;
                if (f.ToeContact) j["animator"]["feet"]["toeContact"] = true;
            }
            if (a.RootMotion || !a.RootBone.empty()) {
                j["animator"]["rootMotion"] = a.RootMotion;
                j["animator"]["rootBone"] = a.RootBone;
            }
            if (!a.Events.empty()) {
                json events = json::array();
                for (const auto& ev : a.Events) events.push_back({ { "clip", ev.Clip },{ "time", ev.Time },{ "name", ev.Name } });
                j["animator"]["events"] = events;
            }
        }
        if (e.Has<ScriptComponent>())
            j["script"] = { { "path", e.Get<ScriptComponent>().Path } };
        if (e.Has<CameraComponent>()) {
            auto& c = e.Get<CameraComponent>();
            j["camera"] = { { "fov", c.FOV },{ "near", c.Near },{ "far", c.Far },{ "primary", c.Primary } };
            if (c.SmallObjects > 0.0f) j["camera"]["smallObjects"] = c.SmallObjects;     // only when set (no new prefab overrides)
            if (c.GrassDistance != 1.0f) j["camera"]["grassDistance"] = c.GrassDistance;
        }
        if (e.Has<AudioSourceComponent>()) {
            auto& a = e.Get<AudioSourceComponent>();
            j["audio"] = { { "clip", a.Clip },{ "volume", a.Volume },{ "pitch", a.Pitch },{ "loop", a.Loop },
                           { "playOnStart", a.PlayOnStart },{ "spatial", a.Spatial },
                           { "minDistance", a.MinDistance },{ "maxDistance", a.MaxDistance } };
            if (a.Bus != AudioBus::SFX) j["audio"]["bus"] = AudioBusName(a.Bus);   // only when set (no new prefab overrides)
            if (a.Occlusion != 1.0f) j["audio"]["occlusion"] = a.Occlusion;
            if (a.Reverb != 1.0f) j["audio"]["reverb"] = a.Reverb;
            if (!a.Around) j["audio"]["around"] = false;
        }
        return j;
    }

    // Files from before material files kept the look on the Mesh Renderer (texture, color, metallic, roughness, emissive,
    // unlit, specular). A look that isn't the default becomes a material file (ResourceRegistry::MaterialForLook: one
    // per distinct look, shared, named after the first object that had it) in the part slots still empty. On a model
    // using its own materials the colour was a tint: it becomes a colour override (the same when the file's colour is
    // white, as usual for textured models).
    static void MigrateOldLook(const json& jm, Entity e, MeshRendererComponent& mr, const ResourceRegistry& res) {
        static const char* kOld[] = { "texture", "color", "metallic", "roughness", "emissive", "unlit", "specular" };
        if (std::none_of(std::begin(kOld), std::end(kOld), [&](const char* k) { return jm.contains(k); })) return;
        MaterialDesc d;
        if (auto it = jm.find("color"); it != jm.end() && it->is_array()) d.Color = it->get<glm::vec3>();
        d.Metallic = std::clamp(jm.value("metallic", 0.0f), 0.0f, 1.0f);
        d.Roughness = std::clamp(jm.value("roughness", 0.5f), 0.0f, 1.0f);
        if (auto it = jm.find("emissive"); it != jm.end() && it->is_array()) d.Emissive = it->get<glm::vec3>();
        d.Unlit = jm.value("unlit", false);
        d.Specular = std::clamp(jm.value("specular", 1.0f), 0.0f, 1.0f);
        std::string tex = jm.value("texture", std::string());
        if (tex.rfind("texture:", 0) == 0) tex = tex.substr(8);
        d.AlbedoMap = tex;                                // "checker" is the built-in checker map
        if (mr.UseModelMaterials) {
            if (d.Color != glm::vec3(1.0f)) mr.Overrides.Color = d.Color;
            return;
        }
        const MaterialDesc def;
        if (MaterialDescToJson(d, &def).empty() || !res.MaterialForLook || !res.LoadMaterial) return;   // the default look
        const std::string name = e.Has<TagComponent>() ? e.Get<TagComponent>().Tag : std::string();
        const std::string path = res.MaterialForLook(name, d);
        if (path.empty()) return;
        MaterialSlot slot;
        slot.Path = path;
        slot.Asset = res.LoadMaterial(path);
        const size_t parts = mr.Geometry ? std::max<size_t>(mr.Geometry->SubmeshCount(), 1) : 1;
        if (mr.Materials.size() < parts) mr.Materials.resize(parts);
        for (MaterialSlot& s : mr.Materials) if (s.Path.empty()) s = slot;
    }

    void ComponentsFromJson(const json& j, Entity e, const ResourceRegistry& res) {
        // Lights used to carry a glowing cube as their marker (an unlit "cube" Mesh Renderer, scaled small). The editor
        // draws gizmos for them now and nothing about a light is rendered: that old marker (and the scale, which only
        // shaped it) is dropped. Any other mesh on a light is kept.
        const bool lightMarker = j.contains("meshRenderer") && (j.contains("pointLight") || j.contains("directionalLight")) &&
            j["meshRenderer"].value("unlit", false) && j["meshRenderer"].value("geometry", std::string()) == "cube";
        if (lightMarker && e.Has<TransformComponent>()) {
            e.Get<TransformComponent>().Scale = glm::vec3(1.0f);
            ENGINE_INFO("Removed the old marker cube from light {}: lights show as gizmos in the editor",
                        e.Has<TagComponent>() ? e.Get<TagComponent>().Tag : std::string());
        }
        if (j.contains("meshRenderer") && !lightMarker) {
            const auto& jm = j["meshRenderer"];
            MeshRendererComponent mr;
            if (res.FindGeometry) mr.Geometry = res.FindGeometry(jm.at("geometry").get<std::string>());
            mr.LocalOffset = jm.at("localOffset").get<glm::mat4>();
            mr.UseModelMaterials = jm.value("useModelMaterials", false);
            mr.Alpha = AlphaModeFromName(jm.value("alphaMode", std::string("opaque")));
            mr.Opacity = jm.value("opacity", 1.0f);
            mr.AlphaCutoff = jm.value("alphaCutoff", 0.5f);
            mr.CastShadows = jm.value("castShadows", true);
            mr.Static = jm.value("static", false);
            mr.Wind = jm.value("wind", 0.0f);
            mr.DoubleSided = jm.value("doubleSided", false);
            if (auto it = jm.find("overrides"); it != jm.end() && it->is_object()) {
                const json& o = *it;
                if (o.contains("color")) mr.Overrides.Color = o["color"].get<glm::vec3>();
                if (o.contains("emissive")) mr.Overrides.Emissive = o["emissive"].get<glm::vec3>();
                if (o.contains("metallic")) mr.Overrides.Metallic = o["metallic"].get<float>();
                if (o.contains("roughness")) mr.Overrides.Roughness = o["roughness"].get<float>();
            }
            mr.BlocksGrass = jm.value("blocksGrass", true);
            mr.GrassMargin = jm.value("grassMargin", 0.0f);
            if (auto it = jm.find("lods"); it != jm.end() && it->is_array()) {
                for (const auto& jl : *it) {
                    MeshLod l;
                    const std::string name = jl.value("geometry", std::string());
                    if (res.FindGeometry && !name.empty()) l.Geometry = res.FindGeometry(name);
                    l.Distance = std::max(jl.value("distance", l.Distance), 0.0f);
                    mr.Lods.push_back(std::move(l));
                }
                SortLods(mr);
            }
            mr.CullDistance = std::max(jm.value("cullDistance", 0.0f), 0.0f);
            mr.ImpostorDistance = std::max(jm.value("impostorDistance", 0.0f), 0.0f);
            mr.LightmapScale = std::max(jm.value("lightmapScale", 1.0f), 0.0f);
            mr.BlendShapes.clear();
            if (auto it = jm.find("blendShapes"); it != jm.end() && it->is_object())
                for (auto& [name, w] : it->items()) if (w.is_number()) mr.BlendShapes.emplace_back(name, w.get<float>());
            if (auto it = jm.find("materials"); it != jm.end() && it->is_array())
                for (const auto& jp : *it) {
                    MaterialSlot slot;
                    if (jp.is_string()) slot.Path = jp.get<std::string>();
                    if (!slot.Path.empty() && res.LoadMaterial) slot.Asset = res.LoadMaterial(slot.Path);
                    mr.Materials.push_back(std::move(slot));
                }
            MigrateOldLook(jm, e, mr, res);
            e.Add<MeshRendererComponent>(mr);
        }
        if (j.contains("pointLight")) {
            PointLightComponent l;
            l.Color = j["pointLight"].at("color").get<glm::vec3>();
            l.Intensity = j["pointLight"].at("intensity").get<float>();
            l.CastShadows = j["pointLight"].value("castShadows", true);
            l.Range = std::max(j["pointLight"].value("range", 0.0f), 0.0f);
            l.Radius = std::clamp(j["pointLight"].value("radius", 0.0f), 0.0f, 5.0f);
            l.ContactShadows = j["pointLight"].value("contactShadows", true);
            l.BakedShadows = j["pointLight"].value("bakedShadows", false);
            {
                const std::string shape = j["pointLight"].value("shape", std::string("sphere"));
                l.Shape = shape == "tube" ? LightShape::Tube : shape == "rect" ? LightShape::Rect : LightShape::Sphere;
                if (j["pointLight"].contains("size")) {
                    const auto& s = j["pointLight"]["size"];
                    l.Size = glm::vec2(std::clamp(s.at(0).get<float>(), 0.0f, 100.0f), std::clamp(s.at(1).get<float>(), 0.0f, 100.0f));
                }
            }
            l.SpotAngle = std::clamp(j["pointLight"].value("spotAngle", 0.0f), 0.0f, 179.0f);
            l.SpotBlend = std::clamp(j["pointLight"].value("spotBlend", 0.15f), 0.0f, 1.0f);
            if (res.FindTexture && j["pointLight"].contains("cookie")) l.Cookie = res.FindTexture(j["pointLight"].value("cookie", std::string()));
            if (res.FindTexture && j["pointLight"].contains("profile")) l.Profile = res.FindTexture(j["pointLight"].value("profile", std::string()));
            if (j["pointLight"].contains("cookieGrid")) {
                const auto& g = j["pointLight"]["cookieGrid"];
                l.CookieColumns = std::clamp(g.at(0).get<int>(), 1, 64);
                l.CookieRows = std::clamp(g.at(1).get<int>(), 1, 64);
            }
            l.CookieFps = std::clamp(j["pointLight"].value("cookieFps", 0.0f), 0.0f, 240.0f);
            l.CookieFrame = std::max(j["pointLight"].value("cookieFrame", 0), 0);
            e.Add<PointLightComponent>(l);
        }
        if (j.contains("directionalLight")) {
            const auto& jd = j["directionalLight"];
            DirectionalLightComponent d;
            d.Color = jd.at("color").get<glm::vec3>();
            d.Intensity = jd.at("intensity").get<float>();
            d.CastShadows = jd.value("castShadows", true);
            e.Add<DirectionalLightComponent>(d);
        }
        if (j.contains("spin"))
            e.Add<SpinComponent>().Speed = j["spin"].at("speed").get<glm::vec3>();
        if (j.contains("orbit")) {
            const auto& jo = j["orbit"];
            OrbitComponent o;
            o.Center = jo.at("center").get<glm::vec3>();
            o.Radius = jo.at("radius").get<float>();
            o.Height = jo.at("height").get<float>();
            o.Speed = jo.at("speed").get<float>();
            o.Angle = jo.at("angle").get<float>();
            e.Add<OrbitComponent>(o);
        }
        if (j.contains("rigidBody")) {
            const auto& jr = j["rigidBody"];
            RigidBodyComponent rb;
            rb.Type = (BodyType)jr.value("type", 1);
            rb.Shape = (ColliderShape)jr.value("shape", 0);
            rb.Size = jr.at("size").get<glm::vec3>();
            rb.Center = jr.at("center").get<glm::vec3>();
            rb.Mass = jr.value("mass", 1.0f);
            rb.Friction = jr.value("friction", 0.5f);
            rb.Restitution = jr.value("restitution", 0.2f);
            rb.IsTrigger = jr.value("trigger", false);
            rb.LockRotation = jr.value("lockRotation", false);
            rb.NavObstacle = jr.value("navObstacle", false);
            rb.DetectKinematic = jr.value("detectKinematic", false);
            rb.DetectStatic = jr.value("detectStatic", false);
            rb.Buoyancy = std::max(jr.value("buoyancy", rb.Buoyancy), 0.0f);
            e.Add<RigidBodyComponent>(rb);
        }
        if (j.contains("character")) {
            const auto& jc = j["character"];
            CharacterControllerComponent c;
            c.Radius = jc.value("radius", c.Radius);
            c.Height = jc.value("height", c.Height);
            if (jc.contains("center")) c.Center = jc["center"].get<glm::vec3>();
            c.MaxSlope = jc.value("maxSlope", c.MaxSlope);
            c.StepHeight = jc.value("stepHeight", c.StepHeight);
            c.StickDown = jc.value("stickDown", c.StickDown);
            c.Mass = jc.value("mass", c.Mass);
            c.PushStrength = jc.value("pushStrength", c.PushStrength);
            c.GravityScale = jc.value("gravityScale", c.GravityScale);
            c.Pushable = jc.value("pushable", c.Pushable);
            c.Avoid = jc.value("avoid", c.Avoid);
            c.AvoidPriority = jc.value("avoidPriority", c.AvoidPriority);
            c.AvoidHorizon = jc.value("avoidHorizon", c.AvoidHorizon);
            c.AvoidYield = jc.value("avoidYield", c.AvoidYield);
            c.Swim = jc.value("swim", c.Swim);
            c.SwimDepth = std::max(jc.value("swimDepth", c.SwimDepth), 0.05f);
            c.SwimSpeed = std::max(jc.value("swimSpeed", c.SwimSpeed), 0.0f);
            e.Add<CharacterControllerComponent>(c);
        }
        if (j.contains("collider")) {
            const auto& jc = j["collider"];
            ColliderComponent c;
            c.Shape = (ColliderShape)jc.value("shape", 0);
            c.Size = jc.at("size").get<glm::vec3>();
            c.Center = jc.at("center").get<glm::vec3>();
            e.Add<ColliderComponent>(c);
        }
        if (j.contains("particles")) {
            const auto& jp = j["particles"];
            ParticleEmitterComponent p;
            p.Emitting = jp.value("emitting", p.Emitting);
            p.Rate = jp.value("rate", p.Rate);
            p.Burst = jp.value("burst", p.Burst);
            p.MaxParticles = jp.value("maxParticles", p.MaxParticles);
            if (jp.contains("lifetime")) p.Lifetime = jp["lifetime"].get<glm::vec2>();
            if (jp.contains("speed")) p.Speed = jp["speed"].get<glm::vec2>();
            if (jp.contains("direction")) p.Direction = jp["direction"].get<glm::vec3>();
            p.Spread = jp.value("spread", p.Spread);
            p.Shape = (EmitShape)jp.value("shape", (int)p.Shape);
            if (jp.contains("shapeSize")) p.ShapeSize = jp["shapeSize"].get<glm::vec3>();
            p.GravityScale = jp.value("gravityScale", p.GravityScale);
            p.Drag = jp.value("drag", p.Drag);
            if (jp.contains("size")) p.Size = jp["size"].get<glm::vec2>();
            p.EndSize = jp.value("endSize", p.EndSize);
            if (jp.contains("startColor")) p.StartColor = jp["startColor"].get<glm::vec4>();
            if (jp.contains("endColor")) p.EndColor = jp["endColor"].get<glm::vec4>();
            p.Emission = jp.value("emission", p.Emission);
            if (jp.contains("spinSpeed")) p.SpinSpeed = jp["spinSpeed"].get<glm::vec2>();
            if (res.FindTexture) p.Texture = res.FindTexture(jp.value("texture", std::string()));
            p.Additive = jp.value("additive", p.Additive);
            p.Softness = std::max(jp.value("softness", p.Softness), 0.0f);
            p.FadeIn = std::max(jp.value("fadeIn", p.FadeIn), 0.0f);
            if (auto it = jp.find("sheet"); it != jp.end() && it->is_array() && it->size() == 2)
                p.Sheet = glm::clamp(glm::ivec2((*it)[0].get<int>(), (*it)[1].get<int>()), glm::ivec2(1), glm::ivec2(16));
            if (auto it = jp.find("sheetFps"); it != jp.end()) {         // a number, or [min, max]
                if (it->is_number()) p.SheetFps = glm::vec2(it->get<float>());
                else if (it->is_array() && it->size() == 2) p.SheetFps = it->get<glm::vec2>();
                p.SheetFps = glm::max(p.SheetFps, glm::vec2(0.0f));
            }
            p.WorldSpace = jp.value("worldSpace", p.WorldSpace);
            p.DestroyWhenDone = jp.value("destroyWhenDone", p.DestroyWhenDone);
            p.Gpu = jp.value("gpu", p.Gpu);
            p.Turbulence = jp.value("turbulence", p.Turbulence);
            p.TurbulenceScale = std::max(jp.value("turbulenceScale", p.TurbulenceScale), 0.01f);
            p.Stretch = std::max(jp.value("stretch", p.Stretch), 0.0f);
            p.Collide = jp.value("collide", p.Collide);
            p.Bounce = std::clamp(jp.value("bounce", p.Bounce), 0.0f, 1.0f);
            p.Lit = std::clamp(jp.value("lit", 0.0f), 0.0f, 1.0f);
            p.GpuSort = jp.value("gpuSort", true);
            p.PerPixel = jp.value("perPixel", false);
            p.CastShadows = jp.value("castShadows", false);
            p.ShadowDensity = std::clamp(jp.value("shadowDensity", 1.0f), 0.0f, 4.0f);
            e.Add<ParticleEmitterComponent>(p);
        }
        if (j.contains("foliage")) {
            const auto& jf = j["foliage"];
            FoliageComponent f;
            if (jf.contains("size")) f.Size = jf["size"].get<glm::vec2>();
            f.Density = jf.value("density", f.Density);
            f.Seed = jf.value("seed", f.Seed);
            f.Height = jf.value("height", f.Height);
            f.HeightVariation = jf.value("heightVariation", f.HeightVariation);
            f.Width = jf.value("width", f.Width);
            if (jf.contains("baseColor")) f.BaseColor = jf["baseColor"].get<glm::vec3>();
            if (jf.contains("tipColor")) f.TipColor = jf["tipColor"].get<glm::vec3>();
            if (jf.contains("dryColor")) f.DryColor = jf["dryColor"].get<glm::vec3>();
            f.DryAmount = jf.value("dryAmount", f.DryAmount);
            f.FlowerAmount = jf.value("flowerAmount", f.FlowerAmount);
            f.Roughness = jf.value("roughness", f.Roughness);
            f.WindStrength = jf.value("windStrength", f.WindStrength);
            f.WindSpeed = jf.value("windSpeed", f.WindSpeed);
            f.WindDirection = jf.value("windDirection", f.WindDirection);
            f.Interaction = jf.value("interaction", f.Interaction);
            f.Recovery = jf.value("recovery", f.Recovery);
            f.DrawDistance = jf.value("drawDistance", f.DrawDistance);
            f.AvoidStatic = jf.value("avoidStatic", f.AvoidStatic);
            f.GroundShade = std::clamp(jf.value("groundShade", 0.6f), 0.0f, 1.0f);
            f.FollowTerrain = jf.value("followTerrain", f.FollowTerrain);
            f.TerrainLayer = jf.value("terrainLayer", f.TerrainLayer);
            e.Add<FoliageComponent>(f);
        }
        if (j.contains("grassBlocker")) {
            const auto& jb = j["grassBlocker"];
            GrassBlockerComponent b;
            const std::string shape = jb.value("shape", std::string("box"));
            b.Shape = shape == "circle" ? GrassBlockerShape::Circle : shape == "capsule" ? GrassBlockerShape::Capsule : GrassBlockerShape::Box;
            if (jb.contains("size")) b.Size = jb["size"].get<glm::vec2>();
            b.Softness = jb.value("softness", 0.0f);
            e.Add<GrassBlockerComponent>(b);
        }
        if (j.contains("joint")) {
            const auto& jj = j["joint"];
            JointComponent jc;
            const std::string type = jj.value("type", std::string("hinge"));
            jc.Type = type == "fixed" ? JointType::Fixed : type == "point" ? JointType::Point : type == "slider" ? JointType::Slider
                    : type == "distance" ? JointType::Distance : type == "six_axis" ? JointType::SixAxis : JointType::Hinge;
            if (jj.contains("axes") && jj["axes"].is_array())
                for (int i = 0; i < 6 && i < (int)jj["axes"].size(); i++) {
                    const auto& a = jj["axes"][i];
                    if (!a.is_array() || a.empty() || !a[0].is_string()) continue;
                    const std::string m = a[0].get<std::string>();
                    jc.SixMode[i] = m == "free" ? JointAxisMode::Free : m == "limited" ? JointAxisMode::Limited : JointAxisMode::Locked;
                    if (a.size() >= 3) { jc.SixMin[i] = a[1].get<float>(); jc.SixMax[i] = a[2].get<float>(); }
                }
            jc.ConnectedID = jj.value("connected", (uint64_t)0);
            if (jj.contains("anchor")) jc.Anchor = jj["anchor"].get<glm::vec3>();
            if (jj.contains("axis")) jc.Axis = jj["axis"].get<glm::vec3>();
            if (jj.contains("connectedAnchor")) jc.ConnectedAnchor = jj["connectedAnchor"].get<glm::vec3>();
            if (jj.contains("limits") && jj["limits"].is_array() && jj["limits"].size() == 2) {
                jc.Limits = true;
                jc.LimitMin = jj["limits"][0].get<float>();
                jc.LimitMax = jj["limits"][1].get<float>();
            }
            if (jj.contains("motor")) {
                const auto& jm = jj["motor"];
                const std::string mode = jm.value("mode", std::string("off"));
                jc.Motor = mode == "velocity" ? JointMotor::Velocity : mode == "position" ? JointMotor::Position : JointMotor::Off;
                jc.MotorTarget = jm.value("target", 0.0f);
                jc.MotorForce = jm.value("force", jc.MotorForce);
            }
            jc.Friction = jj.value("friction", 0.0f);
            jc.Spring = jj.value("spring", 0.0f);
            jc.Damping = jj.value("damping", jc.Damping);
            jc.BreakForce = jj.value("breakForce", 0.0f);
            jc.CollideConnected = jj.value("collideConnected", false);
            jc.Broken = jj.value("broken", false);
            e.Add<JointComponent>(jc);
        }
        if (j.contains("ragdoll")) {
            const auto& jr = j["ragdoll"];
            RagdollComponent rc;
            rc.Mass = jr.value("mass", rc.Mass);
            rc.Friction = jr.value("friction", rc.Friction);
            rc.JointFriction = jr.value("jointFriction", rc.JointFriction);
            rc.BlendOut = jr.value("blendOut", rc.BlendOut);
            rc.Hitboxes = jr.value("hitboxes", false);
            rc.Active = jr.value("active", false);
            rc.Motor = jr.value("motor", rc.Motor);
            rc.MotorFrequency = jr.value("motorFrequency", rc.MotorFrequency);
            rc.Hold = jr.value("hold", rc.Hold);
            rc.Balance = jr.value("balance", rc.Balance);
            rc.BalanceLimit = jr.value("balanceLimit", rc.BalanceLimit);
            rc.Stepping = jr.value("stepping", false);
            rc.StepTrigger = std::max(jr.value("stepTrigger", rc.StepTrigger), 0.005f);
            rc.StepLength = std::max(jr.value("stepLength", rc.StepLength), 0.01f);
            rc.StepTime = std::max(jr.value("stepTime", rc.StepTime), 0.05f);
            rc.StepHeight = std::max(jr.value("stepHeight", rc.StepHeight), 0.0f);
            rc.Buoyancy = std::max(jr.value("buoyancy", rc.Buoyancy), 0.0f);
            if (jr.contains("parts") && jr["parts"].is_array()) {
                for (const auto& jp : jr["parts"]) {
                    RagdollPart p;
                    p.Bone = jp.value("bone", std::string());
                    RagdollShapeFromName(jp.value("shape", std::string("capsule")), p.Shape);
                    p.Radius = jp.value("radius", p.Radius);
                    p.Length = jp.value("length", 0.0f);
                    p.Mass = jp.value("mass", p.Mass);
                    p.SwingLimit = jp.value("swing", p.SwingLimit);
                    p.Strength = jp.value("strength", p.Strength);
                    if (jp.contains("twist") && jp["twist"].is_array() && jp["twist"].size() == 2) {
                        p.TwistMin = jp["twist"][0].get<float>();
                        p.TwistMax = jp["twist"][1].get<float>();
                    }
                    rc.Parts.push_back(p);
                }
            }
            e.Add<RagdollComponent>(rc);
        }
        if (j.contains("reflectionProbe")) {
            const auto& jp = j["reflectionProbe"];
            ReflectionProbeComponent p;
            if (jp.contains("size")) p.Size = glm::max(jp["size"].get<glm::vec3>(), glm::vec3(0.01f));
            p.BlendDistance = std::max(jp.value("blendDistance", p.BlendDistance), 0.0f);
            p.BoxProjection = jp.value("boxProjection", p.BoxProjection);
            p.Intensity = std::max(jp.value("intensity", p.Intensity), 0.0f);
            p.Diffuse = jp.value("diffuse", p.Diffuse);
            p.Realtime = jp.value("realtime", false);
            p.FacesPerFrame = std::clamp(jp.value("facesPerFrame", 1), 1, 6);
            p.Interval = std::max(jp.value("interval", 0.0f), 0.0f);
            e.Add<ReflectionProbeComponent>(p);
        }
        if (j.contains("lightVolume") && j["lightVolume"].is_object()) {
            const auto& jv = j["lightVolume"];
            LightProbeVolumeComponent v;
            if (jv.contains("size")) v.Size = glm::max(jv["size"].get<glm::vec3>(), glm::vec3(0.1f));
            v.Spacing = std::max(jv.value("spacing", v.Spacing), 0.1f);
            v.BlendDistance = std::max(jv.value("blendDistance", v.BlendDistance), 0.0f);
            v.Intensity = std::max(jv.value("intensity", v.Intensity), 0.0f);
            v.Validity = std::clamp(jv.value("validity", v.Validity), 0.0f, 1.0f);
            v.IgnoreMoving = jv.value("ignoreMoving", true);
            e.Add<LightProbeVolumeComponent>(v);
        }
        if (j.contains("vehicle") && j["vehicle"].is_object()) {
            const auto& jv = j["vehicle"];
            VehicleComponent v;
            if (jv.contains("wheels") && jv["wheels"].is_array())
                for (const auto& jw : jv["wheels"]) {
                    VehicleWheel w;
                    if (jw.contains("position")) w.Position = jw["position"].get<glm::vec3>();
                    w.Radius = jw.value("radius", w.Radius);
                    w.Width = jw.value("width", w.Width);
                    if (jw.contains("suspension") && jw["suspension"].is_array() && jw["suspension"].size() == 2) {
                        w.SuspensionMin = jw["suspension"][0].get<float>();
                        w.SuspensionMax = jw["suspension"][1].get<float>();
                    }
                    w.Visual = jw.value("visual", (uint64_t)0);
                    w.SuspensionFrequency = jw.value("frequency", w.SuspensionFrequency);
                    w.SuspensionDamping = jw.value("damping", w.SuspensionDamping);
                    w.Steer = jw.value("steer", false);
                    w.Drive = jw.value("drive", true);
                    w.Handbrake = jw.value("handbrake", false);
                    v.Wheels.push_back(w);
                }
            v.MaxSteer = jv.value("maxSteer", v.MaxSteer);
            v.EngineTorque = jv.value("engineTorque", v.EngineTorque);
            v.MaxRpm = jv.value("maxRpm", v.MaxRpm);
            v.BrakeTorque = jv.value("brakeTorque", v.BrakeTorque);
            v.HandbrakeTorque = jv.value("handbrakeTorque", v.HandbrakeTorque);
            v.Grip = jv.value("grip", v.Grip);
            v.AntiRoll = jv.value("antiRoll", v.AntiRoll);
            v.MaxTilt = jv.value("maxTilt", v.MaxTilt);
            v.EngineSound = jv.value("engineSound", std::string());
            v.SkidSound = jv.value("skidSound", std::string());
            v.EngineVolume = jv.value("engineVolume", v.EngineVolume);
            v.IdlePitch = jv.value("idlePitch", v.IdlePitch);
            v.MaxPitch = jv.value("maxPitch", v.MaxPitch);
            v.SkidVolume = jv.value("skidVolume", v.SkidVolume);
            e.Add<VehicleComponent>(v);
        }
        if (j.contains("trail") && j["trail"].is_object()) {
            const auto& jt = j["trail"];
            TrailComponent t;
            t.Time = std::max(jt.value("time", t.Time), 0.01f);
            t.Width = std::max(jt.value("width", t.Width), 0.0f);
            t.EndWidth = std::max(jt.value("endWidth", t.EndWidth), 0.0f);
            if (jt.contains("startColor")) t.StartColor = jt["startColor"].get<glm::vec4>();
            if (jt.contains("endColor")) t.EndColor = jt["endColor"].get<glm::vec4>();
            t.Emission = std::max(jt.value("emission", t.Emission), 0.0f);
            t.MinDistance = std::max(jt.value("minDistance", t.MinDistance), 0.001f);
            if (jt.contains("texture") && res.FindTexture) t.Texture = res.FindTexture(jt["texture"].get<std::string>());
            t.Additive = jt.value("additive", t.Additive);
            t.Align = jt.value("align", std::string("camera")) == "local" ? TrailAlign::Local : TrailAlign::Camera;
            t.Emitting = jt.value("emitting", t.Emitting);
            e.Add<TrailComponent>(t);
        }
        if (j.contains("cloth") && j["cloth"].is_object()) {
            const auto& jc = j["cloth"];
            ClothComponent c;
            ClothShapeFromName(jc.value("shape", std::string("cloth")), c.Shape);
            if (jc.contains("size") && jc["size"].is_array() && jc["size"].size() == 2)
                c.Size = { jc["size"][0].get<float>(), jc["size"][1].get<float>() };
            c.Segments = std::clamp(jc.value("segments", c.Segments), 2u, 64u);
            c.Mass = std::max(jc.value("mass", c.Mass), 0.001f);
            c.Stiffness = std::clamp(jc.value("stiffness", c.Stiffness), 0.0f, 1.0f);
            c.Bend = std::clamp(jc.value("bend", c.Bend), 0.0f, 1.0f);
            c.Damping = std::max(jc.value("damping", c.Damping), 0.0f);
            c.Friction = std::max(jc.value("friction", c.Friction), 0.0f);
            c.Pressure = std::max(jc.value("pressure", c.Pressure), 0.0f);
            c.Thickness = std::max(jc.value("thickness", c.Thickness), 0.0f);
            c.Wind = jc.value("wind", c.Wind);
            c.GravityScale = jc.value("gravityScale", c.GravityScale);
            if (jc.contains("pin")) ClothPinFromName(jc["pin"].get<std::string>(), c.Pin);
            c.Tear = std::max(jc.value("tear", c.Tear), 0.0f);
            c.Buoyancy = std::max(jc.value("buoyancy", c.Buoyancy), 0.0f);
            e.Add<ClothComponent>(c);
        }
        if (j.contains("behavior") && j["behavior"].is_object()) {
            BehaviorTreeComponent b;
            b.Path = j["behavior"].value("tree", std::string());
            b.Enabled = j["behavior"].value("enabled", true);
            e.Add<BehaviorTreeComponent>(b);
        }
        if (j.contains("levelStream") && j["levelStream"].is_object()) {
            const auto& jl = j["levelStream"];
            LevelStreamComponent l;
            l.Scene = jl.value("scene", std::string());
            if (jl.contains("size")) l.Size = jl["size"].get<glm::vec3>();
            l.LoadDistance = jl.value("load", l.LoadDistance);
            l.UnloadDistance = jl.value("unload", l.UnloadDistance);
            l.Auto = jl.value("auto", true);
            e.Add<LevelStreamComponent>(l);
        }
        if (j.contains("network") && j["network"].is_object()) {
            NetworkComponent n;
            n.Sync = j["network"].value("sync", true);
            n.Delay = std::clamp(j["network"].value("delay", 0.1f), 0.0f, 2.0f);
            n.Predict = std::clamp(j["network"].value("predict", 0.0f), 0.0f, 1.0f);
            n.Smooth = std::clamp(j["network"].value("smooth", 0.1f), 0.0f, 2.0f);
            n.HostMoves = j["network"].value("authority", std::string("owner")) == "host";
            if (e.Has<NetworkComponent>()) { n.Owner = e.Get<NetworkComponent>().Owner; n.Prefab = e.Get<NetworkComponent>().Prefab; }
            e.Add<NetworkComponent>(n);
        }
        if (j.contains("mapMarker") && j["mapMarker"].is_object()) {
            const auto& jm = j["mapMarker"];
            MapMarkerComponent m;
            m.Icon = jm.value("icon", m.Icon);
            if (jm.contains("color")) m.Color = jm["color"].get<glm::vec3>();
            m.Label = jm.value("label", std::string());
            m.Size = std::clamp(jm.value("size", 1.0f), 0.05f, 20.0f);
            m.World = jm.value("world", true);
            m.Map = jm.value("map", true);
            m.Height = jm.value("height", 2.0f);
            m.Range = std::max(jm.value("range", 0.0f), 0.0f);
            m.Edge = jm.value("edge", false);
            m.Visible = jm.value("visible", true);
            e.Add<MapMarkerComponent>(m);
        }
        if (j.contains("navLink") && j["navLink"].is_object()) {
            const auto& jn = j["navLink"];
            NavLinkComponent n;
            if (jn.contains("end")) n.End = jn["end"].get<glm::vec3>();
            n.Kind = jn.value("kind", n.Kind);
            n.Bidirectional = jn.value("bidirectional", true);
            n.Cost = std::max(jn.value("cost", 0.0f), 0.0f);
            n.Enabled = jn.value("enabled", true);
            n.Door = jn.value("door", false);
            n.AutoOpen = jn.value("autoOpen", false);
            n.OpenDelay = std::max(jn.value("openDelay", 0.5f), 0.0f);
            n.HoldOpen = std::max(jn.value("holdOpen", 2.0f), 0.0f);
            e.Add<NavLinkComponent>(n);
        }
        if (j.contains("water") && j["water"].is_object()) {
            const auto& jw = j["water"];
            WaterComponent w;
            if (jw.contains("size") && jw["size"].is_array() && jw["size"].size() == 2)
                w.Size = glm::max(glm::vec2(jw["size"][0].get<float>(), jw["size"][1].get<float>()), glm::vec2(0.01f));
            w.Depth = std::max(jw.value("depth", w.Depth), 0.01f);
            w.Density = std::max(jw.value("density", w.Density), 0.0f);
            w.Drag = std::max(jw.value("drag", w.Drag), 0.0f);
            w.AngularDrag = std::max(jw.value("angularDrag", w.AngularDrag), 0.0f);
            if (jw.contains("current")) w.Current = jw["current"].get<glm::vec3>();
            w.FollowMaterial = jw.value("followMaterial", true);
            if (jw.contains("waveDirection") && jw["waveDirection"].is_array() && jw["waveDirection"].size() == 2)
                w.WaveDirection = { jw["waveDirection"][0].get<float>(), jw["waveDirection"][1].get<float>() };
            w.Wavelength = std::max(jw.value("wavelength", w.Wavelength), 0.01f);
            w.WaveHeight = std::max(jw.value("waveHeight", w.WaveHeight), 0.0f);
            w.WaveSpeed = jw.value("waveSpeed", w.WaveSpeed);
            w.Caustics = std::max(jw.value("caustics", w.Caustics), 0.0f);
            w.CausticSize = std::max(jw.value("causticSize", w.CausticSize), 0.05f);
            w.CausticSpeed = jw.value("causticSpeed", w.CausticSpeed);
            w.Splashes = jw.value("splashes", true);
            w.SplashSpeed = std::max(jw.value("splashSpeed", w.SplashSpeed), 0.0f);
            w.SplashSound = jw.value("splashSound", std::string());
            e.Add<WaterComponent>(w);
        }
        if (j.contains("fracture") && j["fracture"].is_object()) {
            const auto& jf = j["fracture"];
            FractureComponent f;
            f.Enabled = jf.value("enabled", true);
            f.Pieces = std::clamp(jf.value("pieces", f.Pieces), 2, 64);
            f.Seed = jf.value("seed", f.Seed);
            f.Strength = std::max(jf.value("strength", f.Strength), 0.0f);
            f.Concentrate = std::clamp(jf.value("concentrate", f.Concentrate), 0.0f, 1.0f);
            f.Spread = std::max(jf.value("spread", f.Spread), 0.0f);
            f.Density = std::max(jf.value("density", f.Density), 1.0f);
            f.PieceLifetime = std::max(jf.value("pieceLifetime", f.PieceLifetime), 0.0f);
            f.FadeTime = std::max(jf.value("fadeTime", f.FadeTime), 0.0f);
            f.Depth = std::clamp(jf.value("depth", f.Depth), 1, 3);
            f.InnerMaterial = jf.value("innerMaterial", std::string());
            f.InnerScale = std::max(jf.value("innerScale", f.InnerScale), 0.01f);
            f.Sound = jf.value("sound", std::string());
            f.Dust = jf.value("dust", true);
            e.Add<FractureComponent>(f);
        }
        if (j.contains("motionMatching") && j["motionMatching"].is_object()) {
            const auto& jm = j["motionMatching"];
            MotionMatchingComponent m;
            m.Enabled = jm.value("enabled", true);
            if (jm.contains("clips") && jm["clips"].is_array()) for (const auto& c : jm["clips"]) if (c.is_string()) m.Clips.push_back(c.get<std::string>());
            if (jm.contains("bones") && jm["bones"].is_array()) for (const auto& c : jm["bones"]) if (c.is_string()) m.Bones.push_back(c.get<std::string>());
            if (jm.contains("clipSpeeds") && jm["clipSpeeds"].is_object())
                for (auto it = jm["clipSpeeds"].begin(); it != jm["clipSpeeds"].end(); ++it)
                    if (it.value().is_number()) m.ClipSpeeds.emplace_back(it.key(), std::max(it.value().get<float>(), 0.0f));
            m.SearchInterval = std::clamp(jm.value("searchInterval", m.SearchInterval), 0.0f, 2.0f);
            m.BlendTime = std::clamp(jm.value("blendTime", m.BlendTime), 0.0f, 2.0f);
            m.PoseWeight = std::max(jm.value("poseWeight", m.PoseWeight), 0.0f);
            m.VelocityWeight = std::max(jm.value("velocityWeight", m.VelocityWeight), 0.0f);
            m.TrajectoryWeight = std::max(jm.value("trajectoryWeight", m.TrajectoryWeight), 0.0f);
            m.FacingWeight = std::max(jm.value("facingWeight", m.FacingWeight), 0.0f);
            m.ResponseTime = std::clamp(jm.value("responseTime", m.ResponseTime), 0.01f, 5.0f);
            m.TurnSpeed = std::max(jm.value("turnSpeed", m.TurnSpeed), 0.0f);
            m.FollowCharacter = jm.value("followCharacter", true);
            m.Turn = jm.value("turn", true);
            e.Add<MotionMatchingComponent>(m);
        }
        if (j.contains("spline") && j["spline"].is_object()) {
            const auto& js = j["spline"];
            SplineComponent s;
            if (js.contains("points") && js["points"].is_array()) {
                s.Points.clear();
                for (const auto& p : js["points"]) if (p.is_array() && p.size() == 3) s.Points.push_back(p.get<glm::vec3>());
            }
            s.Closed = js.value("closed", false);
            e.Add<SplineComponent>(s);
        }
        if (j.contains("road") && j["road"].is_object()) {
            const auto& jr = j["road"];
            RoadComponent r;
            if (!RoadKindFromName(jr.value("kind", std::string("road")), r.Kind)) ENGINE_WARN("Road: unknown kind '{}'", jr.value("kind", std::string()));
            r.Width = std::max(jr.value("width", r.Width), 0.01f);
            r.Lift = jr.value("lift", r.Lift);
            r.Conform = jr.value("conform", true);
            r.Step = std::clamp(jr.value("step", r.Step), 0.25f, 10.0f);
            r.UVLength = std::max(jr.value("uvLength", r.UVLength), 0.01f);
            r.Falloff = std::max(jr.value("falloff", r.Falloff), 0.0f);
            r.Depth = std::max(jr.value("depth", r.Depth), 0.01f);
            r.Flow = jr.value("flow", r.Flow);
            e.Add<RoadComponent>(r);
        }
        if (j.contains("lipSync") && j["lipSync"].is_object()) {
            const auto& jl = j["lipSync"];
            LipSyncComponent l;
            l.Source = jl.value("source", std::string());
            l.Strength = std::clamp(jl.value("strength", l.Strength), 0.0f, 4.0f);
            l.Smoothing = std::clamp(jl.value("smoothing", l.Smoothing), 0.0f, 1.0f);
            l.Auto = jl.value("auto", true);
            if (auto it = jl.find("visemes"); it != jl.end() && it->is_object())
                for (auto& [key, shapes] : it->items()) {
                    if (key.size() != 1 || !LipSync::IsViseme(key[0]) || !shapes.is_object()) continue;
                    LipSyncViseme v;
                    v.Viseme = key[0];
                    for (auto& [name, w] : shapes.items()) if (w.is_number()) v.Shapes.emplace_back(name, w.get<float>());
                    l.Visemes.push_back(std::move(v));
                }
            e.Add<LipSyncComponent>(l);
        }
        if (j.contains("reverbZone") && j["reverbZone"].is_object()) {
            const auto& jr = j["reverbZone"];
            ReverbZoneComponent r;
            if (jr.contains("size")) r.Size = glm::max(jr["size"].get<glm::vec3>(), glm::vec3(0.01f));
            r.BlendDistance = std::max(jr.value("blend", r.BlendDistance), 0.0f);
            r.Wet = std::clamp(jr.value("wet", r.Wet), 0.0f, 1.0f);
            r.Room = std::clamp(jr.value("room", r.Room), 0.0f, 1.0f);
            r.Damping = std::clamp(jr.value("damping", r.Damping), 0.0f, 1.0f);
            if (jr.contains("echo") && jr["echo"].is_array() && jr["echo"].size() == 3) {
                r.EchoWet = std::clamp(jr["echo"][0].get<float>(), 0.0f, 1.0f);
                r.EchoDelay = std::clamp(jr["echo"][1].get<float>(), 0.01f, 2.0f);
                r.EchoDecay = std::clamp(jr["echo"][2].get<float>(), 0.0f, 0.95f);
            }
            e.Add<ReverbZoneComponent>(r);
        }
        if (j.contains("perception") && j["perception"].is_object()) {
            const auto& jp = j["perception"];
            PerceptionComponent p;
            p.Team = jp.value("team", std::string());
            p.Enabled = jp.value("enabled", true);
            p.Sight = jp.value("sight", true);
            p.Hearing = jp.value("hearing", true);
            p.SightRange = std::max(jp.value("sightRange", p.SightRange), 0.0f);
            p.SightAngle = std::clamp(jp.value("sightAngle", p.SightAngle), 0.0f, 360.0f);
            p.NearRange = std::max(jp.value("nearRange", p.NearRange), 0.0f);
            p.EyeHeight = jp.value("eyeHeight", p.EyeHeight);
            p.TargetHeight = std::max(jp.value("targetHeight", p.TargetHeight), 0.0f);
            p.Notice = std::max(jp.value("notice", p.Notice), 0.01f);
            p.HearingScale = std::max(jp.value("hearingScale", p.HearingScale), 0.0f);
            p.Memory = std::max(jp.value("memory", p.Memory), 0.0f);
            e.Add<PerceptionComponent>(p);
        }
        if (j.contains("decal") && j["decal"].is_object()) {
            const auto& jd = j["decal"];
            DecalComponent d;
            if (jd.contains("size")) d.Size = glm::max(jd["size"].get<glm::vec3>(), glm::vec3(0.001f));
            const std::string shape = jd.value("shape", std::string("circle"));
            d.Shape = shape == "square" ? Decal::Shape::Square : shape == "texture" ? Decal::Shape::Texture : Decal::Shape::Circle;
            if (jd.contains("texture") && res.FindTexture) d.Texture = res.FindTexture(jd.value("texture", std::string()));
            if (jd.contains("color")) d.Color = jd["color"].get<glm::vec3>();
            d.Alpha = std::clamp(jd.value("alpha", d.Alpha), 0.0f, 1.0f);
            d.Thickness = std::clamp(jd.value("thickness", d.Thickness), 0.0f, 1.0f);
            d.Fill = std::clamp(jd.value("fill", d.Fill), 0.0f, 1.0f);
            d.Softness = std::clamp(jd.value("softness", d.Softness), 0.0f, 1.0f);
            d.Emission = std::max(jd.value("emission", d.Emission), 0.0f);
            if (jd.contains("normalMap") && res.FindTexture) d.NormalMap = res.FindTexture(jd.value("normalMap", std::string()));
            d.NormalStrength = std::clamp(jd.value("normalStrength", d.NormalStrength), 0.0f, 4.0f);
            d.OnGlass = jd.value("glass", false);
            d.Visible = jd.value("visible", true);
            e.Add<DecalComponent>(d);
        }
        if (j.contains("npc")) {
            const auto& jn = j["npc"];
            NpcComponent n;
            n.Id = jn.value("id", std::string());
            if (auto st = jn.find("state"); st != jn.end() && st->is_object()) {
                n.Ready = true;
                n.Dead = st->value("dead", false);
                if (auto s = st->find("stats"); s != st->end() && s->is_object())
                    for (auto it = s->begin(); it != s->end(); ++it) n.Stats[it.key()] = it->get<float>();
                if (auto s = st->find("inventory"); s != st->end() && s->is_array())
                    for (const auto& r : *s)
                        n.Inventory.push_back({ r.value("item", std::string()), r.value("count", 1), r.value("equipped", false), r.value("drop", true) });
                if (auto s = st->find("effects"); s != st->end() && s->is_array())
                    for (const auto& r : *s)
                        n.Effects.push_back({ r.value("stat", std::string()), r.value("source", std::string()), r.value("amount", 0.0f),
                                              r.value("remaining", -1.0f), r.value("overTime", false) });
            }
            e.Add<NpcComponent>(n);
        }
        if (j.contains("pickup")) {
            const auto& jp = j["pickup"];
            e.Add<PickupComponent>(PickupComponent{ jp.value("item", std::string()), std::max(1, jp.value("count", 1)) });
        }
        if (j.contains("terrain")) {
            const auto& jt = j["terrain"];
            TerrainComponent t;
            if (jt.contains("size")) t.Size = jt["size"].get<glm::vec2>();
            t.DataPath = jt.value("data", std::string());
            t.Blend = jt.value("blend", t.Blend);
            t.CastShadows = jt.value("castShadows", t.CastShadows);
            if (jt.contains("layers")) {
                const auto& jl = jt["layers"];
                for (size_t i = 0; i < jl.size() && i < (size_t)TerrainComponent::MaxLayers; i++) {
                    TerrainLayer& L = t.Layers[i];
                    if (res.FindTexture) L.Texture = res.FindTexture(jl[i].value("texture", std::string()));
                    if (jl[i].contains("color")) L.Color = jl[i]["color"].get<glm::vec3>();
                    L.Tiling = jl[i].value("tiling", L.Tiling);
                    L.Roughness = jl[i].value("roughness", L.Roughness);
                    L.Variation = jl[i].value("variation", L.Variation);
                    L.NormalMap = jl[i].value("normalMap", std::string());
                    L.RoughnessMap = jl[i].value("roughnessMap", std::string());
                    L.HeightMap = jl[i].value("heightMap", std::string());
                    L.NormalStrength = jl[i].value("normalStrength", 1.0f);
                    L.NormalFlipY = jl[i].value("normalFlipY", false);
                    L.Surface = res.LoadTerrainSurface ? res.LoadTerrainSurface(L) : nullptr;
                    L.LayerMaterial.Path = jl[i].value("material", std::string());
                    L.LayerMaterial.Asset = !L.LayerMaterial.Path.empty() && res.LoadMaterial ? res.LoadMaterial(L.LayerMaterial.Path) : nullptr;
                }
            }
            // An entity being given the same terrain again (prefab sync, undo) keeps its data object
            if (e.Has<TerrainComponent>() && e.Get<TerrainComponent>().DataPath == t.DataPath && e.Get<TerrainComponent>().Data)
                t.Data = e.Get<TerrainComponent>().Data;
            if (!t.Data && !t.DataPath.empty() && res.LoadTerrain) t.Data = res.LoadTerrain(t.DataPath);
            if (!t.Data) t.Data = std::make_shared<TerrainData>(jt.value("resolution", 129u));   // no file yet: flat
            e.Add<TerrainComponent>(t);
        }
        if (j.contains("animator")) {
            const auto& ja = j["animator"];
            AnimatorComponent a;
            a.Clip = ja.value("clip", std::string());
            a.Graph = ja.value("graph", std::string());
            if (!a.Graph.empty() && res.LoadAnimGraph) a.GraphData = res.LoadAnimGraph(a.Graph);
            a.Speed = ja.value("speed", 1.0f);
            a.Loop = ja.value("loop", true);
            a.Playing = ja.value("playing", true);
            a.BlendTime = ja.value("blendTime", 0.25f);
            if (ja.contains("layers"))
                for (const auto& jl : ja["layers"]) {
                    AnimLayer L;
                    L.Clip = jl.value("clip", std::string());
                    L.Mask = jl.value("mask", std::string());
                    L.Weight = jl.value("weight", 1.0f);
                    L.Speed = jl.value("speed", 1.0f);
                    L.Loop = jl.value("loop", true);
                    L.Additive = jl.value("additive", false);
                    a.Layers.push_back(L);
                }
            if (ja.contains("ik"))
                for (const auto& ji : ja["ik"]) {
                    AnimIK ik;
                    {
                        const std::string t = ji.value("type", std::string("look"));
                        ik.Type = t == "limb" ? IKType::Limb : t == "chain" ? IKType::Chain : IKType::Look;
                    }
                    ik.Bone = ji.value("bone", std::string());
                    ik.TargetID = ji.value("targetId", (uint64_t)0);
                    if (ji.contains("target")) ik.Target = ji["target"].get<glm::vec3>();
                    ik.Weight = ji.value("weight", 1.0f);
                    ik.MaxAngle = ji.value("maxAngle", 70.0f);
                    ik.Chain = ji.value("chain", 2);
                    if (ji.contains("pole")) ik.Pole = ji["pole"].get<glm::vec3>();
                    a.IK.push_back(ik);
                }
            if (ja.contains("feet") && ja["feet"].is_object()) {
                const json& jf = ja["feet"];
                FootPlacement& f = a.Feet;
                f.Enabled = jf.value("enabled", true);
                if (jf.contains("bones"))
                    for (const auto& b : jf["bones"]) if (b.is_string()) f.Feet.push_back(FootIKLeg{ b.get<std::string>() });
                f.Pelvis = jf.value("pelvis", std::string());
                f.Weight = jf.value("weight", 1.0f);
                f.RayUp = jf.value("rayUp", 0.5f);
                f.RayDown = jf.value("rayDown", 0.5f);
                f.MaxPelvisDrop = jf.value("maxPelvisDrop", 0.35f);
                f.AlignSlope = jf.value("alignSlope", 1.0f);
                f.MaxSlope = jf.value("maxSlope", 40.0f);
                f.Smoothing = jf.value("smoothing", 15.0f);
                f.BodyPitch = jf.value("bodyPitch", 0.0f);
                f.BodyRoll = jf.value("bodyRoll", 0.0f);
                f.MaxBodyTilt = jf.value("maxBodyTilt", 25.0f);
                f.ToeContact = jf.value("toeContact", false);
            }
            a.RootMotion = ja.value("rootMotion", false);
            a.RootBone = ja.value("rootBone", std::string());
            if (ja.contains("events"))
                for (const auto& je : ja["events"])
                    a.Events.push_back({ je.value("clip", std::string()), je.value("time", 0.0f), je.value("name", std::string()) });
            e.Add<AnimatorComponent>(a);
        }
        if (j.contains("script"))
            e.Add<ScriptComponent>().Path = j["script"].at("path").get<std::string>();
        if (j.contains("camera")) {
            const auto& jc = j["camera"];
            CameraComponent c;
            c.FOV = jc.value("fov", 60.0f);
            c.Near = jc.value("near", 0.1f);
            c.Far = jc.value("far", 500.0f);
            c.Primary = jc.value("primary", true);
            c.SmallObjects = std::max(jc.value("smallObjects", 0.0f), 0.0f);
            c.GrassDistance = std::max(jc.value("grassDistance", 1.0f), 0.0f);
            e.Add<CameraComponent>(c);
        }
        if (j.contains("audio")) {
            const auto& ja = j["audio"];
            AudioSourceComponent s;
            s.Clip = ja.value("clip", std::string());
            s.Volume = ja.value("volume", 1.0f);
            s.Pitch = ja.value("pitch", 1.0f);
            s.Loop = ja.value("loop", true);
            s.PlayOnStart = ja.value("playOnStart", true);
            s.Spatial = ja.value("spatial", true);
            s.MinDistance = ja.value("minDistance", 1.0f);
            s.MaxDistance = ja.value("maxDistance", 25.0f);
            s.Occlusion = std::clamp(ja.value("occlusion", 1.0f), 0.0f, 1.0f);
            s.Reverb = std::clamp(ja.value("reverb", 1.0f), 0.0f, 1.0f);
            s.Around = ja.value("around", true);
            if (const std::string bus = ja.value("bus", std::string()); !bus.empty() && !AudioBusFromName(bus, s.Bus))
                ENGINE_WARN("Unknown audio bus '{}' (sfx, music, voice, ui, ambience)", bus);
            e.Add<AudioSourceComponent>(s);
        }
    }

    void ClearComponents(Entity e) {
        if (e.Has<MeshRendererComponent>())     e.Remove<MeshRendererComponent>();
        if (e.Has<PointLightComponent>())       e.Remove<PointLightComponent>();
        if (e.Has<DirectionalLightComponent>()) e.Remove<DirectionalLightComponent>();
        if (e.Has<SpinComponent>())             e.Remove<SpinComponent>();
        if (e.Has<OrbitComponent>())            e.Remove<OrbitComponent>();
        if (e.Has<RigidBodyComponent>())        e.Remove<RigidBodyComponent>();
        if (e.Has<ColliderComponent>())         e.Remove<ColliderComponent>();
        if (e.Has<CharacterControllerComponent>()) e.Remove<CharacterControllerComponent>();
        if (e.Has<ScriptComponent>())           e.Remove<ScriptComponent>();
        if (e.Has<CameraComponent>())           e.Remove<CameraComponent>();
        if (e.Has<AudioSourceComponent>())      e.Remove<AudioSourceComponent>();
        if (e.Has<AnimatorComponent>())         e.Remove<AnimatorComponent>();
        if (e.Has<ParticleEmitterComponent>())  e.Remove<ParticleEmitterComponent>();
        if (e.Has<FoliageComponent>())          e.Remove<FoliageComponent>();
        if (e.Has<TerrainComponent>())          e.Remove<TerrainComponent>();
        if (e.Has<GrassBlockerComponent>())     e.Remove<GrassBlockerComponent>();
        if (e.Has<ReflectionProbeComponent>())  e.Remove<ReflectionProbeComponent>();
        if (e.Has<LightProbeVolumeComponent>()) e.Remove<LightProbeVolumeComponent>();
        if (e.Has<BehaviorTreeComponent>())     e.Remove<BehaviorTreeComponent>();
        if (e.Has<LevelStreamComponent>())      e.Remove<LevelStreamComponent>();
        if (e.Has<ReverbZoneComponent>())       e.Remove<ReverbZoneComponent>();
        if (e.Has<PerceptionComponent>())       e.Remove<PerceptionComponent>();
        if (e.Has<LipSyncComponent>())          e.Remove<LipSyncComponent>();
        if (e.Has<WaterComponent>())            e.Remove<WaterComponent>();
        if (e.Has<FractureComponent>())         e.Remove<FractureComponent>();
        if (e.Has<MotionMatchingComponent>())   e.Remove<MotionMatchingComponent>();
        if (e.Has<SplineComponent>())           e.Remove<SplineComponent>();
        if (e.Has<RoadComponent>())             e.Remove<RoadComponent>();
        if (e.Has<NavLinkComponent>())          e.Remove<NavLinkComponent>();
        if (e.Has<MapMarkerComponent>())        e.Remove<MapMarkerComponent>();
        if (e.Has<NetworkComponent>())          e.Remove<NetworkComponent>();
        if (e.Has<DecalComponent>())            e.Remove<DecalComponent>();
        if (e.Has<VehicleComponent>())          e.Remove<VehicleComponent>();
        if (e.Has<ClothComponent>())            e.Remove<ClothComponent>();
        if (e.Has<TrailComponent>())            e.Remove<TrailComponent>();
        if (e.Has<JointComponent>())            e.Remove<JointComponent>();
        if (e.Has<RagdollComponent>())          e.Remove<RagdollComponent>();
        if (e.Has<NpcComponent>())              e.Remove<NpcComponent>();
        if (e.Has<PickupComponent>())           e.Remove<PickupComponent>();
    }

    bool HasComponentKeys(const json& j) {
        for (auto it = j.begin(); it != j.end(); ++it)
            if (it.key() != "name" && it.key() != "transform" && it.key() != "prefab"
                && it.key() != "id" && it.key() != "parent" && it.key() != "overrides"
                && it.key() != "node" && it.key() != "removedNodes") return true;
        return false;
    }

    json TransformToJson(const TransformComponent& t) {
        return { { "position", t.Position },{ "rotation", t.Rotation },{ "scale", t.Scale } };
    }

    void TransformFromJson(const json& j, TransformComponent& t) {
        t.Position = j.at("position").get<glm::vec3>();
        t.Rotation = j.at("rotation").get<glm::vec3>();
        t.Scale = j.at("scale").get<glm::vec3>();
    }

} // namespace Engine
