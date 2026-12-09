// navigation for scripts: nav.*, navmesh.*, unit cells (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    // ---------------------------------------------------------------- navigation and picking
    bool ScriptEngine::Impl::EnsureNav() {
        if (!Nav || !Physics) return false;
        if (!Nav->IsBaked()) {
            if (NavTried) return false;          // a lazy bake failed already: nav.bake() tries again
            NavTried = true;
            if (!Nav->Bake(*Physics, NavConfig)) return false;
        }
        SyncNavLinks();
        return true;
    }

    void ScriptEngine::Impl::GatherNavLinks(std::vector<NavLinkDef>& links, uint64_t& h) {
        links.clear();
        h = 1469598103934665603ull;
        auto mix = [&](const void* p, size_t n) {
            const uint8_t* b = (const uint8_t*)p;
            for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
        };
        for (auto [e, link] : ActiveScene->Registry().view<NavLinkComponent>().each()) {
            if (!link.Enabled && !link.Door) continue;       // a closed door stays (walkers wait at it)
            const glm::mat4 w = ActiveScene->GetWorldMatrix(e);
            NavLinkDef d;
            d.A = glm::vec3(w[3]);
            d.B = glm::vec3(w * glm::vec4(link.End, 1.0f));
            d.Both = link.Bidirectional;
            d.Cost = link.Cost;
            d.Kind = link.Kind;
            d.Entity = (uint32_t)entt::to_integral(e);
            d.Open = link.Enabled;
            mix(&d.A, sizeof d.A); mix(&d.B, sizeof d.B); mix(&d.Both, 1); mix(&d.Cost, 4); mix(&d.Entity, 4); mix(&d.Open, 1);
            mix(d.Kind.data(), d.Kind.size());
            links.push_back(std::move(d));
        }
    }

    void ScriptEngine::Impl::SyncNavLinks() {
        std::vector<NavLinkDef> links;
        uint64_t h = 0;
        GatherNavLinks(links, h);
        if (h != Nav->LinksHash()) Nav->SetLinks(std::move(links), h);
    }

    bool ScriptEngine::Impl::EnsureNavMesh() {
        if (!NavM || !Physics) return false;
        std::vector<NavLinkDef> links;
        uint64_t h = 0;
        GatherNavLinks(links, h);
        if (!NavM->IsBaked()) {
            if (MeshTried) return false;         // a lazy bake failed already: navmesh.bake() tries again
            MeshTried = true;
            NavM->SetLinks(Physics, std::move(links), h);   // (before the bake: the tiles take them in)
            return NavM->Bake(*Physics, MeshConfig);
        }
        if (h != NavM->LinksHash()) NavM->SetLinks(Physics, std::move(links), h);
        return true;
    }

    void ScriptEngine::Impl::DoorWaiting(entt::entity link) {
        auto* c = ActiveScene->Registry().try_get<NavLinkComponent>(link);
        if (!c) return;
        DoorState& d = Doors[link];
        d.Waiting++;
        d.LastUse = NavClock;
        if (c->Door && c->AutoOpen && !c->Enabled && d.AskedAt < 0.0f) d.AskedAt = NavClock;
    }

    void ScriptEngine::Impl::DoorUsed(entt::entity link) {
        if (!ActiveScene->Registry().all_of<NavLinkComponent>(link)) return;
        Doors[link].LastUse = NavClock;
    }

    void ScriptEngine::Impl::UpdateDoors(float dt) {
        NavClock += dt;
        auto& reg = ActiveScene->Registry();
        for (auto it = Doors.begin(); it != Doors.end();)          // links gone
            if (!reg.valid(it->first) || !reg.all_of<NavLinkComponent>(it->first)) it = Doors.erase(it); else ++it;
        for (auto [e, c] : reg.view<NavLinkComponent>().each()) {
            if (!c.Door && !Doors.count(e)) continue;
            DoorState& d = Doors[e];
            bool byItself = false;
            if (c.Door && c.AutoOpen && !c.Enabled && d.AskedAt >= 0.0f && NavClock >= d.AskedAt + c.OpenDelay) {
                c.Enabled = true;
                d.AutoOpened = true;
                d.LastUse = NavClock;
                byItself = true;
            }
            if (c.Enabled) d.AskedAt = -1.0f;
            if (c.Enabled && d.AutoOpened && d.Waiting == 0 && NavClock > d.LastUse + c.HoldOpen) { c.Enabled = false; byItself = true; }
            if (!c.Enabled) d.AutoOpened = false;
            if (d.Seen && c.Enabled != d.WasOpen)                   // whoever changed it (this, a script, the editor)
                Events.push_back({ c.Enabled ? "nav_link_opened" : "nav_link_closed",
                                   sol::make_object(*Lua, Lua->create_table_with("link", MakeEntity(e), "auto", byItself, "kind", c.Kind)) });
            d.Seen = true;
            d.WasOpen = c.Enabled;
            d.WaitingNow = d.Waiting;
            d.Waiting = 0;
        }
    }

    bool ScriptEngine::Impl::UnitAvoidance(const sol::table& t, std::vector<int>& cells, float& cost) {
        const sol::object avoid = t["avoid_units"];
        const bool block = t.get<sol::optional<bool>>("block_units").value_or(false);
        if (!block && (!avoid.valid() || avoid == sol::lua_nil || (avoid.is<bool>() && !avoid.as<bool>()))) return false;
        cost = block ? 0.0f : (avoid.is<bool>() ? 4.0f : avoid.as<float>());
        if (!block && cost <= 0.0f) return false;
        entt::entity self = entt::null;
        if (auto s = t.get<sol::optional<ScriptEntity>>("self"); s && s->Valid()) self = s->Handle;
        UnitCells(self, t["units"], std::max(t.get<sol::optional<float>>("unit_radius").value_or(0.4f), 0.0f), cells);
        std::sort(cells.begin(), cells.end());
        cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
        return true;
    }

    void ScriptEngine::Impl::UnitCells(entt::entity self, const sol::object& list, float radius, std::vector<int>& out) {
        auto& reg = ActiveScene->Registry();
        auto inSelf = [&](entt::entity e) {
            for (entt::entity p = e; p != entt::null; p = ActiveScene->GetParent(p))
                if (p == self) return true;
            return false;
        };
        auto add = [&](const glm::vec3& p, float r) { Nav->CellsNear(p, r, out); };
        if (list.valid() && list.get_type() == sol::type::table) {    // the caller's own units
            for (auto& [k, v] : list.as<sol::table>()) {
                if (v.is<glm::vec3>()) add(v.as<glm::vec3>(), radius);
                else if (v.is<ScriptEntity>()) {
                    const ScriptEntity& u = v.as<ScriptEntity&>();
                    if (u.Valid() && !inSelf(u.Handle)) add(glm::vec3(ActiveScene->GetWorldMatrix(u.Handle)[3]), radius);
                }
                else throw std::runtime_error("nav: units must be entities or vec3 points");
            }
            return;
        }
        std::vector<entt::entity> seen;
        for (auto [e, c] : reg.view<CharacterControllerComponent>().each()) {
            if (inSelf(e)) continue;
            const glm::mat4 w = ActiveScene->GetWorldMatrix(e);
            add(glm::vec3(w[3]), std::max(c.Radius * glm::length(glm::vec3(w[0])), radius));
            seen.push_back(e);
        }
        for (auto [e, n] : reg.view<NpcComponent>().each()) {
            if (n.Dead || inSelf(e) || std::find(seen.begin(), seen.end(), e) != seen.end()) continue;
            add(glm::vec3(ActiveScene->GetWorldMatrix(e)[3]), radius);
            seen.push_back(e);
        }
        for (auto& [id, r] : NavUnits) {
            const entt::entity e = (entt::entity)id;
            if (!reg.valid(e) || inSelf(e) || std::find(seen.begin(), seen.end(), e) != seen.end()) continue;
            add(glm::vec3(ActiveScene->GetWorldMatrix(e)[3]), r > 0.0f ? r : radius);
        }
    }

    // A ray from the game camera (the primary CameraComponent, as GameSession::UpdateGameCamera picks it)
    // through the point x, y (0..1 of the view, top left origin)
    bool ScriptEngine::Impl::ScreenRay(float x, float y, glm::vec3& origin, glm::vec3& dir) const {
        auto& reg = ActiveScene->Registry();
        entt::entity chosen = entt::null;
        for (auto [e, c] : reg.view<CameraComponent>().each()) {
            if (chosen == entt::null) chosen = e;
            if (c.Primary) { chosen = e; break; }
        }
        if (chosen == entt::null) return false;
        glm::vec3 p, scale;
        glm::quat q;
        Scene::Decompose(ActiveScene->GetWorldMatrix(chosen), p, q, scale);
        const float t = std::tan(glm::radians(reg.get<CameraComponent>(chosen).FOV) * 0.5f);
        origin = p;
        dir = glm::normalize(q * glm::vec3((2.0f * x - 1.0f) * t * ViewAspect, (1.0f - 2.0f * y) * t, -1.0f));
        return true;
    }

    // navmesh.*: the navigation mesh (Navigation/NavMesh), beside the grid's nav.*
    void ScriptEngine::Impl::BindNavMesh() {
        sol::state& lua = *Lua;
        sol::table nm = lua.create_named_table("navmesh");
        auto nil = [this]() { return sol::make_object(*Lua, sol::lua_nil); };
        auto settingsTable = [this](const NavMeshSettings& s) {
            sol::table t = Lua->create_table();
            t["cell_size"] = s.CellSize; t["cell_height"] = s.CellHeight;
            t["agent_radius"] = s.AgentRadius; t["agent_height"] = s.AgentHeight;
            t["max_climb"] = s.MaxClimb; t["max_slope"] = s.MaxSlope; t["tile_size"] = s.TileSize;
            t["min_region"] = s.MinRegion; t["merge_region"] = s.MergeRegion;
            t["max_edge_length"] = s.MaxEdgeLength; t["max_edge_error"] = s.MaxEdgeError;
            t["detail_distance"] = s.DetailDistance; t["detail_error"] = s.DetailError;
            t["auto_rebake"] = s.AutoRebake; t["rebake_interval"] = s.RebakeInterval;
            if (!s.AutoBounds) { t["min"] = s.BoundsMin; t["max"] = s.BoundsMax; }
            return t;
        };
        nm.set_function("bake", [this](sol::optional<sol::table> opts) {
            if (!NavM || !Physics) return 0;
            NavMeshSettings s = SceneMeshConfig;
            if (opts) {
                static const char* kKeys[] = { "cell_size", "cell_height", "agent_radius", "agent_height", "max_climb", "max_slope",
                    "tile_size", "min_region", "merge_region", "max_edge_length", "max_edge_error", "detail_distance", "detail_error",
                    "min", "max", "auto_rebake", "rebake_interval" };
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                    if (std::find_if(std::begin(kKeys), std::end(kKeys), [&](const char* n) { return key == n; }) == std::end(kKeys))
                        throw std::runtime_error("navmesh.bake: unknown key '" + key + "'");
                }
                const sol::table& t = *opts;
                auto num = [&](const char* key, float& out) { out = t.get<sol::optional<float>>(key).value_or(out); };
                num("cell_size", s.CellSize); num("cell_height", s.CellHeight);
                num("agent_radius", s.AgentRadius); num("agent_height", s.AgentHeight);
                num("max_climb", s.MaxClimb); num("max_slope", s.MaxSlope);
                s.TileSize = t.get<sol::optional<int>>("tile_size").value_or(s.TileSize);
                num("min_region", s.MinRegion); num("merge_region", s.MergeRegion);
                num("max_edge_length", s.MaxEdgeLength); num("max_edge_error", s.MaxEdgeError);
                num("detail_distance", s.DetailDistance); num("detail_error", s.DetailError);
                auto mn = t.get<sol::optional<glm::vec3>>("min");
                auto mx = t.get<sol::optional<glm::vec3>>("max");
                if (mn && mx) { s.AutoBounds = false; s.BoundsMin = *mn; s.BoundsMax = *mx; }
                s.AutoRebake = t.get<sol::optional<bool>>("auto_rebake").value_or(s.AutoRebake);
                num("rebake_interval", s.RebakeInterval);
            }
            MeshConfig = s;
            MeshTried = true;
            std::vector<NavLinkDef> links;
            uint64_t h = 0;
            GatherNavLinks(links, h);
            NavM->SetLinks(Physics, std::move(links), h);
            return NavM->Bake(*Physics, s) ? NavM->PolygonCount() : 0;
        });
        nm.set_function("baked", [this]() { return NavM && NavM->IsBaked(); });
        nm.set_function("clear", [this]() { if (NavM) NavM->Clear(); MeshTried = true; });   // stays empty until navmesh.bake
        nm.set_function("settings", [this, settingsTable]() {
            return settingsTable(NavM && NavM->IsBaked() ? NavM->Settings() : MeshConfig);
        });
        nm.set_function("info", [this]() {
            sol::table t = Lua->create_table();
            if (!EnsureNavMesh()) { t["tiles"] = 0; t["polygons"] = 0; t["triangles"] = 0; return t; }
            t["tiles"] = NavM->TileCount();
            t["polygons"] = NavM->PolygonCount();
            t["triangles"] = NavM->TriangleCount();
            t["bake_ms"] = NavM->LastBakeMs();
            t["rebake_ms"] = NavM->LastRebakeMs();
            t["rebakes"] = (int)NavM->RebakeCount();
            t["tiles_built"] = NavM->LastTilesBuilt();
            t["min"] = NavM->BoundsMin();
            t["max"] = NavM->BoundsMax();
            return t;
        });
        nm.set_function("find_path", [this, nil](const glm::vec3& from, const glm::vec3& to, sol::optional<sol::table> opts) -> sol::object {
            if (!EnsureNavMesh()) return nil();
            NavPathOptions o;
            if (opts) {
                static const char* kKeys[] = { "closest", "max_cost", "links", "closed_links", "closed_cost" };
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                    if (std::find_if(std::begin(kKeys), std::end(kKeys), [&](const char* n) { return key == n; }) == std::end(kKeys))
                        throw std::runtime_error("navmesh.find_path: unknown option '" + key + "'");
                }
                const sol::table& t = *opts;
                o.Closest = t.get<sol::optional<bool>>("closest").value_or(o.Closest);
                o.MaxCost = t.get<sol::optional<float>>("max_cost").value_or(o.MaxCost);
                o.Links = t.get<sol::optional<bool>>("links").value_or(true);
                o.ClosedLinks = t.get<sol::optional<bool>>("closed_links").value_or(false);
                o.ClosedCost = t.get<sol::optional<float>>("closed_cost").value_or(o.ClosedCost);
            }
            NavPath path;
            if (!NavM->FindPath(from, to, o, path)) return nil();
            sol::table points = Lua->create_table(), costs = Lua->create_table();
            for (size_t i = 0; i < path.Points.size(); i++) points[i + 1] = path.Points[i];
            for (size_t i = 0; i < path.Costs.size(); i++) costs[i + 1] = path.Costs[i];
            sol::table out = Lua->create_table_with("points", points, "costs", costs, "cost", path.Cost, "complete", path.Complete);
            sol::table links = Lua->create_table();
            for (size_t i = 0; i < path.Links.size(); i++) {
                const NavPathLink& pl = path.Links[i];
                const NavLinkDef& l = NavM->Links()[pl.Link];
                const float cost = path.Costs[pl.Point + 1] - path.Costs[pl.Point];
                sol::table t = Lua->create_table_with("index", pl.Point + 1, "kind", l.Kind, "cost", cost, "reverse", pl.Reverse,
                    "from", path.Points[pl.Point], "to", path.Points[pl.Point + 1]);
                t["open"] = l.Open;
                const entt::entity owner = (entt::entity)l.Entity;
                if (ActiveScene->Registry().valid(owner)) t["entity"] = MakeEntity(owner);
                links[i + 1] = t;
            }
            out["links"] = links;
            return out;
        });
        nm.set_function("nearest", [this, nil](const glm::vec3& p, sol::optional<float> radius) -> sol::object {
            glm::vec3 out;
            if (!EnsureNavMesh() || !NavM->Nearest(p, std::max(radius.value_or(2.0f), 0.0f), out)) return nil();
            return sol::make_object(*Lua, out);
        });
        nm.set_function("raycast", [this](const glm::vec3& a, const glm::vec3& b) -> std::tuple<bool, sol::object, sol::object> {
            glm::vec3 hit(0.0f), n(0.0f);
            if (!EnsureNavMesh()) return { false, sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, sol::lua_nil) };
            const bool clear = NavM->Raycast(a, b, &hit, &n);
            return { clear, sol::make_object(*Lua, hit), sol::make_object(*Lua, n) };
        });
        nm.set_function("random_point", [this, nil](sol::optional<glm::vec3> center, sol::optional<float> radius) -> sol::object {
            glm::vec3 out;
            if (!EnsureNavMesh() || !NavM->RandomPoint(center.value_or(glm::vec3(0.0f)), center ? radius.value_or(5.0f) : 0.0f, out)) return nil();
            return sol::make_object(*Lua, out);
        });
        nm.set_function("rebake", [this](const glm::vec3& mn, const glm::vec3& mx) { return EnsureNavMesh() && NavM->Rebake(*Physics, mn, mx); });
        nm.set_function("links", [this]() {
            sol::table out = Lua->create_table();
            if (!EnsureNavMesh()) return out;
            int i = 1;
            for (size_t k = 0; k < NavM->Links().size(); k++) {
                const NavLinkDef& l = NavM->Links()[k];
                sol::table t = Lua->create_table_with("kind", l.Kind, "from", l.A, "to", l.B, "bidirectional", l.Both,
                    "cost", l.Cost > 0.0f ? l.Cost : glm::length(l.B - l.A), "connected", NavM->LinkConnected((int)k));
                t["open"] = l.Open;
                const entt::entity owner = (entt::entity)l.Entity;
                if (ActiveScene->Registry().valid(owner)) t["entity"] = MakeEntity(owner);
                out[i++] = t;
            }
            return out;
        });
    }

    void ScriptEngine::Impl::BindNavigation() {
        sol::state& lua = *Lua;
        sol::table scene = lua["scene"];
        scene.set_function("screen_ray", [this](float x, float y) -> std::tuple<sol::object, sol::object> {
            glm::vec3 o, d;
            if (!ScreenRay(x, y, o, d)) return { sol::lua_nil, sol::lua_nil };
            return { sol::make_object(*Lua, o), sol::make_object(*Lua, d) };
        });
        // Where a world point is on the view (the inverse of screen_ray): x, y (0..1, top left origin), whether it
        // is in front of the camera and inside the view, and its depth (metres along the view direction).
        // Behind the camera x, y are nil. Health bars and floating text follow units with it.
        scene.set_function("view_aspect", [this]() { return ViewAspect; });   // width / height of the game view
        // Tests: the mean colour (0..1, display values) of the last finished picture round (u, v) (0..1, top left),
        // over a square size wide (share of the width, default 0.02); nil if the app gives no picture
        scene.set_function("screen_color", [this](float u, float v, sol::optional<float> size) -> sol::optional<glm::vec3> {
            if (ScreenCacheFrame != UpdateCount) {       // read back once a frame, however many points are asked for
                ScreenCacheFrame = UpdateCount;
                ScreenCacheW = ScreenCacheH = 0;
                if (!Host || !Host->ScreenPixels(ScreenCache, ScreenCacheW, ScreenCacheH)) ScreenCacheW = ScreenCacheH = 0;
            }
            if (ScreenCacheW <= 0 || ScreenCacheH <= 0) return sol::nullopt;
            const std::vector<uint8_t>& px = ScreenCache;
            const int w = ScreenCacheW, h = ScreenCacheH;
            const int half = std::max(0, (int)(size.value_or(0.02f) * w * 0.5f));
            const int cx = std::clamp((int)(u * w), 0, w - 1), cy = std::clamp((int)((1.0f - v) * h), 0, h - 1);
            glm::dvec3 sum(0.0);
            int n = 0;
            for (int y = std::max(cy - half, 0); y <= std::min(cy + half, h - 1); y++)
                for (int x = std::max(cx - half, 0); x <= std::min(cx + half, w - 1); x++) {
                    const uint8_t* q = &px[((size_t)y * w + x) * 4];
                    sum += glm::dvec3(q[0], q[1], q[2]);
                    n++;
                }
            return glm::vec3(sum / (255.0 * std::max(n, 1)));
        });
        // screen_detail(u, v [, size]): the last finished picture at its full size round (u, v) (top-left origin, size a
        // share of the width): { mean, spread } of the luminance (0..1; spread = standard deviation: how much detail)
        scene.set_function("screen_detail", [this](float u, float v, sol::optional<float> size) -> sol::object {
            std::vector<uint8_t> px;
            int w = 0, h = 0;
            if (!Host || !Host->ScreenPixelsFull(px, w, h) || w <= 0 || h <= 0) return sol::make_object(*Lua, sol::lua_nil);
            const int half = std::max(0, (int)(size.value_or(0.02f) * w * 0.5f));
            const int cx = std::clamp((int)(u * w), 0, w - 1), cy = std::clamp((int)((1.0f - v) * h), 0, h - 1);
            double s = 0.0, s2 = 0.0;
            int n = 0;
            for (int y = std::max(cy - half, 0); y <= std::min(cy + half, h - 1); y++)
                for (int x = std::max(cx - half, 0); x <= std::min(cx + half, w - 1); x++) {
                    const uint8_t* q = &px[((size_t)y * w + x) * 4];
                    const double l = (0.2126 * q[0] + 0.7152 * q[1] + 0.0722 * q[2]) / 255.0;
                    s += l; s2 += l * l; n++;
                }
            const double mean = s / std::max(n, 1);
            return sol::make_object(*Lua, Lua->create_table_with("mean", mean, "spread", std::sqrt(std::max(s2 / std::max(n, 1) - mean * mean, 0.0)),
                "width", w, "height", h));
        });
        // order_independent(on | nil): order-independent transparency over the app's setting (PostSettings::OIT; nil = the
        // app's again; cleared when the scripts stop); returns the override (nil = none). The web build always sorts.
        scene.set_function("order_independent", [this](sol::variadic_args va) -> sol::optional<bool> {
            if (va.size() > 0) {
                const sol::object on = va[0];
                if (on.get_type() == sol::type::lua_nil) ActiveScene->OITOverride = -1;
                else if (on.get_type() == sol::type::boolean) ActiveScene->OITOverride = on.as<bool>() ? 1 : 0;
                else throw std::runtime_error("scene.order_independent: takes true, false or nil");
            }
            if (ActiveScene->OITOverride < 0) return sol::nullopt;
            return ActiveScene->OITOverride == 1;
        });
        // taa(on | nil): TAA over the app's setting (nil = the app's again; cleared when the scripts stop)
        scene.set_function("taa", [this](sol::variadic_args va) -> sol::optional<bool> {
            if (va.size() > 0) {
                const sol::object on = va[0];
                if (on.get_type() == sol::type::lua_nil) ActiveScene->ResolutionOverride.Taa = -1;
                else if (on.get_type() == sol::type::boolean) ActiveScene->ResolutionOverride.Taa = on.as<bool>() ? 1 : 0;
                else throw std::runtime_error("scene.taa: takes true, false or nil");
            }
            if (ActiveScene->ResolutionOverride.Taa < 0) return sol::nullopt;
            return ActiveScene->ResolutionOverride.Taa == 1;
        });
        scene.set_function("camera", [this]() -> sol::object {               // the camera the game is seen through (nil = none)
            entt::entity cam = entt::null;
            for (auto [e, c] : ActiveScene->Registry().view<CameraComponent>().each()) {
                if (cam == entt::null) cam = e;
                if (c.Primary) { cam = e; break; }
            }
            return cam == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(cam);
        });
        scene.set_function("world_to_screen", [this](const glm::vec3& world) -> std::tuple<sol::object, sol::object, bool, float> {
            auto& reg = ActiveScene->Registry();
            entt::entity chosen = entt::null;
            for (auto [e, c] : reg.view<CameraComponent>().each()) {
                if (chosen == entt::null) chosen = e;
                if (c.Primary) { chosen = e; break; }
            }
            const sol::object none = sol::make_object(*Lua, sol::lua_nil);
            if (chosen == entt::null) return { none, none, false, 0.0f };
            glm::vec3 p, scale;
            glm::quat q;
            Scene::Decompose(ActiveScene->GetWorldMatrix(chosen), p, q, scale);
            const glm::vec3 local = glm::inverse(q) * (world - p);       // camera space: looking along -Z
            const float depth = -local.z;
            if (depth <= 1e-4f) return { none, none, false, depth };
            const float t = std::tan(glm::radians(reg.get<CameraComponent>(chosen).FOV) * 0.5f);
            const float x = (local.x / depth) / (t * ViewAspect) * 0.5f + 0.5f;
            const float y = 0.5f - (local.y / depth) / t * 0.5f;
            const bool inside = x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f;
            return { sol::make_object(*Lua, x), sol::make_object(*Lua, y), inside, depth };
        });
        // ---- decals: shapes projected onto the ground for this frame only (like ui.*)
        sol::table decal = lua.create_named_table("decal");
        decal.set_function("draw", [this](const glm::vec3& pos, sol::optional<sol::table> opts) {
            if (ActiveScene->Decals.size() >= 4096) throw std::runtime_error("decal.draw: more than 4096 decals this frame");
            Decal d;
            d.Position = pos;
            if (opts) {
                const sol::table& t = *opts;
                const sol::object size = t["size"];
                if (size.is<glm::vec3>()) d.Size = size.as<glm::vec3>();
                else if (size.get_type() == sol::type::number) { const float s = size.as<float>(); d.Size = glm::vec3(s, 1.0f, s); }
                d.Size.y = t.get<sol::optional<float>>("height").value_or(d.Size.y);
                const std::string shape = t.get<sol::optional<std::string>>("shape").value_or("circle");
                if (shape == "circle") d.Kind = Decal::Shape::Circle;
                else if (shape == "ring") { d.Kind = Decal::Shape::Circle; d.Thickness = 0.15f; }
                else if (shape == "square") d.Kind = Decal::Shape::Square;
                else if (shape == "texture") d.Kind = Decal::Shape::Texture;
                else throw std::runtime_error("decal.draw: shape is \"circle\", \"ring\", \"square\" or \"texture\"");
                d.Color = t.get<sol::optional<glm::vec3>>("color").value_or(d.Color);
                d.Alpha = t.get<sol::optional<float>>("alpha").value_or(d.Alpha);
                d.Yaw = t.get<sol::optional<float>>("rotation").value_or(d.Yaw);
                d.Thickness = t.get<sol::optional<float>>("thickness").value_or(d.Thickness);
                d.Fill = t.get<sol::optional<float>>("fill").value_or(d.Fill);
                d.Softness = t.get<sol::optional<float>>("softness").value_or(d.Softness);
                d.Emission = t.get<sol::optional<float>>("emission").value_or(d.Emission);
                if (auto tex = t.get<sol::optional<std::string>>("texture")) {
                    std::string name = *tex;
                    if (name.rfind("texture:", 0) != 0 && name != "checker") name = "texture:" + name;
                    d.Texture = Resources.FindTexture ? Resources.FindTexture(name) : nullptr;
                    if (!d.Texture) throw std::runtime_error("decal.draw: can't load texture " + *tex);
                    d.Kind = Decal::Shape::Texture;
                }
                if (auto nm = t.get<sol::optional<std::string>>("normal_map")) {
                    d.NormalMap = LuaDecalNormal(*nm);
                    d.NormalStrength = std::clamp(t.get<sol::optional<float>>("normal_strength").value_or(1.0f), 0.0f, 4.0f);
                }
                d.OnGlass = t.get<sol::optional<bool>>("on_glass").value_or(false);
            }
            ActiveScene->Decals.push_back(std::move(d));
        });
        decal.set_function("count", [this]() { return ActiveScene->Decals.size(); });

        // Grass (FoliageComponent): bodies press it by themselves; scripts press it where something without a
        // body walks (a character driven by its transform)
        sol::table foliage = lua.create_named_table("foliage");
        foliage.set_function("push", [this](const glm::vec3& pos, sol::optional<float> radius, sol::optional<float> strength) {
            if (ActiveScene->FoliagePushes.size() >= 256) return;     // more than enough for a frame
            ActiveScene->FoliagePushes.push_back({ pos, std::max(radius.value_or(0.5f), 0.01f), std::clamp(strength.value_or(1.0f), 0.0f, 2.0f) });
        });

        // Terrains (TerrainComponent): the ground's height and slope under a point, without physics (any time)
        sol::table terrain = lua.create_named_table("terrain");
        terrain.set_function("height", [this](sol::object a, sol::optional<float> b) -> sol::object {
            float x = 0.0f, z = 0.0f;                      // terrain.height(x, z) or terrain.height(vec3)
            if (a.is<glm::vec3>()) { const glm::vec3 p = a.as<glm::vec3>(); x = p.x; z = p.z; }
            else if (a.is<float>() && b) { x = a.as<float>(); z = *b; }
            float y;
            if (!TerrainSurfaceAt(*ActiveScene, x, z, y)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, y);
        });
        // The surface as the renderer draws it now (levels of detail and their morphs), which may differ from
        // terrain.height by up to the level-of-detail error
        terrain.set_function("drawn_height", [this](sol::object a, sol::optional<float> b) -> sol::object {
            float x = 0.0f, z = 0.0f;
            if (a.is<glm::vec3>()) { const glm::vec3 p = a.as<glm::vec3>(); x = p.x; z = p.z; }
            else if (a.is<float>() && b) { x = a.as<float>(); z = *b; }
            auto& reg = ActiveScene->Registry();
            for (auto e : reg.view<TerrainComponent>()) {
                const auto& t = reg.get<TerrainComponent>(e);
                if (!t.Data) continue;
                const glm::mat4 M = ActiveScene->GetWorldMatrix(e);
                const glm::vec3 l = glm::vec3(glm::inverse(M) * glm::vec4(x, 0.0f, z, 1.0f));
                float h;
                if (!t.Data->DrawnHeight(t.Size, l.x, l.z, h)) continue;
                return sol::make_object(*Lua, (M * glm::vec4(l.x, h, l.z, 1.0f)).y);
            }
            return sol::make_object(*Lua, sol::lua_nil);
        });
        terrain.set_function("normal", [this](sol::object a, sol::optional<float> b) -> sol::object {
            float x = 0.0f, z = 0.0f;
            if (a.is<glm::vec3>()) { const glm::vec3 p = a.as<glm::vec3>(); x = p.x; z = p.z; }
            else if (a.is<float>() && b) { x = a.as<float>(); z = *b; }
            float y;
            glm::vec3 n;
            if (!TerrainSurfaceAt(*ActiveScene, x, z, y, &n)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, n);
        });
        // Changing terrains at run time: the terrain given, else the first whose area holds the point. Data shared with
        // a snapshot (Play, undo) is copied first, so Stop puts the level back as it was.
        struct TerrainPick { entt::entity E = entt::null; TerrainComponent* T = nullptr; glm::mat4 M{ 1.0f }; glm::vec3 Local{ 0.0f }; };
        auto pickTerrain = [this](const glm::vec3& p, sol::object which, TerrainPick& out) -> bool {
            auto& reg = ActiveScene->Registry();
            const bool given = which.valid() && which.is<ScriptEntity>();
            auto test = [&](entt::entity e) {
                auto* t = reg.try_get<TerrainComponent>(e);
                if (!t || !t->Data) return false;
                const glm::mat4 M = ActiveScene->GetWorldMatrix(e);
                const glm::vec3 l = glm::vec3(glm::inverse(M) * glm::vec4(p, 1.0f));
                if (!given && (std::abs(l.x) > t->Size.x * 0.5f || std::abs(l.z) > t->Size.y * 0.5f)) return false;
                out = { e, t, M, l };
                return true;
            };
            if (given) { const entt::entity e = which.as<ScriptEntity>().Handle; return reg.valid(e) && test(e); }
            for (auto e : reg.view<TerrainComponent>()) if (test(e)) return true;
            return false;
        };
        auto ownTerrain = [](TerrainComponent& t) {
            if (t.Data.use_count() > 1) t.Data = std::make_shared<TerrainData>(*t.Data);
            return t.Data.get();
        };
        // layer(e, n) -> { material, tiling, variation, color, roughness, graph (drawn by its shader graph) } (n 1..4);
        // set_layer(e, n, { material = path | "", tiling, variation, color, roughness }) (unknown key = error)
        auto terrainOf = [this](const ScriptEntity& e, int n) -> TerrainComponent& {
            auto* t = ActiveScene->Registry().try_get<TerrainComponent>(e.Handle);
            if (!t) throw std::runtime_error("terrain.layer: not a terrain");
            if (n < 1 || n > TerrainComponent::MaxLayers) throw std::runtime_error("terrain.layer: layers are 1..4");
            return *t;
        };
        terrain.set_function("layer", [this, terrainOf](const ScriptEntity& e, int n) {
            TerrainComponent& t = terrainOf(e, n);
            const TerrainLayer& L = t.Layers[n - 1];
            const MaterialAsset* m = L.LayerMaterial.Asset.get();
            const bool graph = t.Data && (t.Data->Material.GraphLayers & (1 << (n - 1))) != 0;
            return Lua->create_table_with("material", L.LayerMaterial.Path, "tiling", L.Tiling, "variation", L.Variation,
                "color", L.Color, "roughness", L.Roughness, "graph", graph, "graph_ready", m && m->LayerGraph != nullptr);
        });
        terrain.set_function("set_layer", [this, terrainOf](const ScriptEntity& e, int n, sol::table o) {
            TerrainComponent& t = terrainOf(e, n);
            TerrainLayer& L = t.Layers[n - 1];
            for (auto& [k, v] : o) {
                const std::string key = k.as<std::string>();
                if (key == "material") {
                    const std::string path = v.as<std::string>();
                    auto m = path.empty() || !Resources.LoadMaterial ? nullptr : Resources.LoadMaterial(path);
                    if (!path.empty() && (!m || m->Missing)) throw std::runtime_error("terrain.set_layer: no material file '" + path + "'");
                    L.LayerMaterial = MaterialSlot{ path, m };
                }
                else if (key == "tiling") L.Tiling = std::max(v.as<float>(), 0.01f);
                else if (key == "variation") L.Variation = std::clamp(v.as<float>(), 0.0f, 1.0f);
                else if (key == "color") L.Color = v.as<glm::vec3>();
                else if (key == "roughness") L.Roughness = std::clamp(v.as<float>(), 0.0f, 1.0f);
                else throw std::runtime_error("terrain.set_layer: unknown key '" + key + "'");
            }
        });
        terrain.set_function("sculpt", [this, pickTerrain, ownTerrain](const glm::vec3& pos, sol::optional<sol::table> opts) -> bool {
            TerrainBrush b;
            std::string mode = "raise";
            float dt = FrameDt;
            float target = pos.y;
            sol::object which;
            if (opts) {
                mode = opts->get<sol::optional<std::string>>("mode").value_or(mode);
                b.Radius = opts->get<sol::optional<float>>("radius").value_or(b.Radius);
                b.Strength = opts->get<sol::optional<float>>("strength").value_or(b.Strength);
                b.Falloff = opts->get<sol::optional<float>>("falloff").value_or(b.Falloff);
                b.Amount = opts->get<sol::optional<float>>("amount").value_or(0.0f);
                b.Layer = std::clamp(opts->get<sol::optional<int>>("layer").value_or(1), 1, 4) - 1;
                b.NoiseScale = opts->get<sol::optional<float>>("noise_scale").value_or(b.NoiseScale);
                b.Seed = (uint32_t)opts->get<sol::optional<int>>("seed").value_or(1);
                dt = std::max(0.0f, opts->get<sol::optional<float>>("dt").value_or(dt));
                target = opts->get<sol::optional<float>>("target").value_or(target);
                which = opts->get<sol::object>("terrain");
            }
            static const std::pair<const char*, TerrainBrushMode> kModes[] = {
                { "raise", TerrainBrushMode::Raise }, { "lower", TerrainBrushMode::Lower }, { "smooth", TerrainBrushMode::Smooth },
                { "flatten", TerrainBrushMode::Flatten }, { "noise", TerrainBrushMode::Noise }, { "paint", TerrainBrushMode::Paint },
                { "add", TerrainBrushMode::Add }, { "hole", TerrainBrushMode::Hole }, { "fill", TerrainBrushMode::Fill } };
            bool known = false;
            for (const auto& [name, m] : kModes) if (mode == name) { b.Mode = m; known = true; }
            if (!known) throw std::runtime_error("terrain.sculpt: unknown mode '" + mode + "' (raise, lower, smooth, flatten, noise, paint, add, hole, fill)");
            TerrainPick tp;
            if (!pickTerrain(pos, which, tp)) return false;
            // World metres into the terrain's own (its X scale for the radius, Y for heights)
            const float sx = std::max(glm::length(glm::vec3(tp.M[0])), 1e-6f), sy = std::max(glm::length(glm::vec3(tp.M[1])), 1e-6f);
            b.Radius = std::max(b.Radius, 0.01f) / sx;
            b.Amount /= sy;
            b.Target = (glm::inverse(tp.M) * glm::vec4(pos.x, target, pos.z, 1.0f)).y;
            const uint64_t before = tp.T->Data->Revision();
            TerrainData* d = ownTerrain(*tp.T);
            d->ApplyBrush(b, tp.T->Size, glm::vec2(tp.Local.x, tp.Local.z), dt);
            return d->Revision() != before;
        });
        terrain.set_function("set_hole", [this, pickTerrain, ownTerrain](const glm::vec3& pos, sol::optional<float> radius, sol::optional<bool> on, sol::object which) -> bool {
            TerrainPick tp;
            if (!pickTerrain(pos, which, tp)) return false;
            TerrainBrush b;
            b.Mode = on.value_or(true) ? TerrainBrushMode::Hole : TerrainBrushMode::Fill;
            b.Radius = std::max(radius.value_or(1.0f), 0.01f) / std::max(glm::length(glm::vec3(tp.M[0])), 1e-6f);
            b.Falloff = 0.0f;
            const uint64_t before = tp.T->Data->Revision();
            TerrainData* d = ownTerrain(*tp.T);
            d->ApplyBrush(b, tp.T->Size, glm::vec2(tp.Local.x, tp.Local.z), 0.0f);
            return d->Revision() != before;
        });
        terrain.set_function("hole", [this, pickTerrain](const glm::vec3& pos) -> bool {
            TerrainPick tp;
            if (!pickTerrain(pos, sol::object(), tp) || !tp.T->Data->HasHoles()) return false;
            float h;
            return !tp.T->Data->HeightAt(tp.T->Size, tp.Local.x, tp.Local.z, h);
        });
        // The paint weights at a point (4 layers, 0..1, summing to 1), or nil off every terrain
        terrain.set_function("weights", [this, pickTerrain](const glm::vec3& pos) -> sol::object {
            TerrainPick tp;
            if (!pickTerrain(pos, sol::object(), tp)) return sol::make_object(*Lua, sol::lua_nil);
            const glm::vec4 w = tp.T->Data->WeightsAt(tp.Local.x / tp.T->Size.x + 0.5f, tp.Local.z / tp.T->Size.y + 0.5f);
            return sol::make_object(*Lua, Lua->create_table_with(1, w.x, 2, w.y, 3, w.z, 4, w.w));
        });
        terrain.set_function("revision", [this, pickTerrain](const glm::vec3& pos) -> sol::object {
            TerrainPick tp;
            if (!pickTerrain(pos, sol::object(), tp)) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, (double)tp.T->Data->Revision());
        });

        scene.set_function("pick", [this](float x, float y, sol::optional<float> maxDist) -> sol::object {
            glm::vec3 o, d;
            RayHit hit;
            if (!Physics || !ScreenRay(x, y, o, d) || !Physics->Raycast(o, d, maxDist.value_or(500.0f), hit))
                return sol::make_object(*Lua, sol::lua_nil);
            return HitTable(hit);
        });

        sol::table nav = lua.create_named_table("nav");
        auto nilOr = [this](int cell) { return cell >= 0 ? sol::make_object(*Lua, cell) : sol::make_object(*Lua, sol::lua_nil); };
        auto checkCell = [this](int cell) {
            if (cell < 0 || cell >= Nav->CellCount()) throw std::runtime_error("invalid nav cell " + std::to_string(cell));
            return cell;
        };

        nav.set_function("bake", [this](sol::optional<sol::table> opts) {
            if (!Nav || !Physics) return 0;
            NavSettings s;
            if (opts) {
                const sol::table& t = *opts;
                s.CellSize = t.get<sol::optional<float>>("cell_size").value_or(s.CellSize);
                s.AgentRadius = t.get<sol::optional<float>>("agent_radius").value_or(s.AgentRadius);
                s.AgentHeight = t.get<sol::optional<float>>("agent_height").value_or(s.AgentHeight);
                s.MaxStep = t.get<sol::optional<float>>("max_step").value_or(s.MaxStep);
                s.MaxSlope = t.get<sol::optional<float>>("max_slope").value_or(s.MaxSlope);
                auto mn = t.get<sol::optional<glm::vec3>>("min");
                auto mx = t.get<sol::optional<glm::vec3>>("max");
                if (mn && mx) { s.AutoBounds = false; s.BoundsMin = *mn; s.BoundsMax = *mx; }
                s.AutoRebake = t.get<sol::optional<bool>>("auto_rebake").value_or(s.AutoRebake);
                s.RebakeInterval = t.get<sol::optional<float>>("rebake_interval").value_or(s.RebakeInterval);
            }
            NavConfig = s;
            NavTried = true;
            return Nav->Bake(*Physics, s) ? Nav->CellCount() : 0;
        });
        nav.set_function("baked", [this]() { return Nav && Nav->IsBaked(); });
        // Bake again where a box (world min, max) is: after changing the level in ways physics doesn't report. Automatic
        // re-bakes (static bodies added / removed / moved, NavObstacle bodies moving) need no call.
        nav.set_function("rebake", [this](const glm::vec3& mn, const glm::vec3& mx) { return EnsureNav() && Nav->Rebake(*Physics, mn, mx); });
        nav.set_function("rebake_count", [this]() { return Nav ? (int)Nav->RebakeCount() : 0; });   // partial bakes since the full one
        nav.set_function("last_rebake_ms", [this]() { return Nav ? Nav->LastRebakeMs() : 0.0f; });
        nav.set_function("cell_size", [this]() { return EnsureNav() ? Nav->Settings().CellSize : NavConfig.CellSize; });

        nav.set_function("find_path", [this](const glm::vec3& from, const glm::vec3& to, sol::optional<sol::table> opts) -> sol::object {
            if (!EnsureNav()) return sol::make_object(*Lua, sol::lua_nil);
            NavPathOptions o;
            if (opts) {
                const sol::table& t = *opts;
                o.Grid = t.get<sol::optional<bool>>("grid").value_or(o.Grid);
                o.Diagonal = t.get<sol::optional<float>>("diagonal").value_or(o.Diagonal);
                o.Closest = t.get<sol::optional<bool>>("closest").value_or(o.Closest);
                o.MaxCost = t.get<sol::optional<float>>("max_cost").value_or(o.MaxCost);
                o.Links = t.get<sol::optional<bool>>("links").value_or(true);
                o.ClosedLinks = t.get<sol::optional<bool>>("closed_links").value_or(false);   // through closed doors (to wait at them)
            }
            std::vector<int> avoid;
            if (opts && UnitAvoidance(*opts, avoid, o.AvoidCost)) o.AvoidCells = &avoid;
            NavPath path;
            if (!Nav->FindPath(from, to, o, path)) return sol::make_object(*Lua, sol::lua_nil);
            sol::table points = Lua->create_table(), cells = Lua->create_table();
            for (size_t i = 0; i < path.Points.size(); i++) points[i + 1] = path.Points[i];
            for (size_t i = 0; i < path.Cells.size(); i++) cells[i + 1] = path.Cells[i];
            sol::table out = Lua->create_table_with("points", points, "cells", cells,
                "cost", path.Cost, "complete", path.Complete);
            sol::table links = Lua->create_table();             // the nav links crossed: points[index] -> points[index + 1]
            for (size_t i = 0; i < path.Links.size(); i++) {
                const NavGrid::Link& l = Nav->Links()[path.Links[i].Link];
                const bool rev = path.Links[i].Reverse;
                sol::table t = Lua->create_table_with("index", path.Links[i].Point + 1, "kind", l.Def.Kind, "cost", l.Cost,
                    "reverse", rev, "from", path.Points[path.Links[i].Point], "to", path.Points[path.Links[i].Point + 1]);
                t["open"] = l.Def.Open;
                const entt::entity owner = (entt::entity)l.Def.Entity;
                if (ActiveScene->Registry().valid(owner)) t["entity"] = MakeEntity(owner);
                links[i + 1] = t;
            }
            out["links"] = links;
            if (o.Grid) {
                sol::table costs = Lua->create_table();
                for (size_t i = 0; i < path.Costs.size(); i++) costs[i + 1] = path.Costs[i];
                out["costs"] = costs;
            }
            return out;
        });

        nav.set_function("reachable", [this](sol::object from, float budget, sol::optional<sol::table> opts) {
            sol::table out = Lua->create_table();
            if (!EnsureNav()) return out;
            int start = -1;
            if (from.is<int>()) start = from.as<int>();
            else if (from.is<glm::vec3>()) {
                const glm::vec3 p = from.as<glm::vec3>();
                start = Nav->CellAt(p);
                if (start < 0) start = Nav->Nearest(p, Nav->Settings().CellSize * 1.5f, false);
            }
            else throw std::runtime_error("nav.reachable: from must be a vec3 or a cell");
            const float diag = opts ? opts->get<sol::optional<float>>("diagonal").value_or(1.41421356f) : 1.41421356f;
            std::vector<int> avoid;
            float avoidCost = 4.0f;
            const bool avoiding = opts && UnitAvoidance(*opts, avoid, avoidCost);
            std::vector<NavReach> reach;
            Nav->Reachable(start, budget, diag, reach, avoiding ? &avoid : nullptr, avoidCost,
                opts ? opts->get<sol::optional<bool>>("links").value_or(true) : true);
            for (size_t i = 0; i < reach.size(); i++) {
                sol::table r = Lua->create_table_with("cell", reach[i].Cell, "cost", reach[i].Cost,
                    "position", Nav->CellPosition(reach[i].Cell));
                if (reach[i].Previous >= 0) r["previous"] = reach[i].Previous;
                out[i + 1] = r;
            }
            return out;
        });

        nav.set_function("cell_at", [this, nilOr](const glm::vec3& p) {
            return nilOr(EnsureNav() ? Nav->CellAt(p) : -1);
        });
        nav.set_function("nearest", [this, nilOr](const glm::vec3& p, sol::optional<float> maxDist, sol::optional<bool> free) {
            return nilOr(EnsureNav() ? Nav->Nearest(p, maxDist.value_or(2.0f), free.value_or(true)) : -1);
        });
        nav.set_function("cell_position", [this, checkCell](int cell) {
            if (!EnsureNav()) throw std::runtime_error("nav: no grid");
            return Nav->CellPosition(checkCell(cell));
        });
        nav.set_function("height", [this](const glm::vec3& p) -> sol::object {
            const int c = EnsureNav() ? Nav->CellAt(p) : -1;
            return c >= 0 ? sol::make_object(*Lua, Nav->CellPosition(c).y) : sol::make_object(*Lua, sol::lua_nil);
        });
        nav.set_function("line_clear", [this](const glm::vec3& a, const glm::vec3& b) {
            return EnsureNav() && Nav->LineClear(a, b);
        });
        nav.set_function("set_blocked", [this, checkCell](int cell, sol::optional<bool> blocked) {
            if (EnsureNav()) Nav->SetBlocked(checkCell(cell), blocked.value_or(true));
        });
        nav.set_function("is_blocked", [this](int cell) { return EnsureNav() && Nav->IsBlocked(cell); });
        nav.set_function("clear_blocked", [this]() { if (EnsureNav()) Nav->ClearBlocked(); });
        // ---- nav links (NavLinkComponents) and units (unit avoidance)
        nav.set_function("links", [this]() {
            sol::table out = Lua->create_table();
            if (!EnsureNav()) return out;
            int i = 1;
            for (const NavGrid::Link& l : Nav->Links()) {
                sol::table t = Lua->create_table_with("kind", l.Def.Kind, "from", l.Def.A, "to", l.Def.B, "bidirectional", l.Def.Both,
                    "cost", l.Cost, "connected", l.CellA >= 0 && l.CellB >= 0);
                t["open"] = l.Def.Open;
                if (l.CellA >= 0) t["from_cell"] = l.CellA;
                if (l.CellB >= 0) t["to_cell"] = l.CellB;
                const entt::entity owner = (entt::entity)l.Def.Entity;
                if (ActiveScene->Registry().valid(owner)) t["entity"] = MakeEntity(owner);
                out[i++] = t;
            }
            return out;
        });
        nav.set_function("add_unit", [this](const ScriptEntity& e, sol::optional<float> radius) {
            if (!e.Valid()) throw std::runtime_error("nav.add_unit: entity no longer exists");
            NavUnits[(uint32_t)entt::to_integral(e.Handle)] = std::max(radius.value_or(0.4f), 0.0f);
        });
        nav.set_function("remove_unit", [this](const ScriptEntity& e) { NavUnits.erase((uint32_t)entt::to_integral(e.Handle)); });
        // The cells units stand on (as find_path{ avoid_units } sees them), sorted
        nav.set_function("unit_cells", [this](sol::optional<sol::table> opts) {
            sol::table out = Lua->create_table();
            if (!EnsureNav()) return out;
            std::vector<int> cells;
            float cost = 0.0f;
            sol::table t = opts ? *opts : Lua->create_table();
            t["avoid_units"] = true;
            UnitAvoidance(t, cells, cost);
            for (size_t i = 0; i < cells.size(); i++) out[i + 1] = cells[i];
            return out;
        });

        // ---- fog of war (Navigation/FogOfWar): needs the nav grid (baked on first use)
        // perception.noise(pos, radius [, { source, kind }]): something perceivers within radius (x their hearing_scale)
        // hear; perception.can_see(e, target) -> visibility 0..1 now (its sight settings, teams ignored)
        sol::table perceptionT = lua.create_named_table("perception");
        perceptionT.set_function("noise", [this](const glm::vec3& pos, float radius, sol::optional<sol::table> opts) {
            PerceptionNoise n;
            n.Position = pos;
            n.Radius = std::max(radius, 0.0f);
            n.Kind = "noise";
            if (opts) {
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key != "source" && key != "kind") throw std::runtime_error("perception.noise: unknown key '" + key + "'");
                }
                if (auto s = opts->get<sol::optional<ScriptEntity>>("source"); s && s->Valid()) n.Source = s->Handle;
                n.Kind = opts->get<sol::optional<std::string>>("kind").value_or(n.Kind);
            }
            Percept.Noise(n);
        });
        perceptionT.set_function("can_see", [this](const ScriptEntity& e, const ScriptEntity& target) -> float {
            if (!e.Valid() || !target.Valid() || !e.Has<PerceptionComponent>()) throw std::runtime_error("perception.can_see: an entity with perception and a target");
            return PerceptionSystem::Visibility(*ActiveScene, e.Handle, e.Get<PerceptionComponent>(), target.Handle, PerceptRay(*ActiveScene));
        });
        sol::table fog = lua.create_named_table("fog");
        fog.set_function("enable", [this](sol::optional<sol::table> opts) {
            if (!Fog || !EnsureNav()) return false;
            FogOfWarState& s = ActiveScene->Fog;
            Fog->Enable(*Nav, s);
            if (opts) {
                s.HiddenColor = opts->get<sol::optional<glm::vec3>>("hidden_color").value_or(s.HiddenColor);
                s.ExploredColor = opts->get<sol::optional<glm::vec3>>("explored_color").value_or(s.ExploredColor);
                s.ExploredAlpha = opts->get<sol::optional<float>>("explored_alpha").value_or(s.ExploredAlpha);
                Fog->FadeSpeed = opts->get<sol::optional<float>>("fade").value_or(Fog->FadeSpeed);
            }
            return true;
        });
        fog.set_function("disable", [this]() { if (Fog) Fog->Disable(ActiveScene->Fog); });
        fog.set_function("enabled", [this]() { return Fog && Fog->IsEnabled(); });
        fog.set_function("reveal", [this](const glm::vec3& pos, float radius, sol::optional<float> eye) {
            if (Fog && Fog->IsEnabled() && EnsureNav()) Fog->Reveal(*Nav, *Physics, pos, radius, eye.value_or(1.6f));
        });
        fog.set_function("explore", [this](const glm::vec3& pos, float radius) { if (Fog) Fog->Explore(pos, radius); });
        fog.set_function("is_visible", [this](const glm::vec3& pos) { return !Fog || Fog->IsVisible(pos); });
        fog.set_function("is_explored", [this](const glm::vec3& pos) { return !Fog || Fog->IsExplored(pos); });
        fog.set_function("reset", [this]() { if (Fog) Fog->Reset(); });
        fog.set_function("save", [this]() { return Fog && Fog->IsEnabled() ? Fog->Save() : std::string(); });
        fog.set_function("load", [this](const std::string& data) { return Fog && Fog->IsEnabled() && Fog->Load(data); });

        // ---- level streaming (Runtime/LevelStreaming): a stream is an entity with a Level Stream, or its name
        sol::table stream = lua.create_named_table("stream");
        auto streamId = [this](const sol::object& s) -> uint64_t {
            entt::entity h = entt::null;
            if (s.is<ScriptEntity>()) h = s.as<ScriptEntity>().Handle;
            else if (s.is<std::string>()) {
                const std::string name = s.as<std::string>();
                for (auto [e, ls, tag] : ActiveScene->Registry().view<LevelStreamComponent, TagComponent>().each())
                    if (tag.Tag == name) { h = e; break; }
                if (h == entt::null) throw std::runtime_error("stream: no level stream named '" + name + "'");
            }
            else throw std::runtime_error("stream: expected an entity or a name");
            if (!ActiveScene->Registry().valid(h) || !ActiveScene->Registry().all_of<LevelStreamComponent>(h))
                throw std::runtime_error("stream: the entity has no Level Stream");
            return ActiveScene->GetID(h);
        };
        // stream.add(e, { scene, size, load, unload, auto }): give an entity a Level Stream (or change its settings)
        stream.set_function("add", [this](const ScriptEntity& e, sol::table o) {
            if (!e.Valid()) throw std::runtime_error("stream.add: the entity no longer exists");
            static const std::set<std::string> known = { "scene", "size", "load", "unload", "auto" };
            for (auto& [key, value] : o)
                if (!key.is<std::string>() || !known.contains(key.as<std::string>()))
                    throw std::runtime_error("stream.add: unknown key '" + (key.is<std::string>() ? key.as<std::string>() : std::string("?")) + "'");
            auto& reg = ActiveScene->Registry();
            LevelStreamComponent l = reg.all_of<LevelStreamComponent>(e.Handle) ? reg.get<LevelStreamComponent>(e.Handle) : LevelStreamComponent{};
            l.Scene = o.get<sol::optional<std::string>>("scene").value_or(l.Scene);
            l.Size = o.get<sol::optional<glm::vec3>>("size").value_or(l.Size);
            l.LoadDistance = o.get<sol::optional<float>>("load").value_or(l.LoadDistance);
            l.UnloadDistance = o.get<sol::optional<float>>("unload").value_or(l.UnloadDistance);
            l.Auto = o.get<sol::optional<bool>>("auto").value_or(l.Auto);
            reg.emplace_or_replace<LevelStreamComponent>(e.Handle, l);
        });
        stream.set_function("settings", [this, streamId](const sol::object& s) {
            const uint64_t id = streamId(s);
            const auto& l = ActiveScene->Registry().get<LevelStreamComponent>(ActiveScene->FindByID(id));
            sol::table t = Lua->create_table();
            t["scene"] = l.Scene; t["size"] = l.Size; t["load"] = l.LoadDistance; t["unload"] = l.UnloadDistance; t["auto"] = l.Auto;
            return t;
        });
        stream.set_function("list", [this]() {
            sol::table out = Lua->create_table();
            if (Streams) for (uint64_t id : Streams->Streams()) out.add(Wrap(ActiveScene->FindByID(id)));
            return out;
        });
        stream.set_function("load", [this, streamId](const sol::object& s, sol::optional<sol::table> opts) {
            const uint64_t id = streamId(s);
            const bool now = opts ? opts->get<sol::optional<bool>>("now").value_or(false) : false;
            return Streams && Streams->Load(id, now);
        });
        stream.set_function("unload", [this, streamId](const sol::object& s) { const uint64_t id = streamId(s); return Streams && Streams->Unload(id); });
        stream.set_function("state", [this, streamId](const sol::object& s) -> std::string {
            const uint64_t id = streamId(s);
            const StreamState st = Streams ? Streams->State(id) : StreamState::Unloaded;
            return st == StreamState::Loaded ? "loaded" : st == StreamState::Loading ? "loading" : "unloaded";
        });
        stream.set_function("progress", [this, streamId](const sol::object& s) { const uint64_t id = streamId(s); return Streams ? Streams->Progress(id) : 0.0f; });
        stream.set_function("count", [this, streamId](const sol::object& s) { const uint64_t id = streamId(s); return Streams ? Streams->EntityCount(id) : 0; });
        stream.set_function("distance", [this, streamId](const sol::object& s) -> sol::object {
            const uint64_t id = streamId(s);
            const float d = Streams ? Streams->Distance(id) : -1.0f;
            return d < 0.0f ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, d);
        });
        stream.set_function("set_viewer", [this](sol::optional<ScriptEntity> e) {
            if (Streams) Streams->SetViewer(e && e->Valid() ? ActiveScene->GetID(e->Handle) : 0);
        });
        stream.set_function("viewer", [this]() -> sol::object {
            const entt::entity h = Streams && Streams->Viewer() ? ActiveScene->FindByID(Streams->Viewer()) : entt::null;
            return h == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(h);
        });
        stream.set_function("of", [this](const ScriptEntity& e) -> sol::object {   // the stream an entity came in with
            const auto* s = e.Valid() ? ActiveScene->Registry().try_get<StreamedComponent>(e.Handle) : nullptr;
            const entt::entity h = s ? ActiveScene->FindByID(s->Stream) : entt::null;
            return h == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(h);
        });

        // ---- line of sight and cover (static level geometry)
        auto sight = [](const sol::optional<sol::table>& opts) {
            NavGrid::SightOptions o;
            if (opts) {
                o.EyeHeight = opts->get<sol::optional<float>>("eye").value_or(o.EyeHeight);
                o.TargetHeight = opts->get<sol::optional<float>>("target").value_or(o.TargetHeight);
            }
            return o;
        };
        nav.set_function("line_of_sight", [this, sight](const glm::vec3& from, const glm::vec3& to, sol::optional<sol::table> opts)
            -> std::tuple<bool, sol::object> {
            if (!EnsureNav()) return { false, sol::make_object(*Lua, sol::lua_nil) };
            glm::vec3 hit(0.0f);
            const bool seen = Nav->LineOfSight(*Physics, from, to, sight(opts), &hit);
            return { seen, seen ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, hit) };
        });
        nav.set_function("cover", [this](const glm::vec3& at, const glm::vec3& from) -> std::tuple<std::string, int> {
            if (!EnsureNav()) return { "none", 0 };
            const NavGrid::Cover c = Nav->CoverAt(*Physics, at, from);
            return { c == NavGrid::Cover::Full ? "full" : c == NavGrid::Cover::Half ? "half" : "none", (int)c };
        });
        nav.set_function("visible_cells", [this, sight](const glm::vec3& from, float range, sol::optional<sol::table> opts) {
            sol::table out = Lua->create_table();
            if (!EnsureNav()) return out;
            std::vector<int> cells;
            Nav->VisibleCells(*Physics, from, range, sight(opts), cells);
            for (size_t i = 0; i < cells.size(); i++)
                out[i + 1] = Lua->create_table_with("cell", cells[i], "position", Nav->CellPosition(cells[i]));
            return out;
        });
    }

    // ---------------------------------------------------------------- save games
    // Lua values <-> JSON. A table whose keys are exactly 1..n is an array, anything else an object.
    // Object keys: strings as they are ("#" in front escaped as "#s#..."), integers as "#<n>".
    // vec3 -> { "$vec3": [x, y, z] }, entity -> { "$entity": uid } (nil if it no longer exists).
} // namespace Engine
