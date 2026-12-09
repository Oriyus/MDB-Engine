// behaviour trees, perception, lip sync and the rest of the systems run per frame (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::StopBehavior(entt::entity h, BehaviorRun& run) {
        auto& reg = ActiveScene->Registry();
        if (reg.valid(h)) {
            if (!run.Moves.empty() && Physics && reg.all_of<CharacterControllerComponent>(h)) Physics->SetCharacterMove(h, glm::vec3(0.0f));
            if (run.Run.Tree() && reg.all_of<AnimatorComponent>(h))
                for (const auto& n : run.Run.Tree()->Nodes)
                    if (n.Kind == BTKind::MoveTo && !n.AnimParam.empty()) {
                        auto& an = reg.get<AnimatorComponent>(h);
                        if (an.Params.count(n.AnimParam)) an.Params[n.AnimParam] = 0.0f;
                    }
        }
        run.Run.Reset(nullptr);
        run.Moves.clear();
        run.Mem.clear();
    }

    namespace {
        // Runs the leaves of one entity's tree
        struct LuaBehaviorHost final : BTHost {
            ScriptEngine::Impl& M;
            entt::entity H;
            ScriptEngine::Impl::BehaviorRun& Run;
            float Dt = 0.0f;
            LuaBehaviorHost(ScriptEngine::Impl& m, entt::entity h, ScriptEngine::Impl::BehaviorRun& run) : M(m), H(h), Run(run) {}

            Scene& S() { return *M.ActiveScene; }
            std::string Where(const BTNode& n) const { return "behaviour tree " + Run.Path + " (node " + std::to_string(n.Id) + (n.Name.empty() ? "" : " " + n.Name) + ")"; }
            void Fail(const BTNode& n, const std::string& msg) {
                if (M.BehaviorFailed.insert(Run.Path + "#" + std::to_string(n.Id)).second) M.ReportError("[script] " + Where(n) + ": " + msg);
            }

            // code: an expression (returns its value) or statements; nullopt if it failed (reported once)
            std::optional<sol::object> Run_(const BTNode& n, const std::string& code, bool expression) {
                const std::string key = (expression ? "e:" : "s:") + code;
                auto it = M.BehaviorCode.find(key);
                if (it == M.BehaviorCode.end()) {
                    sol::load_result chunk = M.Lua->load(expression ? "return " + code : code, "=" + Run.Path, sol::load_mode::text);
                    if (!chunk.valid()) { sol::error e = chunk; Fail(n, e.what()); M.BehaviorCode[key] = sol::protected_function(); return std::nullopt; }
                    it = M.BehaviorCode.emplace(key, chunk.get<sol::protected_function>()).first;
                }
                if (!it->second.valid()) return std::nullopt;
                sol::table env = M.BehaviorEnv(H, Run);
                env["dt"] = Dt;
                SetChunkEnv(it->second, env);
                sol::protected_function_result r = it->second();
                if (!r.valid()) { sol::error e = r; Fail(n, e.what()); return std::nullopt; }
                return r.get_type() == sol::type::none ? sol::object(sol::lua_nil) : r.get<sol::object>();
            }

            static bool Truthy(const sol::object& o) { return o.valid() && o.get_type() != sol::type::lua_nil && !(o.is<bool>() && !o.as<bool>()); }

            bool Check(const BTNode& n, int) override {
                auto v = Run_(n, n.Code, true);
                return v && Truthy(*v);
            }
            float Random01() override { return std::uniform_real_distribution<float>(0.0f, 1.0f)(M.Rng); }

            // A target as a world position: a blackboard key (vec3 or entity), "@name", or "x, y, z"
            bool Resolve(const std::string& t, glm::vec3& out, int depth = 0) {
                if (t.empty() || depth > 2) return false;
                auto& reg = S().Registry();
                if (t[0] == '@') {
                    for (auto [e, tag] : reg.view<TagComponent>().each())
                        if (tag.Tag == t.substr(1)) { out = glm::vec3(S().GetWorldMatrix(e)[3]); return true; }
                    return false;
                }
                if (t.find(',') != std::string::npos) {
                    float x, y, z;
                    if (std::sscanf(t.c_str(), "%f , %f , %f", &x, &y, &z) == 3) { out = { x, y, z }; return true; }
                    return false;
                }
                sol::object v = Run.Blackboard[t];
                if (v.is<glm::vec3>()) { out = v.as<glm::vec3>(); return true; }
                if (v.is<ScriptEntity>()) {
                    const ScriptEntity se = v.as<ScriptEntity>();
                    if (!se.Valid()) return false;
                    out = glm::vec3(S().GetWorldMatrix(se.Handle)[3]);
                    return true;
                }
                if (v.is<std::string>()) return Resolve(v.as<std::string>(), out, depth + 1);
                return false;
            }

            // Turn the entity about Y towards a world direction by at most maxDeg; returns the angle left (degrees)
            float TurnTowards(const glm::vec3& dir, float maxDeg) {
                if (glm::length(glm::vec2(dir.x, dir.z)) < 1e-4f) return 0.0f;
                auto& t = S().Registry().get<TransformComponent>(H);
                const float want = std::atan2(dir.x, dir.z);
                float diff = std::remainder(want - t.Rotation.y, glm::two_pi<float>());
                const float step = glm::radians(maxDeg);
                if (std::abs(diff) <= step) { t.Rotation.y = want; return 0.0f; }
                t.Rotation.y += diff > 0.0f ? step : -step;
                return glm::degrees(std::abs(diff) - step);
            }

            void SetAnimParam(const std::string& name, float v) {
                if (name.empty() || !S().Registry().all_of<AnimatorComponent>(H)) return;
                auto& an = S().Registry().get<AnimatorComponent>(H);
                if (!an.GraphData || an.GraphData->FindParam(name)) an.Params[name] = v;
            }

            void StopMove(const BTNode& n, int index) {
                if (Run.Moves.erase(index) && M.Physics && S().Registry().all_of<CharacterControllerComponent>(H))
                    M.Physics->SetCharacterMove(H, glm::vec3(0.0f));
                SetAnimParam(n.AnimParam, 0.0f);
            }

            BTStatus MoveTo(const BTNode& n, int index, bool first, float dt) {
                auto& reg = S().Registry();
                glm::vec3 goal;
                if (!Resolve(n.Target, goal)) { if (first) Fail(n, "can't find the target '" + n.Target + "'"); return BTStatus::Failure; }
                const glm::vec3 pos = glm::vec3(S().GetWorldMatrix(H)[3]);
                auto flat = [](glm::vec3 v) { v.y = 0.0f; return v; };
                if (glm::length(flat(goal - pos)) <= std::max(n.Radius, 0.05f)) { StopMove(n, index); return BTStatus::Success; }
                auto& mv = Run.Moves[index];
                const bool character = M.Physics && reg.all_of<CharacterControllerComponent>(H);
                // the nav links of whichever map the paths come from (the grid or the navigation mesh: the same list)
                auto linkDef = [&](int i) -> const NavLinkDef* {
                    if (n.UseNavMesh) return M.NavM && i >= 0 && i < (int)M.NavM->Links().size() ? &M.NavM->Links()[i] : nullptr;
                    return M.Nav && i >= 0 && i < (int)M.Nav->Links().size() ? &M.Nav->Links()[i].Def : nullptr;
                };
                if (mv.Hopping && !first) {                     // on a nav link: follow it to its end, no re-paths meanwhile
                    mv.HopT = std::min(mv.HopT + dt, mv.HopTime);
                    const float s = mv.HopTime > 0.0f ? mv.HopT / mv.HopTime : 1.0f;
                    const glm::vec3 p = glm::mix(mv.HopFrom, mv.HopTo, s) + glm::vec3(0.0f, 4.0f * s * (1.0f - s) * mv.HopHeight, 0.0f);
                    if (character) M.Physics->SetCharacterMove(H, glm::vec3(0.0f));
                    TurnTowards(flat(mv.HopTo - mv.HopFrom), 540.0f * dt);
                    S().SetWorldPosition(H, p);
                    if (mv.HopLink != entt::null) M.DoorUsed(mv.HopLink);
                    if (s >= 1.0f) { mv.Hopping = false; mv.HopLink = entt::null; mv.Next++; mv.LastPos = p; mv.Stuck = 0.0f; mv.Repath = 0.0f; }
                    return BTStatus::Running;
                }
                mv.Hopping = false;
                // cross the nav link whose start was just reached (Next = where it lands); a closed door: wait for it
                auto startHop = [&](int linkIndex) {
                    const NavLinkDef* def = linkDef(linkIndex);
                    if (!def) return;
                    const entt::entity owner = (entt::entity)def->Entity;
                    const auto* door = reg.valid(owner) ? reg.try_get<NavLinkComponent>(owner) : nullptr;
                    if (door && !door->Enabled) {
                        if (mv.WaitLink != owner) { mv.WaitLink = owner; mv.WaitIndex = linkIndex; mv.Waited = 0.0f; }
                        M.DoorWaiting(owner);
                        if (character) M.Physics->SetCharacterMove(H, glm::vec3(0.0f));
                        SetAnimParam(n.AnimParam, 0.0f);
                        return;
                    }
                    mv.WaitLink = entt::null;
                    mv.WaitIndex = -1;
                    const std::string kind = def->Kind;
                    mv.Hopping = true;
                    mv.HopLink = door ? owner : entt::null;
                    if (door) M.DoorUsed(owner);
                    mv.HopT = 0.0f;
                    mv.HopFrom = pos;
                    mv.HopTo = mv.Path.Points[mv.Next] + glm::vec3(0.0f, mv.Offset, 0.0f);
                    const float dist = glm::length(mv.HopTo - mv.HopFrom);
                    mv.HopTime = kind == "teleport" ? 0.0f : std::max(dist / std::max(n.Speed, 0.1f), 0.25f);
                    mv.HopHeight = (kind == "jump" || kind == "drop") ? 0.25f * dist + std::max(mv.HopTo.y - mv.HopFrom.y, 0.0f) : 0.0f;
                    SetAnimParam(n.AnimParam, n.Speed);
                };
                if (mv.WaitLink != entt::null && !first) {          // waiting at a closed door
                    if (!reg.valid(mv.WaitLink) || !reg.all_of<NavLinkComponent>(mv.WaitLink) || !linkDef(mv.WaitIndex)
                        || linkDef(mv.WaitIndex)->Entity != (uint32_t)entt::to_integral(mv.WaitLink)) {
                        mv.WaitLink = entt::null;                   // the link went away: walk on (a new path)
                        mv.Repath = 0.0f;
                    }
                    else {
                        mv.Waited += dt;
                        if (mv.Waited > n.Wait) { mv.WaitLink = entt::null; StopMove(n, index); return BTStatus::Failure; }
                        startHop(mv.WaitIndex);
                        mv.LastPos = pos;
                        mv.Stuck = 0.0f;
                        return BTStatus::Running;
                    }
                }
                mv.WaitLink = entt::null;
                mv.Repath -= dt;
                if (first || mv.Path.Points.size() < 2 || mv.Repath <= 0.0f || glm::length(flat(goal - mv.Goal)) > std::max(n.Radius, 0.5f)) {
                    // a path over the nav grid (a straight line without one), again every second (half a second when
                    // avoiding units) or when the goal moves; closed doors count (it waits at them) unless wait is 0
                    mv.Path = NavPath();
                    if (n.UseNavMesh) {                            // the navigation mesh (no unit avoidance there)
                        NavPathOptions o;
                        o.ClosedLinks = n.Wait > 0.0f;
                        if (M.EnsureNavMesh()) M.NavM->FindPath(pos, goal, o, mv.Path);
                    }
                    else if (M.EnsureNav() && M.Nav) {
                        NavPathOptions o;
                        o.ClosedLinks = n.Wait > 0.0f;
                        std::vector<int> avoid;
                        if (n.AvoidUnits > 0.0f) {
                            M.UnitCells(H, sol::make_object(*M.Lua, sol::lua_nil), 0.4f, avoid);
                            std::sort(avoid.begin(), avoid.end());
                            avoid.erase(std::unique(avoid.begin(), avoid.end()), avoid.end());
                            o.AvoidCells = &avoid;
                            o.AvoidCost = n.AvoidUnits;
                        }
                        M.Nav->FindPath(pos, goal, o, mv.Path);
                    }
                    if (mv.Path.Points.size() < 2) { mv.Path.Points = { pos, goal }; mv.Offset = 0.0f; }
                    else mv.Offset = pos.y - mv.Path.Points.front().y;   // the origin's height above the floor
                    mv.Next = 1;
                    mv.Goal = goal;
                    mv.Repath = n.AvoidUnits > 0.0f ? 0.5f : 1.0f;
                    if (first) { mv.LastPos = pos; mv.Stuck = 0.0f; }
                }
                while (mv.Next + 1 < mv.Path.Points.size() && glm::length(flat(mv.Path.Points[mv.Next] - pos)) < 0.15f) {
                    mv.Next++;
                    for (const NavPathLink& l : mv.Path.Links)          // reached a nav link's start: cross it
                        if ((size_t)l.Point + 1 == mv.Next && linkDef(l.Link)) {
                            startHop(l.Link);
                            return BTStatus::Running;
                        }
                }
                const glm::vec3 wp = mv.Path.Points[mv.Next] + glm::vec3(0.0f, mv.Offset, 0.0f);
                glm::vec3 d = flat(wp - pos);
                const float len = glm::length(d);
                const float speed = std::max(n.Speed, 0.0f);
                if (len > 1e-5f) d /= len;
                TurnTowards(d, 540.0f * dt);
                SetAnimParam(n.AnimParam, speed);
                if (character) {
                    const float v = dt > 0.0f ? std::min(speed, len / dt) : speed;
                    M.Physics->SetCharacterMove(H, d * v);
                }
                else if (dt > 0.0f) {
                    const float step = std::min(speed * dt, len);
                    glm::vec3 next = pos + d * step;
                    next.y = pos.y + (wp.y - pos.y) * (len > 1e-5f ? step / len : 1.0f);
                    S().SetWorldPosition(H, next);
                }
                // no progress for 3 s: give up (blocked by something the grid doesn't know)
                if (glm::length(flat(pos - mv.LastPos)) > 0.2f) { mv.LastPos = pos; mv.Stuck = 0.0f; }
                else if ((mv.Stuck += dt) > 3.0f) { StopMove(n, index); return BTStatus::Failure; }
                return BTStatus::Running;
            }

            BTStatus Leaf(const BTNode& n, int index, bool first, float dt) override {
                Dt = dt;
                auto& reg = S().Registry();
                switch (n.Kind) {
                case BTKind::Action: {
                    if (n.Call.empty()) return Run_(n, n.Code, false) ? BTStatus::Success : BTStatus::Failure;
                    sol::table env = M.BehaviorEnv(H, Run);
                    sol::object fn = env[n.Call];
                    if (fn.get_type() != sol::type::function) { Fail(n, "no function '" + n.Call + "' in the entity's script"); return BTStatus::Failure; }
                    if (first || !Run.Mem[index].valid()) Run.Mem[index] = M.Lua->create_table();
                    sol::protected_function f = fn.as<sol::protected_function>();
                    sol::protected_function_result r = f(M.MakeEntity(H), Run.Blackboard, Run.Mem[index], dt);
                    if (!r.valid()) { sol::error e = r; Fail(n, e.what()); return BTStatus::Failure; }
                    if (r.get_type() == sol::type::none) return BTStatus::Success;
                    sol::object o = r.get<sol::object>();
                    if (o.is<std::string>()) {
                        const std::string s = o.as<std::string>();
                        if (s == "running") return BTStatus::Running;
                        if (s == "failure") return BTStatus::Failure;
                        if (s == "success") return BTStatus::Success;
                        Fail(n, n.Call + " returned \"" + s + "\" (running, success or failure)");
                        return BTStatus::Failure;
                    }
                    if (o.is<bool>()) return o.as<bool>() ? BTStatus::Success : BTStatus::Failure;
                    return BTStatus::Success;
                }
                case BTKind::Set: {
                    auto v = Run_(n, n.Code.empty() ? "nil" : n.Code, true);
                    if (!v) return BTStatus::Failure;
                    Run.Blackboard[n.Key] = *v;
                    return BTStatus::Success;
                }
                case BTKind::SetParam: {
                    if (!reg.all_of<AnimatorComponent>(H)) { Fail(n, "the entity has no Animator"); return BTStatus::Failure; }
                    auto v = Run_(n, n.Code.empty() ? "0" : n.Code, true);
                    if (!v) return BTStatus::Failure;
                    float f = 0.0f;
                    if (v->is<bool>()) f = v->as<bool>() ? 1.0f : 0.0f;
                    else if (v->get_type() == sol::type::number) f = v->as<float>();
                    else { Fail(n, "the value is not a number or a boolean"); return BTStatus::Failure; }
                    auto& an = reg.get<AnimatorComponent>(H);
                    if (an.GraphData && !an.GraphData->FindParam(n.Key)) { Fail(n, "the animation graph has no parameter \"" + n.Key + "\""); return BTStatus::Failure; }
                    an.Params[n.Key] = f;
                    return BTStatus::Success;
                }
                case BTKind::PlayState: {
                    if (!reg.all_of<AnimatorComponent>(H)) { Fail(n, "the entity has no Animator"); return BTStatus::Failure; }
                    return AnimGraphPlayState(reg.get<AnimatorComponent>(H), (size_t)n.Layer, n.Key, n.Blend) ? BTStatus::Success : BTStatus::Failure;
                }
                case BTKind::Log: {
                    sol::protected_function log = (*M.Lua)["log"];
                    if (log.valid()) log(n.Code);
                    return BTStatus::Success;
                }
                case BTKind::LookAt: {
                    glm::vec3 at;
                    if (!Resolve(n.Target, at)) { if (first) Fail(n, "can't find the target '" + n.Target + "'"); return BTStatus::Failure; }
                    const float left = TurnTowards(at - glm::vec3(S().GetWorldMatrix(H)[3]), std::max(n.Speed, 0.0f) * dt);
                    return left <= 3.0f ? BTStatus::Success : BTStatus::Running;
                }
                case BTKind::MoveTo: return MoveTo(n, index, first, dt);
                default: return BTStatus::Failure;
                }
            }

            void Abort(const BTNode& n, int index) override {
                if (n.Kind == BTKind::MoveTo) StopMove(n, index);
                Run.Mem.erase(index);
            }
            void Finished(const BTNode& n, int index) override {
                if (n.Kind == BTKind::MoveTo) StopMove(n, index);
                Run.Mem.erase(index);
            }
        };
    }

    void ScriptEngine::Impl::UpdateBehaviors(Scene& scene, float dt) {
        auto& reg = scene.Registry();
        for (auto it = Behaviors.begin(); it != Behaviors.end();) {
            if (!reg.valid(it->first) || !reg.all_of<BehaviorTreeComponent>(it->first)) {
                if (reg.valid(it->first)) StopBehavior(it->first, it->second);
                it = Behaviors.erase(it);
            }
            else ++it;
        }
        std::vector<entt::entity> handles;
        for (auto [h, bc] : reg.view<BehaviorTreeComponent>().each()) handles.push_back(h);
        for (auto h : handles) {
            if (!reg.valid(h) || !reg.all_of<BehaviorTreeComponent>(h)) continue;   // an earlier tree's Lua removed it
            if (!reg.get<BehaviorTreeComponent>(h).Enabled) {
                if (auto it = Behaviors.find(h); it != Behaviors.end() && !it->second.Run.Active().empty()) StopBehavior(h, it->second);
                continue;
            }
            // an entity script added this frame starts next frame: its functions aren't there yet
            if (const auto* sc = reg.try_get<ScriptComponent>(h); sc && !sc->Path.empty() && !Instances.count(h) && !Failed.count(h)) continue;
            BehaviorRun* run = BehaviorOf(h);
            if (!run) continue;
            LuaBehaviorHost host(*this, h, *run);
            host.Dt = dt;
            run->Run.Tick(host, dt);
        }
    }

    void ScriptEngine::Impl::BindBehaviors() {
        sol::state& lua = *Lua;
        // A tree given to add_behavior / e.behavior.tree: a path, or a table in the file's format (kept for this Play)
        auto treePath = [this](const sol::object& v) -> std::string {
            if (v.is<std::string>()) return v.as<std::string>();
            if (v.get_type() != sol::type::table) throw std::runtime_error("tree must be a path or a table");
            auto t = std::make_shared<BehaviorTree>();
            std::string err;
            if (!BehaviorTreeFromJson(ToJson(v), *t, err)) throw std::runtime_error("behaviour tree: " + err);
            const std::string path = "inline:" + std::to_string(++InlineTrees);
            BehaviorOverrides[path] = t;
            return path;
        };
        auto run = [this](const BehaviorRef& b) -> BehaviorRun& {
            b.E.Get<BehaviorTreeComponent>();
            BehaviorRun* r = BehaviorOf(b.E.Handle);
            if (!r) throw std::runtime_error("the behaviour tree can't run (see the Console)");
            return *r;
        };
        lua.new_usertype<BehaviorRef>("BehaviorTree", sol::no_constructor,
            "tree", sol::property(
                [](const BehaviorRef& b) { return b.E.Get<BehaviorTreeComponent>().Path; },
                [treePath](const BehaviorRef& b, sol::object v) { b.E.Get<BehaviorTreeComponent>().Path = treePath(v); }),
            "enabled", sol::property(
                [](const BehaviorRef& b) { return b.E.Get<BehaviorTreeComponent>().Enabled; },
                [](const BehaviorRef& b, bool v) { b.E.Get<BehaviorTreeComponent>().Enabled = v; }),
            "bb", sol::readonly_property([run](const BehaviorRef& b) { return run(b).Blackboard; }),
            "get", [run](const BehaviorRef& b, const std::string& key) -> sol::object { return run(b).Blackboard[key]; },
            "set", [run](const BehaviorRef& b, const std::string& key, sol::object v) { run(b).Blackboard[key] = v; },
            "status", sol::readonly_property([this](const BehaviorRef& b) {
                auto it = Behaviors.find(b.E.Handle);
                return std::string(it == Behaviors.end() ? "idle" : BTStatusName(it->second.Run.LastResult()));
            }),
            "ticks", sol::readonly_property([this](const BehaviorRef& b) { auto it = Behaviors.find(b.E.Handle); return it == Behaviors.end() ? 0u : it->second.Run.Ticks(); }),
            "runs", sol::readonly_property([this](const BehaviorRef& b) { auto it = Behaviors.find(b.E.Handle); return it == Behaviors.end() ? 0u : it->second.Run.Runs(); }),
            // the open nodes, root first: their names (or kind names when unnamed)
            "active", [this](const BehaviorRef& b) {
                sol::table out = Lua->create_table();
                auto it = Behaviors.find(b.E.Handle);
                if (it == Behaviors.end() || !it->second.Run.Tree()) return out;
                int i = 1;
                for (int id : it->second.Run.Active()) {
                    const BTNode* n = it->second.Run.Tree()->Find(id);
                    out[i++] = n->Name.empty() ? std::string(BehaviorTree::KindName(n->Kind)) : n->Name;
                }
                return out;
            },
            "running", [this](const BehaviorRef& b, const std::string& name) {
                auto it = Behaviors.find(b.E.Handle);
                if (it == Behaviors.end() || !it->second.Run.Tree()) return false;
                for (int id : it->second.Run.Active()) if (it->second.Run.Tree()->Find(id)->Name == name) return true;
                return false;
            },
            // the last result of the first node of that name: "idle" / "running" / "success" / "failure"
            "node_status", [this](const BehaviorRef& b, const std::string& name) {
                auto it = Behaviors.find(b.E.Handle);
                if (it == Behaviors.end() || !it->second.Run.Tree()) return std::string("idle");
                const auto& nodes = it->second.Run.Tree()->Nodes;
                for (size_t i = 0; i < nodes.size(); i++)
                    if (nodes[i].Name == name) return std::string(BTStatusName(it->second.Run.States()[i].Status));
                throw std::runtime_error("the tree has no node named '" + name + "'");
            },
            "restart", [this](const BehaviorRef& b) {
                if (auto it = Behaviors.find(b.E.Handle); it != Behaviors.end()) StopBehavior(b.E.Handle, it->second);
            });

        sol::usertype<ScriptEntity> ent = lua["Entity"];
        ent["behavior"] = sol::readonly_property([](const ScriptEntity& e) -> sol::optional<BehaviorRef> {
            if (e.Has<BehaviorTreeComponent>()) return BehaviorRef{ e };
            return sol::nullopt;
        });
        // e:add_behavior{ tree = path | table, enabled, blackboard = { key = value } }
        ent["add_behavior"] = [this, treePath](const ScriptEntity& e, sol::table opts) {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            for (auto& [k, v] : opts) {
                const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                if (key != "tree" && key != "enabled" && key != "blackboard") throw std::runtime_error("add_behavior: unknown key '" + key + "'");
            }
            BehaviorTreeComponent bc;
            bc.Path = treePath(opts["tree"]);
            bc.Enabled = opts.get<sol::optional<bool>>("enabled").value_or(true);
            if (auto it = Behaviors.find(e.Handle); it != Behaviors.end()) { StopBehavior(e.Handle, it->second); Behaviors.erase(it); }
            e.Owner->Registry().emplace_or_replace<BehaviorTreeComponent>(e.Handle, bc);
            BehaviorRun* r = BehaviorOf(e.Handle);
            if (!r) throw std::runtime_error("add_behavior: the tree can't be read (see the Console)");
            if (auto bb = opts.get<sol::optional<sol::table>>("blackboard"))
                for (auto& [k, v] : *bb) r->Blackboard[k] = v;
            return BehaviorRef{ e };
        };

        sol::table behavior = lua.create_named_table("behavior");
        // behavior.issues(path | table): the problems the editor lists (empty = none)
        behavior.set_function("issues", [this](sol::object v) {
            sol::table out = Lua->create_table();
            std::shared_ptr<const BehaviorTree> t;
            if (v.is<std::string>()) {
                std::string err;
                t = LoadBehaviorTree(v.as<std::string>(), &err);
                if (!t) { out[1] = err; return out; }
            }
            else {
                auto bt = std::make_shared<BehaviorTree>();
                std::string err;
                if (!BehaviorTreeFromJson(ToJson(v), *bt, err)) { out[1] = err; return out; }
                t = bt;
            }
            int i = 1;
            for (const auto& s : t->Issues()) out[i++] = s;
            return out;
        });
        behavior.set_function("kinds", [this]() {
            sol::table out = Lua->create_table();
            for (int i = 0; i < (int)BTKind::Count; i++) out[i + 1] = std::string(BehaviorTree::KindName((BTKind)i));
            return out;
        });
    }

    void ScriptEngine::Reload(Scene& scene) {
        if (!m_Impl->Lua) return;
        const float time = m_Impl->Time;
        Stop(scene);
        Start(scene);
        m_Impl->Time = time;
        ENGINE_INFO("Scripts reloaded");
    }

} // namespace Engine

namespace Engine {
    const AccessibilitySettings& ScriptEngine::Accessibility() const { return m_Impl->Access; }
    uint32_t ScriptEngine::AccessibilityRevision() const { return m_Impl->AccessRevision; }
    Subtitles& ScriptEngine::GetSubtitles() { return m_Impl->Subs; }
    std::vector<SubtitleLine> ScriptEngine::SubtitleLines() const { return m_Impl->Subs.Visible(m_Impl->Access); }
    void ScriptEngine::SetAccessibility(const AccessibilitySettings& s, bool notify) {
        Impl& m = *m_Impl;
        if (s == m.Access) return;
        m.Access = s;
        m.AccessRevision++;
        m.UIC.SetReduceMotion(s.ReduceMotion);
        if (notify && m.Lua) EmitEvent("accessibility_changed", AccessibilityToJson(s, true));
    }
}

// ---- lip sync
namespace Engine {

    std::shared_ptr<const std::vector<LipSyncCue>> ScriptEngine::Impl::LipCuesFor(const std::string& clip, bool analyze, bool fileFirst) {
        if (clip.empty()) return nullptr;
        if (fileFirst) {
            const std::string key = "f:" + clip;
            auto it = LipCues.find(key);
            if (it == LipCues.end()) {
                std::shared_ptr<std::vector<LipSyncCue>> cues;
                std::ifstream in(std::filesystem::u8path(Mounts::File(AssetDir, LipSync::CuePath(clip))), std::ios::binary);
                if (in) {
                    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    cues = std::make_shared<std::vector<LipSyncCue>>();
                    std::string error;
                    if (!LipSync::ParseCues(text, *cues, &error)) {
                        ENGINE_WARN("Lip sync: {}: {}", LipSync::CuePath(clip), error);
                        cues.reset();
                    }
                }
                it = LipCues.emplace(key, cues).first;
            }
            if (it->second || !analyze) return it->second;
        }
        if (!analyze) return nullptr;
        const std::string key = "a:" + clip;
        auto it = LipCues.find(key);
        if (it == LipCues.end()) {
            std::shared_ptr<std::vector<LipSyncCue>> cues;
            std::vector<float> mono;
            constexpr uint32_t kRate = 16000;
            if (Audio && Audio->DecodeMono(clip, kRate, mono)) cues = std::make_shared<std::vector<LipSyncCue>>(LipSync::Analyze(mono, kRate));
            else ENGINE_WARN("Lip sync: can't read '{}' to analyse it", clip);
            it = LipCues.emplace(key, cues).first;
        }
        return it->second;
    }

    void ScriptEngine::Impl::UpdateLipSync(Scene& scene, float dt) {
        auto& reg = scene.Registry();
        static thread_local std::vector<float> target;
        for (auto [e, ls, mr] : reg.view<LipSyncComponent, MeshRendererComponent>().each()) {
            const Model* model = dynamic_cast<const Model*>(mr.Geometry.get());
            const uint32_t n = model ? model->MorphCount() : 0;
            if (n == 0) { ls.Weights.clear(); ls.Viseme = 'X'; continue; }
            char vis = 'X';
            if (ls.Own) {                                    // a line started by script: its own clock
                ls.Time += dt;
                const float end = ls.Cues && !ls.Cues->empty() ? ls.Cues->back().End : 0.0f;
                if (ls.Time < end) vis = LipSync::VisemeAt(*ls.Cues, ls.Time);
                else ls.Own = false;
            }
            else {                                           // the Audio Source of this entity or of the one named
                entt::entity src = e;
                if (!ls.Source.empty()) {
                    src = entt::null;
                    for (auto [o, tag] : reg.view<TagComponent>().each()) if (tag.Tag == ls.Source) { src = o; break; }
                }
                float t = 0.0f;
                if (src != entt::null && Audio && reg.all_of<AudioSourceComponent>(src) && Audio->SourceTime(src, t)) {
                    const std::string& clip = reg.get<AudioSourceComponent>(src).Clip;
                    if (ls.Sound != clip || !ls.Cues) { ls.Sound = clip; ls.Cues = LipCuesFor(clip, ls.Auto); }
                    ls.Time = t;
                    if (ls.Cues) vis = LipSync::VisemeAt(*ls.Cues, t);
                }
            }
            ls.Viseme = vis;
            target.assign(n, 0.0f);
            for (const auto& [names, w] : LipShapesOf(ls, vis))
                if (const int i = LipShapeTarget(*model, names); i >= 0) target[i] += w;
            if (ls.Weights.size() != n) ls.Weights.assign(n, 0.0f);
            const float k = ls.Smoothing > 0.0f ? 1.0f - std::exp(-dt / ls.Smoothing) : 1.0f;
            for (uint32_t i = 0; i < n; i++) ls.Weights[i] += (target[i] - ls.Weights[i]) * k;
        }
    }
}
