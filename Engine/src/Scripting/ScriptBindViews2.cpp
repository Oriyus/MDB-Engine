// Lua bindings: component views (decal, markers, nav links, water, splines, roads, lip sync, reverb zones, probes) (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindViews2Api() {
        sol::state& lua = *Lua;
        (void)lua;
        lua.new_usertype<DecalRef>("DecalBox", sol::no_constructor,
            "size", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Size; },
                [](const DecalRef& d, const glm::vec3& v) { d.E.Get<DecalComponent>().Size = glm::max(v, glm::vec3(0.001f)); }),
            "shape", sol::property(
                [](const DecalRef& d) { const auto s = d.E.Get<DecalComponent>().Shape;
                                        return std::string(s == Decal::Shape::Square ? "square" : s == Decal::Shape::Texture ? "texture" : "circle"); },
                [this](const DecalRef& d, const std::string& v) { d.E.Get<DecalComponent>().Shape = LuaDecalShape(v); }),
            "texture", sol::property(
                [this](const DecalRef& d) {
                    const auto& t = d.E.Get<DecalComponent>().Texture;
                    std::string n = t && Resources.TextureName ? Resources.TextureName(t) : std::string();
                    return n.rfind("texture:", 0) == 0 ? n.substr(8) : n;
                },
                [this](const DecalRef& d, const std::string& v) {
                    auto& c = d.E.Get<DecalComponent>();
                    c.Texture = v.empty() ? nullptr : LuaDecalTexture(v);
                    if (c.Texture) c.Shape = Decal::Shape::Texture;
                    else if (c.Shape == Decal::Shape::Texture) c.Shape = Decal::Shape::Square;
                }),
            "color", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Color; },
                [](const DecalRef& d, const glm::vec3& v) { d.E.Get<DecalComponent>().Color = v; }),
            "alpha", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Alpha; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Alpha = std::clamp(v, 0.0f, 1.0f); }),
            "thickness", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Thickness; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Thickness = std::clamp(v, 0.0f, 1.0f); }),
            "fill", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Fill; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Fill = std::clamp(v, 0.0f, 1.0f); }),
            "softness", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Softness; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Softness = std::clamp(v, 0.0f, 1.0f); }),
            "emission", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Emission; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().Emission = std::max(v, 0.0f); }),
            "normal_map", sol::property(
                [this](const DecalRef& d) { return DecalNormalName(d.E.Get<DecalComponent>().NormalMap); },
                [this](const DecalRef& d, const std::string& v) { d.E.Get<DecalComponent>().NormalMap = v.empty() ? nullptr : LuaDecalNormal(v); }),
            "normal_strength", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().NormalStrength; },
                [](const DecalRef& d, float v) { d.E.Get<DecalComponent>().NormalStrength = std::clamp(v, 0.0f, 4.0f); }),
            "on_glass", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().OnGlass; },
                [](const DecalRef& d, bool v) { d.E.Get<DecalComponent>().OnGlass = v; }),
            "visible", sol::property(
                [](const DecalRef& d) { return d.E.Get<DecalComponent>().Visible; },
                [](const DecalRef& d, bool v) { d.E.Get<DecalComponent>().Visible = v; }));
        auto mm = [](const MapMarkerRef& r) -> MapMarkerComponent& { return r.E.Get<MapMarkerComponent>(); };
        lua.new_usertype<MapMarkerRef>("MapMarker", sol::no_constructor,
            "icon", sol::property([mm](const MapMarkerRef& r) { return mm(r).Icon; }, [mm](const MapMarkerRef& r, const std::string& v) { mm(r).Icon = v; }),
            "color", sol::property([mm](const MapMarkerRef& r) { return mm(r).Color; }, [mm](const MapMarkerRef& r, const glm::vec3& v) { mm(r).Color = v; }),
            "label", sol::property([mm](const MapMarkerRef& r) { return mm(r).Label; }, [mm](const MapMarkerRef& r, const std::string& v) { mm(r).Label = v; }),
            "size", sol::property([mm](const MapMarkerRef& r) { return mm(r).Size; }, [mm](const MapMarkerRef& r, float v) { mm(r).Size = std::clamp(v, 0.05f, 20.0f); }),
            "world", sol::property([mm](const MapMarkerRef& r) { return mm(r).World; }, [mm](const MapMarkerRef& r, bool v) { mm(r).World = v; }),
            "map", sol::property([mm](const MapMarkerRef& r) { return mm(r).Map; }, [mm](const MapMarkerRef& r, bool v) { mm(r).Map = v; }),
            "height", sol::property([mm](const MapMarkerRef& r) { return mm(r).Height; }, [mm](const MapMarkerRef& r, float v) { mm(r).Height = v; }),
            "range", sol::property([mm](const MapMarkerRef& r) { return mm(r).Range; }, [mm](const MapMarkerRef& r, float v) { mm(r).Range = std::max(v, 0.0f); }),
            "edge", sol::property([mm](const MapMarkerRef& r) { return mm(r).Edge; }, [mm](const MapMarkerRef& r, bool v) { mm(r).Edge = v; }),
            "visible", sol::property([mm](const MapMarkerRef& r) { return mm(r).Visible; }, [mm](const MapMarkerRef& r, bool v) { mm(r).Visible = v; }));
        lua.new_usertype<NavLinkRef>("NavLink", sol::no_constructor,
            "end_point", sol::property(                       // in the entity's space
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().End; },
                [](const NavLinkRef& n, const glm::vec3& v) { n.E.Get<NavLinkComponent>().End = v; }),
            "to", sol::property(                              // the end in the world
                [](const NavLinkRef& n) { return glm::vec3(n.E.Owner->GetWorldMatrix(n.E.Handle) * glm::vec4(n.E.Get<NavLinkComponent>().End, 1.0f)); },
                [](const NavLinkRef& n, const glm::vec3& v) {
                    n.E.Get<NavLinkComponent>().End = glm::vec3(glm::inverse(n.E.Owner->GetWorldMatrix(n.E.Handle)) * glm::vec4(v, 1.0f)); }),
            "from", sol::readonly_property([](const NavLinkRef& n) { n.E.Get<NavLinkComponent>(); return glm::vec3(n.E.Owner->GetWorldMatrix(n.E.Handle)[3]); }),
            "bidirectional", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Bidirectional; },
                [](const NavLinkRef& n, bool v) { n.E.Get<NavLinkComponent>().Bidirectional = v; }),
            "cost", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Cost; },
                [](const NavLinkRef& n, float v) { n.E.Get<NavLinkComponent>().Cost = std::max(v, 0.0f); }),
            "kind", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Kind; },
                [](const NavLinkRef& n, const std::string& v) { n.E.Get<NavLinkComponent>().Kind = v; }),
            "enabled", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Enabled; },
                [](const NavLinkRef& n, bool v) { n.E.Get<NavLinkComponent>().Enabled = v; }),
            // doors: a closed door stays in paths (walkers wait at it); auto_open = a walker arriving asks it to open
            "door", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().Door; },
                [](const NavLinkRef& n, bool v) { n.E.Get<NavLinkComponent>().Door = v; }),
            "auto_open", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().AutoOpen; },
                [](const NavLinkRef& n, bool v) { auto& c = n.E.Get<NavLinkComponent>(); c.AutoOpen = v; if (v) c.Door = true; }),
            "open_delay", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().OpenDelay; },
                [](const NavLinkRef& n, float v) { n.E.Get<NavLinkComponent>().OpenDelay = std::max(v, 0.0f); }),
            "hold_open", sol::property(
                [](const NavLinkRef& n) { return n.E.Get<NavLinkComponent>().HoldOpen; },
                [](const NavLinkRef& n, float v) { n.E.Get<NavLinkComponent>().HoldOpen = std::max(v, 0.0f); }),
            "open", sol::readonly_property([](const NavLinkRef& n) -> bool { return n.E.Get<NavLinkComponent>().Enabled; }),
            // walkers waiting at it now (BT move_to agents and request_open callers this frame)
            "waiting", sol::readonly_property([this](const NavLinkRef& n) -> int { n.E.Get<NavLinkComponent>(); auto it = Doors.find(n.E.Handle); return it == Doors.end() ? 0 : it->second.WaitingNow; }),
            // request_open(): as a walker arriving: an auto_open door opens open_delay seconds later; true if it is open now
            "request_open", [this](const NavLinkRef& n) -> bool { n.E.Get<NavLinkComponent>(); DoorWaiting(n.E.Handle); return n.E.Get<NavLinkComponent>().Enabled; });
#define MDB_WATER_FLOAT(name, field, lo, hi) \
            name, sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().field; }, \
                                [](const WaterRef& w, float x) { w.E.Get<WaterComponent>().field = std::clamp(x, lo, hi); })
        lua.new_usertype<WaterRef>("Water", sol::no_constructor,
            "width", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().Size.x; },
                                   [](const WaterRef& w, float v) { w.E.Get<WaterComponent>().Size.x = std::max(v, 0.01f); }),
            "length", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().Size.y; },
                                    [](const WaterRef& w, float v) { w.E.Get<WaterComponent>().Size.y = std::max(v, 0.01f); }),
            MDB_WATER_FLOAT("depth", Depth, 0.01f, 1e4f),
            MDB_WATER_FLOAT("density", Density, 0.0f, 100.0f),
            MDB_WATER_FLOAT("drag", Drag, 0.0f, 100.0f),
            MDB_WATER_FLOAT("angular_drag", AngularDrag, 0.0f, 100.0f),
            "current", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().Current; },
                                     [](const WaterRef& w, const glm::vec3& v) { w.E.Get<WaterComponent>().Current = v; }),
            "follow_material", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().FollowMaterial; },
                                             [](const WaterRef& w, bool v) { w.E.Get<WaterComponent>().FollowMaterial = v; }),
            "wave_direction", sol::property(
                [](const WaterRef& w) { const glm::vec2 d = w.E.Get<WaterComponent>().WaveDirection; return glm::vec3(d.x, 0.0f, d.y); },
                [](const WaterRef& w, const glm::vec3& v) { w.E.Get<WaterComponent>().WaveDirection = { v.x, v.z }; }),
            MDB_WATER_FLOAT("wavelength", Wavelength, 0.01f, 1e4f),
            MDB_WATER_FLOAT("wave_height", WaveHeight, 0.0f, 100.0f),
            MDB_WATER_FLOAT("wave_speed", WaveSpeed, -100.0f, 100.0f),
            MDB_WATER_FLOAT("caustics", Caustics, 0.0f, 10.0f),
            MDB_WATER_FLOAT("caustic_size", CausticSize, 0.05f, 100.0f),
            MDB_WATER_FLOAT("caustic_speed", CausticSpeed, -100.0f, 100.0f),
            "splashes", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().Splashes; },
                                      [](const WaterRef& w, bool v) { w.E.Get<WaterComponent>().Splashes = v; }),
            MDB_WATER_FLOAT("splash_speed", SplashSpeed, 0.0f, 1e3f),
            "splash_sound", sol::property([](const WaterRef& w) { return w.E.Get<WaterComponent>().SplashSound; },
                                          [](const WaterRef& w, const std::string& v) { w.E.Get<WaterComponent>().SplashSound = v; }));
#undef MDB_WATER_FLOAT
        // e.spline: points (the entity's space; a list), closed, count, length (metres, in the world), point(i) /
        // set_point(i, pos) / add_point(pos [, before]) / remove_point(i) (world positions, 1-based; a bad index is an
        // error), local_point(i), sample(d) / tangent(d) (d metres along), closest(pos) = { distance, point, tangent,
        // gap, offset (+ = to the right) }
        auto splineOf = [](const SplineRef& s) -> SplineComponent& {
            if (!s.E.Valid() || !s.E.Has<SplineComponent>()) throw std::runtime_error("spline: the entity has no spline");
            return s.E.Get<SplineComponent>();
        };
        auto splineIndex = [](const SplineComponent& sc, int i, bool end) {
            const int n = (int)sc.Points.size() + (end ? 1 : 0);
            if (i < 1 || i > n) throw std::runtime_error("spline: point " + std::to_string(i) + " out of 1.." + std::to_string(n));
            return (size_t)(i - 1);
        };
        lua.new_usertype<SplineRef>("Spline", sol::no_constructor,
            "points", sol::property(
                [this, splineOf](const SplineRef& s) {
                    sol::table t = Lua->create_table();
                    for (const glm::vec3& p : splineOf(s).Points) t.add(p);
                    return t;
                },
                [splineOf](const SplineRef& s, sol::table t) {
                    std::vector<glm::vec3> pts;
                    for (size_t i = 1; i <= t.size(); i++) {
                        auto p = t.get<sol::optional<glm::vec3>>(i);
                        if (!p) throw std::runtime_error("spline.points: entry " + std::to_string(i) + " is not a vec3");
                        pts.push_back(*p);
                    }
                    splineOf(s).Points = std::move(pts);
                }),
            "closed", sol::property([splineOf](const SplineRef& s) { return splineOf(s).Closed; },
                                    [splineOf](const SplineRef& s, bool v) { splineOf(s).Closed = v; }),
            "count", sol::readonly_property([splineOf](const SplineRef& s) { return (int)splineOf(s).Points.size(); }),
            "length", sol::readonly_property([splineOf](const SplineRef& s) {
                splineOf(s);
                return SplineWorldCurve(*s.E.Owner, s.E.Handle).Length;
            }),
            "point", [splineOf, splineIndex](const SplineRef& s, int i) {
                const SplineComponent& sc = splineOf(s);
                return glm::vec3(s.E.Owner->GetWorldMatrix(s.E.Handle) * glm::vec4(sc.Points[splineIndex(sc, i, false)], 1.0f));
            },
            "local_point", [splineOf, splineIndex](const SplineRef& s, int i) {
                const SplineComponent& sc = splineOf(s);
                return sc.Points[splineIndex(sc, i, false)];
            },
            "set_point", [splineOf, splineIndex](const SplineRef& s, int i, const glm::vec3& p) {
                SplineComponent& sc = splineOf(s);
                sc.Points[splineIndex(sc, i, false)] = glm::vec3(glm::inverse(s.E.Owner->GetWorldMatrix(s.E.Handle)) * glm::vec4(p, 1.0f));
            },
            "add_point", [splineOf, splineIndex](const SplineRef& s, const glm::vec3& p, sol::optional<int> before) {
                SplineComponent& sc = splineOf(s);
                const size_t at = before ? splineIndex(sc, *before, true) : sc.Points.size();
                sc.Points.insert(sc.Points.begin() + at, glm::vec3(glm::inverse(s.E.Owner->GetWorldMatrix(s.E.Handle)) * glm::vec4(p, 1.0f)));
                return (int)at + 1;
            },
            "remove_point", [splineOf, splineIndex](const SplineRef& s, int i) {
                SplineComponent& sc = splineOf(s);
                sc.Points.erase(sc.Points.begin() + splineIndex(sc, i, false));
            },
            "sample", [splineOf](const SplineRef& s, float d) {
                splineOf(s);
                return SplineAt(SplineWorldCurve(*s.E.Owner, s.E.Handle), d).Position;
            },
            "tangent", [splineOf](const SplineRef& s, float d) {
                splineOf(s);
                return SplineAt(SplineWorldCurve(*s.E.Owner, s.E.Handle), d).Tangent;
            },
            "closest", [this, splineOf](const SplineRef& s, const glm::vec3& p) -> sol::object {
                splineOf(s);
                SplineHit h;
                if (!SplineClosest(SplineWorldCurve(*s.E.Owner, s.E.Handle), p, h)) return sol::make_object(*Lua, sol::lua_nil);
                return sol::make_object(*Lua, Lua->create_table_with("distance", h.Distance, "point", h.Point, "tangent", h.Tangent,
                    "gap", h.Gap, "offset", h.Offset));
            });
        // e.road: kind ("road" / "river"), width, lift, conform, step, uv_length, falloff, depth, flow; read-only
        // triangles, vertex_count; vertex(i) (world, 1-based); carve([terrain]) -> height samples changed
        auto roadOf = [](const RoadRef& r) -> RoadComponent& {
            if (!r.E.Valid() || !r.E.Has<RoadComponent>()) throw std::runtime_error("road: the entity has no road");
            return r.E.Get<RoadComponent>();
        };
        auto builtRoad = [roadOf](const RoadRef& r) -> const Mesh* {
            roadOf(r);
            r.E.Owner->UpdateRoads();
            return dynamic_cast<const Mesh*>(roadOf(r).Built.get());
        };
#define MDB_ROAD_FLOAT(name, field, lo, hi) \
            name, sol::property([roadOf](const RoadRef& r) { return roadOf(r).field; }, \
                                [roadOf](const RoadRef& r, float x) { roadOf(r).field = std::clamp(x, lo, hi); })
        lua.new_usertype<RoadRef>("Road", sol::no_constructor,
            "kind", sol::property([roadOf](const RoadRef& r) { return std::string(RoadKindName(roadOf(r).Kind)); },
                [roadOf](const RoadRef& r, const std::string& v) {
                    if (!RoadKindFromName(v, roadOf(r).Kind)) throw std::runtime_error("road.kind: unknown kind '" + v + "' (road, river)");
                }),
            MDB_ROAD_FLOAT("width", Width, 0.01f, 1e4f),
            MDB_ROAD_FLOAT("lift", Lift, -100.0f, 100.0f),
            "conform", sol::property([roadOf](const RoadRef& r) { return roadOf(r).Conform; },
                                     [roadOf](const RoadRef& r, bool v) { roadOf(r).Conform = v; }),
            MDB_ROAD_FLOAT("step", Step, 0.25f, 10.0f),
            MDB_ROAD_FLOAT("uv_length", UVLength, 0.01f, 1e4f),
            MDB_ROAD_FLOAT("falloff", Falloff, 0.0f, 1e3f),
            MDB_ROAD_FLOAT("depth", Depth, 0.01f, 1e3f),
            MDB_ROAD_FLOAT("flow", Flow, -1e3f, 1e3f),
            "triangles", sol::readonly_property([builtRoad](const RoadRef& r) { const Mesh* m = builtRoad(r); return m ? (int)m->TriangleCount() : 0; }),
            "vertex_count", sol::readonly_property([builtRoad](const RoadRef& r) { const Mesh* m = builtRoad(r); return m ? (int)m->Vertices().size() : 0; }),
            "vertex", [builtRoad](const RoadRef& r, int i) {
                const Mesh* m = builtRoad(r);
                const int n = m ? (int)m->Vertices().size() : 0;
                if (i < 1 || i > n) throw std::runtime_error("road.vertex: " + std::to_string(i) + " out of 1.." + std::to_string(n));
                return glm::vec3(r.E.Owner->GetWorldMatrix(r.E.Handle) * glm::vec4(m->Vertices()[i - 1].Position, 1.0f));
            },
            "carve", [roadOf](const RoadRef& r, sol::optional<ScriptEntity> terrain) {
                roadOf(r);
                return CarveTerrain(*r.E.Owner, r.E.Handle, terrain ? terrain->Handle : entt::null);
            });
#undef MDB_ROAD_FLOAT
        // water.at(pos [, above]) = { water, surface, depth, normal } for the water whose column holds pos (up to `above`
        // metres over its surface), else nil; water.height(pos) = the surface height over pos (waves included) or nil
        sol::table waterT = lua.create_named_table("water");
        waterT.set_function("at", [this](const glm::vec3& p, sol::optional<float> above) -> sol::object {
            WaterSample s;
            if (!ActiveScene || !WaterAt(*ActiveScene, p, s, std::max(above.value_or(0.0f), 0.0f))) return sol::make_object(*Lua, sol::lua_nil);
            sol::table t = Lua->create_table();
            t["water"] = MakeEntity(s.Water);
            t["surface"] = s.SurfaceY;
            t["depth"] = s.Depth;
            t["normal"] = s.Normal;
            t["current"] = s.Current;
            return t;
        });
        waterT.set_function("height", [this](const glm::vec3& p) -> sol::optional<float> {
            WaterSample s;
            if (!ActiveScene || !WaterAt(*ActiveScene, p, s, 0.0f, true)) return sol::nullopt;
            return s.SurfaceY;
        });
        // Lip sync (LipSyncComponent): the mouth follows a voice
        auto cuesToLua = [this](const std::shared_ptr<const std::vector<LipSyncCue>>& cues) -> sol::object {
            if (!cues) return sol::make_object(*Lua, sol::lua_nil);
            sol::table t = Lua->create_table();
            int i = 1;
            for (const LipSyncCue& c : *cues)
                t[i++] = Lua->create_table_with("start", c.Start, "end", c.End, "value", std::string(1, c.Viseme));
            return t;
        };
        auto cuesFromLua = [](const sol::table& t) {
            auto cues = std::make_shared<std::vector<LipSyncCue>>();
            for (auto& [k, v] : t) {
                if (!v.is<sol::table>()) throw std::runtime_error("cues: each cue is { start, end, value }");
                sol::table c = v.as<sol::table>();
                LipSyncCue cue;
                cue.Start = c.get<sol::optional<float>>("start").value_or(0.0f);
                cue.End = c.get<sol::optional<float>>("end").value_or(cue.Start);
                const std::string val = c.get<sol::optional<std::string>>("value").value_or("X");
                if (val.size() != 1 || !LipSync::IsViseme(val[0])) throw std::runtime_error("cues: unknown viseme '" + val + "'");
                cue.Viseme = val[0];
                if (cue.End > cue.Start) cues->push_back(cue);
            }
            std::stable_sort(cues->begin(), cues->end(), [](const LipSyncCue& a, const LipSyncCue& b) { return a.Start < b.Start; });
            return cues;
        };
        lua.new_usertype<LipSyncRef>("LipSync", sol::no_constructor,
            "source", sol::property(             // the entity whose Audio Source it follows ("" = its own)
                [](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Source; },
                [](const LipSyncRef& l, const std::string& v) { l.E.Get<LipSyncComponent>().Source = v; }),
            "strength", sol::property(
                [](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Strength; },
                [](const LipSyncRef& l, float v) { l.E.Get<LipSyncComponent>().Strength = std::clamp(v, 0.0f, 4.0f); }),
            "smoothing", sol::property(          // seconds the mouth takes to move to a new shape
                [](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Smoothing; },
                [](const LipSyncRef& l, float v) { l.E.Get<LipSyncComponent>().Smoothing = std::clamp(v, 0.0f, 1.0f); }),
            "auto", sol::property(               // analyse sounds that have no .lipsync.json
                [](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Auto; },
                [](const LipSyncRef& l, bool v) { l.E.Get<LipSyncComponent>().Auto = v; }),
            // the visemes' shapes set here (a copy; assign a whole table: { A = { closed = 1 } }); others use the defaults
            "visemes", sol::property(
                [this](const LipSyncRef& l) {
                    sol::table t = Lua->create_table();
                    for (const auto& v : l.E.Get<LipSyncComponent>().Visemes) {
                        sol::table s = Lua->create_table();
                        for (const auto& [name, w] : v.Shapes) s[name] = w;
                        t[std::string(1, v.Viseme)] = s;
                    }
                    return t;
                },
                [](const LipSyncRef& l, sol::table t) { l.E.Get<LipSyncComponent>().Visemes = LuaVisemes(t); }),
            // the shapes a viseme sets on this model now: { shape = weight } (its own, else the defaults found on the model)
            "shapes", [this](const LipSyncRef& l, const std::string& viseme) {
                if (viseme.size() != 1 || !LipSync::IsViseme(viseme[0])) throw std::runtime_error("shapes: unknown viseme '" + viseme + "'");
                const auto& ls = l.E.Get<LipSyncComponent>();
                sol::table t = Lua->create_table();
                const Model* model = l.E.Has<MeshRendererComponent>() ? dynamic_cast<const Model*>(l.E.Get<MeshRendererComponent>().Geometry.get()) : nullptr;
                if (!model) return t;
                for (const auto& [names, w] : LipShapesOf(ls, viseme[0]))
                    if (const int i = LipShapeTarget(*model, names); i >= 0) t[model->MorphNames()[i]] = w;
                return t;
            },
            "viseme", sol::readonly_property([](const LipSyncRef& l) { return std::string(1, l.E.Get<LipSyncComponent>().Viseme); }),
            "time", sol::readonly_property([](const LipSyncRef& l) { return l.E.Get<LipSyncComponent>().Time; }),
            "speaking", sol::readonly_property([this](const LipSyncRef& l) {   // a line is being followed
                const auto& ls = l.E.Get<LipSyncComponent>();
                if (ls.Own) return true;
                auto& reg = l.E.Owner->Registry();
                entt::entity src = l.E.Handle;
                if (!ls.Source.empty()) {
                    src = entt::null;
                    for (auto [o, tag] : reg.view<TagComponent>().each()) if (tag.Tag == ls.Source) { src = o; break; }
                }
                float t = 0.0f;
                return src != entt::null && Audio && reg.all_of<AudioSourceComponent>(src) && Audio->SourceTime(src, t);
            }),
            // speak(sound, { volume, bus = "voice" }): play the sound at the entity and move the mouth with it; returns the
            // line's length in seconds (by its cues)
            "speak", [this](const LipSyncRef& l, const std::string& sound, sol::optional<sol::table> opts) {
                float volume = 1.0f;
                AudioBus bus = AudioBus::Voice;
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                        if (key != "volume" && key != "bus") throw std::runtime_error("speak: unknown key '" + key + "'");
                    }
                    volume = opts->get<sol::optional<float>>("volume").value_or(1.0f);
                    if (auto b = opts->get<sol::optional<std::string>>("bus")) bus = LuaAudioBus(*b);
                }
                auto& ls = l.E.Get<LipSyncComponent>();
                ls.Cues = LipCuesFor(sound, ls.Auto);
                ls.Sound = sound;
                ls.Time = 0.0f;
                ls.Own = true;
                if (Audio) Audio->PlayAt(sound, glm::vec3(l.E.Owner->GetWorldMatrix(l.E.Handle)[3]), volume, 1.0f, bus);
                return ls.Cues && !ls.Cues->empty() ? ls.Cues->back().End : 0.0f;
            },
            // play_cues(cues | "path.lipsync.json"): move the mouth by cues without a sound
            "play_cues", [this, cuesFromLua](const LipSyncRef& l, sol::object cues) {
                auto& ls = l.E.Get<LipSyncComponent>();
                if (cues.is<sol::table>()) ls.Cues = cuesFromLua(cues.as<sol::table>());
                else if (cues.is<std::string>()) {
                    const std::string path = cues.as<std::string>();
                    std::ifstream in(std::filesystem::u8path(Mounts::File(AssetDir, path)), std::ios::binary);
                    if (!in) throw std::runtime_error("play_cues: can't read '" + path + "'");
                    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    auto c = std::make_shared<std::vector<LipSyncCue>>();
                    std::string error;
                    if (!LipSync::ParseCues(text, *c, &error)) throw std::runtime_error("play_cues: " + path + ": " + error);
                    ls.Cues = c;
                }
                else throw std::runtime_error("play_cues: a cue list or a .lipsync.json path");
                ls.Sound.clear();
                ls.Time = 0.0f;
                ls.Own = true;
                return ls.Cues->empty() ? 0.0f : ls.Cues->back().End;
            },
            "stop", [](const LipSyncRef& l) { auto& ls = l.E.Get<LipSyncComponent>(); ls.Own = false; ls.Cues.reset(); ls.Sound.clear(); });
        {
            // Retargeting (Model::RetargetClipsFrom): clips made for another skeleton baked into an entity's model
            sol::table rt = lua.create_named_table("retarget");
            rt.set_function("part", [](const std::string& bone) { return Model::HumanoidPart(bone); });
            auto modelOf = [](const ScriptEntity& e) -> Model* {
                if (!e.Valid() || !e.Has<MeshRendererComponent>()) throw std::runtime_error("retarget: the entity has no mesh");
                Model* m = const_cast<Model*>(dynamic_cast<const Model*>(e.Get<MeshRendererComponent>().Geometry.get()));
                if (!m || !m->IsSkinned()) throw std::runtime_error("retarget: the entity's mesh is not an animated model");
                return m;
            };
            auto options = [](sol::optional<sol::table> opts, const char* fn) {
                Model::RetargetOptions o;
                if (!opts) return o;
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    static const char* known[] = { "map", "auto", "prefix", "only", "fps" };
                    if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                        throw std::runtime_error(std::string(fn) + ": unknown key '" + key + "'");
                }
                if (auto m = opts->get<sol::optional<sol::table>>("map"))
                    for (auto& [s, t] : *m) {
                        if (!s.is<std::string>() || !t.is<std::string>()) throw std::runtime_error(std::string(fn) + ": map entries are source = bone");
                        o.Map.emplace_back(s.as<std::string>(), t.as<std::string>());
                    }
                o.AutoMap = opts->get<sol::optional<bool>>("auto").value_or(true);
                o.Prefix = opts->get<sol::optional<std::string>>("prefix").value_or("");
                if (auto only = opts->get<sol::optional<sol::table>>("only"))
                    for (auto& [k2, v2] : *only) if (v2.is<std::string>()) o.Only.push_back(v2.as<std::string>());
                o.Fps = opts->get<sol::optional<float>>("fps").value_or(o.Fps);
                return o;
            };
            auto reportToLua = [this](const Model::RetargetReport& r) {
                sol::table map = Lua->create_table(), unmapped = Lua->create_table();
                for (const auto& [s, t] : r.Map) map[s] = t;
                for (size_t i = 0; i < r.Unmapped.size(); i++) unmapped[i + 1] = r.Unmapped[i];
                return Lua->create_table_with("map", map, "matched", (int)r.Map.size(), "unmapped", unmapped,
                    "height_ratio", r.HeightRatio, "clips", r.Clips);
            };
            // map(e, file [, { map, auto }]): the bone map without adding clips
            rt.set_function("map", [this, modelOf, options, reportToLua](const ScriptEntity& e, const std::string& file, sol::optional<sol::table> opts) {
                Model* m = modelOf(e);
                Model::RetargetOptions o = options(opts, "retarget.map");
                o.MapOnly = true;
                Model::RetargetReport r;
                std::string error;
                m->RetargetClipsFrom(Mounts::File(AssetDir, file), o, &error, &r);
                if (!error.empty()) throw std::runtime_error("retarget.map: " + file + ": " + error);
                return reportToLua(r);
            });
            // clips(e, file [, { map, auto, prefix, only, fps }]): bake the file's clips into the model (every entity using it
            // gets them); returns how many, and the report
            rt.set_function("clips", [this, modelOf, options, reportToLua](const ScriptEntity& e, const std::string& file, sol::optional<sol::table> opts) {
                Model* m = modelOf(e);
                Model::RetargetReport r;
                std::string error;
                const int n = m->RetargetClipsFrom(Mounts::File(AssetDir, file), options(opts, "retarget.clips"), &error, &r);
                if (!error.empty()) throw std::runtime_error("retarget.clips: " + file + ": " + error);
                return std::make_tuple(n, reportToLua(r));
            });
        }
        {
            sol::table ls = lua.create_named_table("lipsync");
            // cues(sound [, analyze = true]): its .lipsync.json, else (analyze) cues from the sound itself; nil when none
            ls.set_function("cues", [this, cuesToLua](const std::string& sound, sol::optional<bool> analyze) {
                return cuesToLua(LipCuesFor(sound, analyze.value_or(true)));
            });
            // analyze(sound): cues from the sound itself, even when it has a .lipsync.json
            ls.set_function("analyze", [this, cuesToLua](const std::string& sound) { return cuesToLua(LipCuesFor(sound, true, false)); });
            // the viseme at a time in a cue list ("X" outside them)
            ls.set_function("viseme_at", [cuesFromLua](sol::table cues, float t) { return std::string(1, LipSync::VisemeAt(*cuesFromLua(cues), t)); });
            ls.set_function("visemes", [this]() {
                sol::table t = Lua->create_table();
                for (int i = 0; LipSync::kVisemes[i]; i++) t[i + 1] = std::string(1, LipSync::kVisemes[i]);
                return t;
            });
            // the default shapes of a viseme: { "open|jawOpen|...": weight } (alternatives: the first a model has is used)
            ls.set_function("default_shapes", [this](const std::string& viseme) {
                if (viseme.size() != 1 || !LipSync::IsViseme(viseme[0])) throw std::runtime_error("default_shapes: unknown viseme '" + viseme + "'");
                sol::table t = Lua->create_table();
                for (const auto& [names, w] : LipSync::DefaultShapes(viseme[0])) t[names] = w;
                return t;
            });
        }
        // e.perception: the settings (as add_perception), read-only known / heard, awareness(target), forget([target])
        {
            auto pc = [](const PerceptionRef& r) -> PerceptionComponent& { return r.E.Get<PerceptionComponent>(); };
            auto knownTable = [this](const PerceptionRef& r, bool noticedOnly) {
                auto& p = r.E.Get<PerceptionComponent>();
                sol::table out = Lua->create_table();
                int n = 0;
                for (const PerceivedTarget& k : p.Known) {
                    if (noticedOnly && !k.Noticed) continue;
                    const entt::entity te = ActiveScene->FindByID(k.Target);
                    if (te == entt::null) continue;
                    if (noticedOnly) { out[++n] = MakeEntity(te); continue; }
                    out[++n] = Lua->create_table_with("target", MakeEntity(te), "awareness", k.Awareness, "visibility", k.Visibility,
                        "seen", k.Seen, "noticed", k.Noticed, "position", k.Position, "since", p.Clock - k.LastSensed);
                }
                return out;
            };
            lua.new_usertype<PerceptionRef>("Perception", sol::no_constructor,
                "enabled", sol::property([pc](const PerceptionRef& r) { return pc(r).Enabled; }, [pc](const PerceptionRef& r, bool v) { pc(r).Enabled = v; }),
                "team", sol::property([pc](const PerceptionRef& r) { return pc(r).Team; }, [pc](const PerceptionRef& r, const std::string& v) { pc(r).Team = v; }),
                "sight", sol::property([pc](const PerceptionRef& r) { return pc(r).Sight; }, [pc](const PerceptionRef& r, bool v) { pc(r).Sight = v; }),
                "sight_range", sol::property([pc](const PerceptionRef& r) { return pc(r).SightRange; }, [pc](const PerceptionRef& r, float v) { pc(r).SightRange = std::max(v, 0.0f); }),
                "sight_angle", sol::property([pc](const PerceptionRef& r) { return pc(r).SightAngle; }, [pc](const PerceptionRef& r, float v) { pc(r).SightAngle = std::clamp(v, 0.0f, 360.0f); }),
                "near_range", sol::property([pc](const PerceptionRef& r) { return pc(r).NearRange; }, [pc](const PerceptionRef& r, float v) { pc(r).NearRange = std::max(v, 0.0f); }),
                "eye_height", sol::property([pc](const PerceptionRef& r) { return pc(r).EyeHeight; }, [pc](const PerceptionRef& r, float v) { pc(r).EyeHeight = v; }),
                "target_height", sol::property([pc](const PerceptionRef& r) { return pc(r).TargetHeight; }, [pc](const PerceptionRef& r, float v) { pc(r).TargetHeight = std::max(v, 0.0f); }),
                "notice", sol::property([pc](const PerceptionRef& r) { return pc(r).Notice; }, [pc](const PerceptionRef& r, float v) { pc(r).Notice = std::max(v, 0.01f); }),
                "hearing", sol::property([pc](const PerceptionRef& r) { return pc(r).Hearing; }, [pc](const PerceptionRef& r, bool v) { pc(r).Hearing = v; }),
                "hearing_scale", sol::property([pc](const PerceptionRef& r) { return pc(r).HearingScale; }, [pc](const PerceptionRef& r, float v) { pc(r).HearingScale = std::max(v, 0.0f); }),
                "memory", sol::property([pc](const PerceptionRef& r) { return pc(r).Memory; }, [pc](const PerceptionRef& r, float v) { pc(r).Memory = std::max(v, 0.0f); }),
                // { { target, awareness, visibility, seen, noticed, position, since } } (since: seconds since last seen or heard)
                "known", sol::readonly_property([knownTable](const PerceptionRef& r) { return knownTable(r, false); }),
                "noticed", sol::readonly_property([knownTable](const PerceptionRef& r) { return knownTable(r, true); }),   // entities
                // the last noise heard: { position, since, count } or nil
                "heard", sol::readonly_property([this](const PerceptionRef& r) -> sol::object {
                    const auto& p = r.E.Get<PerceptionComponent>();
                    if (p.HeardTime < 0.0f) return sol::make_object(*Lua, sol::lua_nil);
                    return sol::make_object(*Lua, Lua->create_table_with("position", p.HeardPosition, "since", p.Clock - p.HeardTime, "count", p.Heard));
                }),
                "awareness", [](const PerceptionRef& r, const ScriptEntity& t) -> float {
                    const auto* id = t.Valid() ? t.Owner->Registry().try_get<IDComponent>(t.Handle) : nullptr;
                    if (!id) return 0.0f;
                    for (const PerceivedTarget& k : r.E.Get<PerceptionComponent>().Known) if (k.Target == id->ID) return k.Awareness;
                    return 0.0f;
                },
                "forget", [](const PerceptionRef& r, sol::optional<ScriptEntity> t) {
                    auto& known = r.E.Get<PerceptionComponent>().Known;
                    if (!t) { known.clear(); return; }
                    const auto* id = t->Valid() ? t->Owner->Registry().try_get<IDComponent>(t->Handle) : nullptr;
                    if (id) known.erase(std::remove_if(known.begin(), known.end(), [&](const PerceivedTarget& k) { return k.Target == id->ID; }), known.end());
                });
        }
        lua.new_usertype<ReverbZoneRef>("ReverbZone", sol::no_constructor,
            "size", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().Size; },
                [](const ReverbZoneRef& z, const glm::vec3& v) { z.E.Get<ReverbZoneComponent>().Size = glm::max(v, glm::vec3(0.01f)); }),
            "blend_distance", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().BlendDistance; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().BlendDistance = std::max(v, 0.0f); }),
            "wet", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().Wet; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().Wet = std::clamp(v, 0.0f, 1.0f); }),
            "room", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().Room; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().Room = std::clamp(v, 0.0f, 1.0f); }),
            "damping", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().Damping; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().Damping = std::clamp(v, 0.0f, 1.0f); }),
            "echo_wet", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().EchoWet; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().EchoWet = std::clamp(v, 0.0f, 1.0f); }),
            "echo_delay", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().EchoDelay; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().EchoDelay = std::clamp(v, 0.01f, 2.0f); }),
            "echo_decay", sol::property(
                [](const ReverbZoneRef& z) { return z.E.Get<ReverbZoneComponent>().EchoDecay; },
                [](const ReverbZoneRef& z, float v) { z.E.Get<ReverbZoneComponent>().EchoDecay = std::clamp(v, 0.0f, 0.95f); }));
        lua.new_usertype<ProbeRef>("ReflectionProbe", sol::no_constructor,
            "size", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Size; },
                [](const ProbeRef& p, const glm::vec3& v) { p.E.Get<ReflectionProbeComponent>().Size = glm::max(v, glm::vec3(0.01f)); }),
            "blend_distance", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().BlendDistance; },
                [](const ProbeRef& p, float v) { p.E.Get<ReflectionProbeComponent>().BlendDistance = std::max(v, 0.0f); }),
            "box_projection", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().BoxProjection; },
                [](const ProbeRef& p, bool v) { p.E.Get<ReflectionProbeComponent>().BoxProjection = v; }),
            "intensity", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Intensity; },
                [](const ProbeRef& p, float v) { p.E.Get<ReflectionProbeComponent>().Intensity = std::max(v, 0.0f); }),
            "diffuse", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Diffuse; },
                [](const ProbeRef& p, bool v) { p.E.Get<ReflectionProbeComponent>().Diffuse = v; }),
            // realtime: captured again and again while running (faces_per_frame 1..6 a frame, interval seconds apart)
            "realtime", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Realtime; },
                [](const ProbeRef& p, bool v) { p.E.Get<ReflectionProbeComponent>().Realtime = v; }),
            "faces_per_frame", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().FacesPerFrame; },
                [](const ProbeRef& p, int v) { p.E.Get<ReflectionProbeComponent>().FacesPerFrame = std::clamp(v, 1, 6); }),
            "interval", sol::property(
                [](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Interval; },
                [](const ProbeRef& p, float v) { p.E.Get<ReflectionProbeComponent>().Interval = std::max(v, 0.0f); }),
            "updates", sol::readonly_property([](const ProbeRef& p) { return p.E.Get<ReflectionProbeComponent>().Updates; }),   // realtime captures done
            "bake", [](const ProbeRef& p) { p.E.Get<ReflectionProbeComponent>().BakeRequest++; });
        lua.new_usertype<LightVolumeRef>("LightProbeVolume", sol::no_constructor,
            "size", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Size; },
                [](const LightVolumeRef& p, const glm::vec3& v) { p.E.Get<LightProbeVolumeComponent>().Size = glm::max(v, glm::vec3(0.1f)); }),
            "spacing", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Spacing; },
                [](const LightVolumeRef& p, float v) { p.E.Get<LightProbeVolumeComponent>().Spacing = std::max(v, 0.1f); }),
            "blend_distance", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().BlendDistance; },
                [](const LightVolumeRef& p, float v) { p.E.Get<LightProbeVolumeComponent>().BlendDistance = std::max(v, 0.0f); }),
            "intensity", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Intensity; },
                [](const LightVolumeRef& p, float v) { p.E.Get<LightProbeVolumeComponent>().Intensity = std::max(v, 0.0f); }),
            "points", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Points; }),
            "baked", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Done; }),
            "ready", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Ready; }),
            "baking", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Baking; }),
            "validity", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Validity; },
                [](const LightVolumeRef& p, float v) { p.E.Get<LightProbeVolumeComponent>().Validity = std::clamp(v, 0.0f, 1.0f); }),
            "ignore_moving", sol::property(
                [](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().IgnoreMoving; },
                [](const LightVolumeRef& p, bool v) { p.E.Get<LightProbeVolumeComponent>().IgnoreMoving = v; }),
            "invalid", sol::readonly_property([](const LightVolumeRef& p) { return p.E.Get<LightProbeVolumeComponent>().Invalid; }),
            // the baked light at a world point for a surface facing `normal` (default up), as lit.frag reads it; nil
            // outside the box or before a bake. inside(pos): is the grid point nearest pos inside geometry?
            "sample", [](const LightVolumeRef& p, const glm::vec3& pos, sol::optional<glm::vec3> normal) -> sol::optional<glm::vec3> {
                const auto& c = p.E.Get<LightProbeVolumeComponent>();
                glm::vec3 out;
                if (!c.Data || !LightProbeVolumes::Sample(*c.Data, pos, normal.value_or(glm::vec3(0.0f, 1.0f, 0.0f)), out)) return sol::nullopt;
                return out;
            },
            "inside", [](const LightVolumeRef& p, const glm::vec3& pos) -> sol::optional<bool> {
                const auto& c = p.E.Get<LightProbeVolumeComponent>();
                if (!c.Data || c.Data->Invalid.empty()) return sol::nullopt;
                const LightVolumeData& d = *c.Data;
                const glm::vec3 lp = glm::vec3(glm::inverse(d.World) * glm::vec4(pos, 1.0f));
                const glm::vec3 n((float)d.Nx, (float)d.Ny, (float)d.Nz);
                const glm::ivec3 g = glm::ivec3(glm::round(glm::clamp((lp + d.Half) / (2.0f * d.Half), 0.0f, 1.0f) * (n - 1.0f)));
                return d.Invalid[g.x + d.Nx * (g.y + d.Ny * g.z)] != 0;
            },
            "bake", [](const LightVolumeRef& p) { p.E.Get<LightProbeVolumeComponent>().BakeRequest++; });

    }

} // namespace Engine
