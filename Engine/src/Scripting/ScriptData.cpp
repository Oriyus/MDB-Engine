// ui.show layouts, the database, NPCs, quests, materials (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    namespace {

        // A layout's expressions, run in one environment (made per ui.show call)
        class LuaUIEval final : public UIDocEvaluator {
        public:
            LuaUIEval(ScriptEngine::Impl& m, sol::table env, std::string path) : M(m), Env(std::move(env)), Path(std::move(path)) {}

            std::string Text(const std::string& text) override {
                std::string out;
                size_t i = 0;
                while (i < text.size()) {
                    const size_t start = text.find("{=", i);
                    if (start == std::string::npos) { out += text.substr(i); break; }
                    const size_t end = text.find('}', start + 2);
                    if (end == std::string::npos) { out += text.substr(i); break; }
                    out += text.substr(i, start - i);
                    const auto v = Eval(text.substr(start + 2, end - start - 2), true);
                    out += v ? ToString(*v) : std::string("?");
                    i = end + 1;
                }
                return out;
            }
            bool Bool(const std::string& expr, bool fallback) override {
                const auto v = Eval(expr, true);
                if (!v) return fallback;                          // failed (reported once)
                if (!v->valid()) return false;                    // nil
                return v->get_type() != sol::type::lua_nil && v->get_type() != sol::type::none &&
                       !(v->get_type() == sol::type::boolean && !v->as<bool>());
            }
            float Number(const std::string& expr, float fallback) override {
                const auto v = Eval(expr, true);
                return v && v->valid() && v->get_type() == sol::type::number ? v->as<float>() : fallback;
            }
            int BeginRepeat(const std::string& expr) override {
                Frame f;
                f.Index = Env.raw_get<sol::object>("index");
                f.Item = Env.raw_get<sol::object>("item");
                const auto v = Eval(expr, true);
                int n = 0;
                if (v && v->valid() && v->get_type() == sol::type::number) n = (int)v->as<double>();
                else if (v && v->valid() && v->get_type() == sol::type::table) { f.List = v->as<sol::table>(); n = (int)f.List.size(); }
                Stack.push_back(std::move(f));
                return n;
            }
            void SetRepeat(int index) override {
                if (Stack.empty()) return;
                const Frame& f = Stack.back();
                Env.raw_set("index", index);
                if (f.List.valid()) Env.raw_set("item", f.List.raw_get<sol::object>(index));
                else Env.raw_set("item", sol::lua_nil);
            }
            void EndRepeat() override {
                if (Stack.empty()) return;
                Env.raw_set("index", Stack.back().Index);
                Env.raw_set("item", Stack.back().Item);
                Stack.pop_back();
            }
            void Run(const std::string& code) override { Eval(code, false); }
            void Event(const std::string& name, const UINode& node, int index) override;

        private:
            struct Frame { sol::object Index, Item; sol::table List; };
            ScriptEngine::Impl& M;
            sol::table Env;
            std::string Path;
            std::vector<Frame> Stack;

            std::optional<sol::object> Eval(const std::string& code, bool expression);   // nullopt: it failed
            static std::string ToString(const sol::object& v) {
                if (!v.valid()) return "";                    // nil
                switch (v.get_type()) {
                case sol::type::lua_nil: case sol::type::none: return "";
                case sol::type::number: {
                    const double d = v.as<double>();
                    char buf[64];
                    if (std::floor(d) == d && std::abs(d) < 1e15) std::snprintf(buf, sizeof buf, "%lld", (long long)d);
                    else std::snprintf(buf, sizeof buf, "%g", d);
                    return buf;
                }
                case sol::type::string: return v.as<std::string>();
                case sol::type::boolean: return v.as<bool>() ? "true" : "false";
                default: {
                    sol::state_view lua(v.lua_state());
                    sol::protected_function ts = lua["tostring"];
                    auto r = ts(v);
                    return r.valid() ? r.get<std::string>() : "?";
                }
                }
            }
        };
    }

    // A chunk is compiled once per text (with no environment) and pointed at this call's environment each time
    std::optional<sol::object> LuaUIEval::Eval(const std::string& code, bool expression) {
        sol::state& lua = *M.Lua;
        const std::string key = (expression ? "e:" : "s:") + code;
        auto it = M.UICode.find(key);
        if (it == M.UICode.end()) {
            sol::load_result chunk = lua.load(expression ? "return " + code : code, "=" + Path, sol::load_mode::text);
            if (!chunk.valid()) {
                sol::error err = chunk;
                if (M.UICodeFailed.insert(Path + "|" + key).second) M.ReportError("ui " + Path + ": " + err.what());
                M.UICode[key] = sol::protected_function();
                return std::nullopt;
            }
            it = M.UICode.emplace(key, chunk.get<sol::protected_function>()).first;
        }
        if (!it->second.valid()) return std::nullopt;
        SetChunkEnv(it->second, Env);
        sol::protected_function_result r = it->second();
        if (!r.valid()) {
            sol::error err = r;
            if (M.UICodeFailed.insert(Path + "|" + key).second) M.ReportError("ui " + Path + " (" + code + "): " + err.what());
            return std::nullopt;
        }
        if (r.return_count() == 0) return sol::make_object(lua, sol::lua_nil);
        return r.get<sol::object>(0);
    }

    void LuaUIEval::Event(const std::string& name, const UINode& node, int index) {
        if (M.Events.size() >= 1024) return;
        sol::table data = M.Lua->create_table_with("ui", Path, "widget", node.Name, "index", index);
        M.Events.push_back({ name, data });
    }

    void ScriptEngine::Impl::BindUIDocuments() {
        sol::state& lua = *Lua;
        // vars first, then the script's own globals (which fall back to the shared ones); assignments go to the script
        UIProxy = lua.safe_script(R"(
            return function(vars, env)
                return setmetatable({}, {
                    __index = function(_, k)
                        if vars ~= nil then local v = vars[k]; if v ~= nil then return v end end
                        return env[k]
                    end,
                    __newindex = env })
            end)").get<sol::protected_function>();

        sol::table ui = lua["ui"];
        ui.set_function("show", [this](sol::this_environment te, const std::string& path, sol::optional<sol::table> opts)
            -> std::tuple<sol::object, int> {
            sol::object none = sol::make_object(*Lua, sol::lua_nil);
            if (!Resources.LoadUIDocument) return { none, 0 };
            auto doc = Resources.LoadUIDocument(path);
            if (!doc) return { none, 0 };
            sol::table callerEnv = te ? sol::table(static_cast<sol::environment&>(te)) : sol::table(Lua->globals());
            sol::object vars = opts ? opts->get<sol::object>("vars") : none;
            auto made = UIProxy(vars, callerEnv);
            if (!made.valid()) return { none, 0 };
            sol::table env = made.get<sol::table>();
            const std::string id = opts ? opts->get<sol::optional<std::string>>("id").value_or(path) : path;
            LuaUIEval eval(*this, env, path);
            const UIDocResult r = DrawUIDocument(UIC, *doc, eval, id, UI);
            if (r.Clicked.empty()) return { none, 0 };
            return { sol::make_object(*Lua, r.Clicked), r.Index };
        });
    }

    void ScriptEngine::Impl::RefreshDatabase() {
        auto db = Resources.LoadDatabase ? Resources.LoadDatabase() : nullptr;
        if (!db) db = std::make_shared<GameDatabase>();
        if (db != Db) { Db = db; DbJson = Db->ToJson(); }
    }

    NpcComponent& ScriptEngine::Impl::Npc(const ScriptEntity& e) {
        auto& n = e.Get<NpcComponent>();
        if (!n.Ready) Characters::Prepare(n, DB(), Rng);
        return n;
    }

    void ScriptEngine::Impl::PrepareNpcs(Scene& scene) {
        for (auto [e, n] : scene.Registry().view<NpcComponent>().each())
            if (!n.Ready) Characters::Prepare(n, DB(), Rng);
    }

    void ScriptEngine::Impl::TickNpcs(Scene& scene, float dt) {
        std::vector<entt::entity> died;
        for (auto [e, n] : scene.Registry().view<NpcComponent>().each())
            if (n.Ready && Characters::Tick(n, DB(), dt)) died.push_back(e);
        for (entt::entity e : died) Kill(e);
    }

    sol::object ScriptEngine::Impl::Record(const char* table, const std::string& id) {
        if (auto it = DbJson.find(table); it != DbJson.end())
            for (const auto& r : *it)
                if (r.value("id", std::string()) == id) return FromJson(r);
        return sol::make_object(*Lua, sol::lua_nil);
    }

    void ScriptEngine::Impl::Outcome(entt::entity h, const std::string& item, const Characters::Outcome& o) {
        for (const auto& [name, amount] : o.Events)
            Events.push_back({ name, sol::make_object(*Lua, Lua->create_table_with("entity", Wrap(h), "item", item, "amount", amount)) });
        if (o.Died) Kill(h);
    }

    void ScriptEngine::Impl::Kill(entt::entity h) {
        auto& reg = ActiveScene->Registry();
        if (!reg.valid(h) || !reg.all_of<NpcComponent>(h)) return;
        auto& n = reg.get<NpcComponent>(h);
        if (!n.Ready) Characters::Prepare(n, DB(), Rng);
        if (n.Dead) return;
        const std::string id = n.Id;
        const auto drops = Characters::Die(n);
        const glm::vec3 pos = glm::vec3(ActiveScene->GetWorldMatrix(h)[3]);
        // the loot lands in a ring round its feet
        sol::table list = Lua->create_table();
        std::uniform_real_distribution<float> U(0.0f, 1.0f);
        const float turn = U(Rng) * 6.2831853f;
        for (size_t i = 0; i < drops.size(); i++) {
            const float a = turn + 6.2831853f * (float)i / (float)drops.size();
            const float r = drops.size() == 1 ? 0.5f : 0.7f + 0.3f * U(Rng);
            const entt::entity p = Characters::MakePickup(*ActiveScene, DB(), drops[i].Item, drops[i].Count,
                                                          pos + glm::vec3(std::cos(a) * r, 0.0f, std::sin(a) * r), Resources, Prefabs);
            list.add(Wrap(p));
        }
        const NpcDef* def = DB().Npc(id);
        auto data = [&]() {
            return sol::make_object(*Lua, Lua->create_table_with("entity", Wrap(h), "npc", id, "position", pos, "drops", list));
        };
        Events.push_back({ "npc_died", data() });
        if (def && !def->DeathEvent.empty()) Events.push_back({ def->DeathEvent, data() });
        if (auto* rc = reg.try_get<RagdollComponent>(h)) {   // it goes limp and stays (scripts can remove it later)
            rc->Active = true;
            return;
        }
        if (!def || def->RemoveOnDeath) PendingDestroy.push_back(h);
    }

    // ---- material files: read their values, change them for everything using them (until Play stops)
    void ScriptEngine::Impl::BindMaterials() {
        sol::state& lua = *Lua;
        sol::table mt = lua.create_named_table("material");
        auto load = [this](const std::string& path) {
            auto m = Resources.LoadMaterial ? Resources.LoadMaterial(path) : nullptr;
            if (!m || m->Missing) throw std::runtime_error("no material file '" + path + "'");
            return m;
        };
        mt.set_function("exists", [this](const std::string& path) {
            auto m = Resources.LoadMaterial && !path.empty() ? Resources.LoadMaterial(path) : nullptr;
            return m && !m->Missing;
        });
        // Every value after the parent's (MaterialAsset.h names the keys; colours are vec3)
        mt.set_function("get", [this, load](const std::string& path) {
            auto m = load(path);
            nlohmann::json j = MaterialDescToJson(m->Desc);
            sol::table t = Lua->create_table();
            for (auto it = j.begin(); it != j.end(); ++it) {
                const auto& v = it.value();
                if (v.is_array() && v.size() == 3) t[it.key()] = glm::vec3(v[0].get<float>(), v[1].get<float>(), v[2].get<float>());
                else t[it.key()] = FromJson(v);
            }
            if (!m->Parent().empty()) t["parent"] = m->Parent();
            t["error"] = m->Error;                          // "" = fine (a graph that fails to compile says so)
            t["terrain_graph"] = m->LayerGraph != nullptr;  // usable on a terrain layer
            return t;
        });
        // A shader graph file: { ok, errors, node_errors { [id] = text }, uses (sub-graph files), subgraph, inputs / outputs
        // ({ name, type }), params (names, sub-graphs' included), nodes (count after expanding sub-graphs) }
        mt.set_function("graph_info", [this](const std::string& path) {
            auto g = LoadShaderGraphFile(path);
            if (!g) throw std::runtime_error("material.graph_info: can't read '" + path + "'");
            const SGCompiled c = CompileShaderGraph(*g);
            sol::table t = Lua->create_table();
            t["ok"] = c.Ok;
            sol::table errs = Lua->create_table(), nerrs = Lua->create_table(), uses = Lua->create_table(), params = Lua->create_table();
            for (const std::string& e : c.Errors) errs.add(e);
            for (const auto& [id, e] : c.NodeErrors) nerrs[id] = e;
            for (const std::string& u : c.Uses) uses.add(u);
            for (const SGParam& p : c.Params) if (!p.Name.empty() && p.Name[0] != '_') params.add(p.Name);
            t["errors"] = errs; t["node_errors"] = nerrs; t["uses"] = uses; t["params"] = params;
            t["subgraph"] = g->IsSubgraph;
            auto ports = [&](const std::vector<SGPort>& v) {
                sol::table l = Lua->create_table();
                for (const SGPort& p : v) l.add(Lua->create_table_with("name", p.Name, "type", p.Type));
                return l;
            };
            t["inputs"] = ports(g->Inputs);
            t["outputs"] = ports(g->Outputs);
            t["nodes"] = (int)(ShaderGraphHasSubgraphs(*g) ? ResolveShaderGraph(*g).Graph.Nodes.size() : g->Nodes.size());
            t["code"] = c.Code;
            return t;
        });
        // A shader graph material's param, for everything using the file; put back when Play stops
        mt.set_function("set_param", [this, load](const std::string& path, const std::string& name, sol::object value) {
            auto m = load(path);
            if (!m->Desc.IsGraph()) throw std::runtime_error("material.set_param: " + path + " doesn't use a shader graph");
            nlohmann::json v;
            if (value.is<glm::vec3>()) { const glm::vec3 c = value.as<glm::vec3>(); v = nlohmann::json::array({ c.x, c.y, c.z }); }
            else v = ToJson(value);
            if (!v.is_number() && !v.is_string() && !v.is_array()) throw std::runtime_error("material.set_param: a number, a list, a vec3 or a texture path");
            if (!MaterialOriginals.count(path)) MaterialOriginals[path] = m->File;
            nlohmann::json file = m->File;
            if (!file.contains("params") || !file["params"].is_object()) file["params"] = nlohmann::json::object();
            file["params"][name] = v;
            if (Resources.SetMaterialFile) Resources.SetMaterialFile(path, file);
        });
        // One value, for every part and terrain layer using the file; put back when Play stops (nothing is saved)
        mt.set_function("set", [this, load](const std::string& path, const std::string& key, sol::object value) {
            auto m = load(path);
            static const MaterialDesc def;
            const nlohmann::json known = MaterialDescToJson(def);
            const auto slot = known.find(key);
            if (slot == known.end() || key == "shader") throw std::runtime_error("material.set: unknown key '" + key + "'");
            nlohmann::json v;
            if (value.is<glm::vec3>()) { const glm::vec3 c = value.as<glm::vec3>(); v = nlohmann::json::array({ c.x, c.y, c.z }); }
            else if (value.get_type() == sol::type::table) v = ToJson(value);
            else v = ToJson(value);
            if (slot->type_name() != std::string(v.type_name()) && !(slot->is_number() && v.is_number()))
                throw std::runtime_error("material.set: " + key + " takes a " + slot->type_name());
            if (!MaterialOriginals.count(path)) MaterialOriginals[path] = m->File;
            nlohmann::json file = m->File;
            file[key] = v;
            if (Resources.SetMaterialFile) Resources.SetMaterialFile(path, file);
        });
    }

    // ---------------------------------------------------------------- quests
    const QuestDef* ScriptEngine::Impl::QuestDefOf(const std::string& id) {
        if (auto it = InlineQuests.find(id); it != InlineQuests.end()) return &it->second;
        if (Resources.LoadQuests) QuestFile = Resources.LoadQuests();
        return QuestFile ? QuestFile->Quest(id) : nullptr;
    }

    std::vector<const QuestDef*> ScriptEngine::Impl::AllQuestDefs() {
        std::vector<const QuestDef*> out;
        if (Resources.LoadQuests) QuestFile = Resources.LoadQuests();
        if (QuestFile) for (const auto& q : QuestFile->Quests) if (!InlineQuests.count(q.Id)) out.push_back(&q);
        for (const auto& [id, q] : InlineQuests) out.push_back(&q);
        return out;
    }

    sol::object ScriptEngine::Impl::QuestRun(const std::string& code, bool expression, const std::string& where) {
        const std::string key = (expression ? "e:" : "s:") + code;
        if (QuestCodeFailed.count(key)) return sol::make_object(*Lua, sol::lua_nil);
        auto it = QuestCode.find(key);
        if (it == QuestCode.end()) {
            sol::load_result r = Lua->load(expression ? "return (" + code + ")" : code, "=" + where);
            if (!r.valid()) {
                sol::error err = r;
                ReportError("[script] " + where + ": " + err.what());
                QuestCodeFailed.insert(key);
                return sol::make_object(*Lua, sol::lua_nil);
            }
            it = QuestCode.emplace(key, r.get<sol::protected_function>()).first;
        }
        sol::protected_function_result res = it->second();
        if (!res.valid()) {
            sol::error err = res;
            ReportError("[script] " + where + ": " + err.what());
            QuestCodeFailed.insert(key);               // reported once
            return sol::make_object(*Lua, sol::lua_nil);
        }
        return res.get<sol::object>();
    }

    void ScriptEngine::Impl::QuestApply(std::vector<QuestChange>& changes) {
        for (size_t i = 0; i < changes.size(); i++) {
            const QuestChange c = changes[i];
            const QuestDef* def = QuestDefOf(c.Quest);
            if (!def) continue;
            using W = QuestChange::What;
            switch (c.Kind) {
            case W::Started:
                Events.push_back({ "quest_started", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "title", def->Title)) });
                if (!def->OnStart.empty()) QuestRun(def->OnStart, false, "quest " + c.Quest + " onStart");
                break;
            case W::Updated:
                Events.push_back({ "quest_updated", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "objective", c.Objective,
                                                                                                  "count", c.Count, "target", c.Target)) });
                break;
            case W::ObjectiveDone: {
                sol::table t = Lua->create_table_with("quest", c.Quest, "objective", c.Objective);
                if (const QuestObjective* o = def->Objective(c.Objective); o && !o->Group.empty()) t["group"] = o->Group;
                Events.push_back({ "objective_completed", sol::make_object(*Lua, t) });
                break;
            }
            case W::ObjectiveMissed:
                Events.push_back({ "objective_missed", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "objective", c.Objective,
                                                                                                     "count", c.Count, "target", c.Target)) });
                break;
            case W::Completed: {
                Events.push_back({ "quest_completed", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "title", def->Title)) });
                if (!def->OnComplete.empty()) QuestRun(def->OnComplete, false, "quest " + c.Quest + " onComplete");
                std::vector<std::string> next = def->Next;          // the quest's own, then those of the branches taken
                for (const auto& o : def->Objectives)
                    if (Quests.ObjectiveDone(c.Quest, o.Id)) next.insert(next.end(), o.Next.begin(), o.Next.end());
                for (const std::string& n : next)
                    if (const QuestDef* nd = QuestDefOf(n)) Quests.Start(*nd, changes);
                    else ReportError("[script] quest " + c.Quest + ": next quest '" + n + "' doesn't exist");
                break;
            }
            case W::Failed:
                Events.push_back({ "quest_failed", sol::make_object(*Lua, Lua->create_table_with("quest", c.Quest, "title", def->Title, "reason", c.Reason)) });
                if (!def->OnFail.empty()) QuestRun(def->OnFail, false, "quest " + c.Quest + " onFail");
                break;
            }
        }
    }

    void ScriptEngine::Impl::QuestOnEvent(const std::string& name, const sol::object& data) {
        if (Quests.All().empty()) return;
        std::string npc;
        if (name == "npc_died" && data.is<sol::table>()) npc = data.as<sol::table>().get<sol::optional<std::string>>("npc").value_or("");
        std::vector<QuestChange> changes;
        std::vector<std::string> active;
        for (const auto& [id, s] : Quests.All()) if (s.Status == QuestStatus::Active) active.push_back(id);
        for (const std::string& id : active) {
            const QuestDef* def = QuestDefOf(id);
            if (!def) continue;
            for (const auto& o : def->Objectives) {
                const bool hit = (o.Kind == ObjectiveKind::Event && o.Event == name) ||
                                 (o.Kind == ObjectiveKind::Kill && !npc.empty() && o.Npc == npc);
                if (hit && Quests.Status(id) == QuestStatus::Active) Quests.Progress(*def, o.Id, 1, changes);
            }
        }
        QuestApply(changes);
    }

    void ScriptEngine::Impl::UpdateQuests(float dt) {
        Quests.Time += dt;
        if (Quests.All().empty()) return;
        std::vector<QuestChange> changes;
        std::vector<std::string> active;
        for (const auto& [id, s] : Quests.All()) if (s.Status == QuestStatus::Active) active.push_back(id);
        // timers every frame (cheap: only quests that have them)
        for (const std::string& id : active)
            if (const QuestDef* def = QuestDefOf(id); def && def->HasTimers()) Quests.Expire(*def, changes);
        if (!changes.empty()) {
            QuestApply(changes);
            changes.clear();
            active.clear();
            for (const auto& [id, s] : Quests.All()) if (s.Status == QuestStatus::Active) active.push_back(id);
        }
        QuestCheckTimer -= dt;
        if (QuestCheckTimer > 0.0f) return;
        QuestCheckTimer = 0.25f;
        for (const std::string& id : active) {
            const QuestDef* def = QuestDefOf(id);
            if (!def) continue;
            for (const auto& o : def->Objectives) {
                if (o.Kind != ObjectiveKind::Check || o.Check.empty() || Quests.ObjectiveDone(id, o.Id) || Quests.Status(id) != QuestStatus::Active) continue;
                const sol::object v = QuestRun(o.Check, true, "quest " + id + " objective " + o.Id);
                if (v.valid() && v.get_type() != sol::type::lua_nil && !(v.is<bool>() && !v.as<bool>()))
                    Quests.CompleteObjective(*def, o.Id, changes);
            }
        }
        QuestApply(changes);
    }

    sol::table ScriptEngine::Impl::QuestTable(const QuestDef& def) {
        const QuestState* s = Quests.State(def.Id);
        const QuestStatus status = s ? s->Status : QuestStatus::Inactive;
        sol::table t = Lua->create_table_with("id", def.Id, "title", def.Title, "description", def.Description, "category", def.Category,
                                              "giver", def.Giver, "rewards", def.Rewards, "status", QuestStatusName(status),
                                              "tracked", Quests.Tracked == def.Id, "auto_complete", def.AutoComplete);
        if (s) { t["started"] = s->Started; t["order"] = s->Order; if (s->Finished >= 0.0f) t["finished"] = s->Finished; }
        if (s && status == QuestStatus::Failed) t["reason"] = s->Reason;
        t["time_limit"] = def.TimeLimit;
        t["timeout"] = def.TimeoutCompletes ? "complete" : "fail";
        if (const float left = Quests.TimeLeft(def); left >= 0.0f) t["time_left"] = left;
        sol::table objs = Lua->create_table();
        int i = 1;
        for (const auto& o : def.Objectives) {
            const int count = Quests.Count(def.Id, o.Id);
            const bool done = Quests.ObjectiveDone(def.Id, o.Id);
            std::string text = o.Text;
            for (auto [key, val] : { std::pair<std::string, int>{ "{count}", count }, { "{target}", o.Target } })
                for (size_t p = text.find(key); p != std::string::npos; p = text.find(key, p)) text.replace(p, key.size(), std::to_string(val));
            const bool missed = Quests.ObjectiveMissed(def.Id, o.Id);
            const bool shown = !o.Hidden || count > 0 || done || missed || (status != QuestStatus::Active && status != QuestStatus::Inactive);
            sol::table ot = Lua->create_table_with("id", o.Id, "text", text, "kind", ObjectiveKindName(o.Kind), "count", count, "target", o.Target,
                                                   "done", done, "optional", o.Optional, "hidden", o.Hidden, "shown", shown,
                                                   "marker", o.Marker, "missed", missed, "closed", Quests.ObjectiveClosed(def, o.Id),
                                                   "group", o.Group, "time_limit", o.TimeLimit);
            if (const float left = Quests.TimeLeft(def, o.Id); left >= 0.0f) ot["time_left"] = left;
            sol::table onext = Lua->create_table();
            for (size_t k = 0; k < o.Next.size(); k++) onext[k + 1] = o.Next[k];
            ot["next"] = onext;
            objs[i++] = ot;
        }
        t["objectives"] = objs;
        sol::table notes = Lua->create_table();
        if (s) { int n = 1; for (const auto& note : s->Notes) notes[n++] = Lua->create_table_with("time", note.Time, "text", note.Text); }
        t["notes"] = notes;
        sol::table next = Lua->create_table();
        for (size_t k = 0; k < def.Next.size(); k++) next[k + 1] = def.Next[k];
        t["next"] = next;
        return t;
    }

    void ScriptEngine::Impl::BindQuests() {
        sol::state& lua = *Lua;
        sol::table q = lua.create_named_table("quest");
        auto need = [this](const std::string& id) -> const QuestDef& {
            const QuestDef* d = QuestDefOf(id);
            if (!d) throw std::runtime_error("quest: no quest '" + id + "' (Assets/Data/quests.json or quest.define)");
            return *d;
        };
        auto needObjective = [](const QuestDef& d, const std::string& obj) {
            if (!d.Objective(obj)) throw std::runtime_error("quest " + d.Id + ": no objective '" + obj + "'");
        };
        q.set_function("exists", [this](const std::string& id) { return QuestDefOf(id) != nullptr; });
        q.set_function("start", [this, need](const std::string& id) {
            std::vector<QuestChange> ch;
            const bool ok = Quests.Start(need(id), ch);
            QuestApply(ch);
            return ok;
        });
        q.set_function("complete", [this, need](const std::string& id) {
            std::vector<QuestChange> ch;
            const bool ok = Quests.Complete(need(id), ch);
            QuestApply(ch);
            return ok;
        });
        q.set_function("fail", [this, need](const std::string& id, sol::optional<std::string> reason) {
            std::vector<QuestChange> ch;
            const bool ok = Quests.Fail(need(id), ch, reason.value_or(""));
            QuestApply(ch);
            return ok;
        });
        q.set_function("reset", [this, need](const std::string& id) { need(id); return Quests.Reset(id); });
        q.set_function("status", [this, need](const std::string& id) { need(id); return std::string(QuestStatusName(Quests.Status(id))); });
        q.set_function("active", [this, need](const std::string& id) { need(id); return Quests.Status(id) == QuestStatus::Active; });
        q.set_function("completed", [this, need](const std::string& id) { need(id); return Quests.Status(id) == QuestStatus::Completed; });
        q.set_function("progress", [this, need, needObjective](const std::string& id, const std::string& obj, sol::optional<int> n) {
            const QuestDef& d = need(id);
            needObjective(d, obj);
            std::vector<QuestChange> ch;
            Quests.Progress(d, obj, n.value_or(1), ch);
            QuestApply(ch);
            return Quests.Count(id, obj);
        });
        q.set_function("set_progress", [this, need, needObjective](const std::string& id, const std::string& obj, int n) {
            const QuestDef& d = need(id);
            needObjective(d, obj);
            std::vector<QuestChange> ch;
            Quests.Progress(d, obj, n, ch, true);
            QuestApply(ch);
            return Quests.Count(id, obj);
        });
        q.set_function("complete_objective", [this, need, needObjective](const std::string& id, const std::string& obj) {
            const QuestDef& d = need(id);
            needObjective(d, obj);
            std::vector<QuestChange> ch;
            const bool ok = Quests.CompleteObjective(d, obj, ch);
            QuestApply(ch);
            return ok;
        });
        // time_left(id [, objective]): seconds left on the quest's or the objective's timer, nil when none runs
        q.set_function("time_left", [this, need, needObjective](const std::string& id, sol::optional<std::string> obj) -> sol::object {
            const QuestDef& d = need(id);
            if (obj) needObjective(d, *obj);
            const float t = Quests.TimeLeft(d, obj.value_or(""));
            return t < 0.0f ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, t);
        });
        // branch(id, group): the objective of that group that was done (the way the player went), nil if none yet
        q.set_function("branch", [this, need](const std::string& id, const std::string& group) -> sol::object {
            const QuestDef& d = need(id);
            bool known = false;
            for (const auto& o : d.Objectives) known = known || o.Group == group;
            if (!known) throw std::runtime_error("quest " + id + ": no objective group '" + group + "'");
            const std::string b = Quests.Branch(d, group);
            return b.empty() ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, b);
        });
        q.set_function("objective", [this, need, needObjective](const std::string& id, const std::string& obj) {
            const QuestDef& d = need(id);
            needObjective(d, obj);
            sol::table objs = QuestTable(d)["objectives"];
            for (size_t i = 0; i < d.Objectives.size(); i++) if (d.Objectives[i].Id == obj) return objs.get<sol::table>(i + 1);
            return Lua->create_table();
        });
        q.set_function("get", [this](const std::string& id) -> sol::object {
            const QuestDef* d = QuestDefOf(id);
            return d ? sol::make_object(*Lua, QuestTable(*d)) : sol::make_object(*Lua, sol::lua_nil);
        });
        // list([status | "all"]): the quests with that status (default: every started one), in the order they started
        // ("all" adds the not-started ones after, in file order)
        q.set_function("list", [this](sol::optional<std::string> which) {
            const std::string w = which.value_or("started");
            QuestStatus st = QuestStatus::Active;
            const bool byStatus = w != "all" && w != "started";
            if (byStatus && !QuestStatusFromName(w, st)) throw std::runtime_error("quest.list: unknown status '" + w + "' (inactive, active, completed, failed, started, all)");
            std::vector<const QuestDef*> defs = AllQuestDefs();
            std::stable_sort(defs.begin(), defs.end(), [this](const QuestDef* a, const QuestDef* b) {
                const QuestState* sa = Quests.State(a->Id);
                const QuestState* sb = Quests.State(b->Id);
                const int oa = sa ? sa->Order : 1 << 30, ob = sb ? sb->Order : 1 << 30;
                return oa < ob;
            });
            sol::table t = Lua->create_table();
            int i = 1;
            for (const QuestDef* d : defs) {
                const QuestStatus s = Quests.Status(d->Id);
                if (byStatus ? s != st : (w == "started" && s == QuestStatus::Inactive)) continue;
                t[i++] = QuestTable(*d);
            }
            return t;
        });
        q.set_function("track", [this](sol::optional<std::string> id) {
            if (id && !id->empty() && Quests.Status(*id) != QuestStatus::Active) return false;
            Quests.Tracked = id.value_or("");
            return true;
        });
        // tracked(): the quest the HUD follows: the one chosen, else the active one started last; nil if none
        q.set_function("tracked", [this]() -> sol::object {
            std::string id = Quests.Tracked;
            if (id.empty() || Quests.Status(id) != QuestStatus::Active) {
                id.clear();
                int best = -1;
                for (const auto& [qid, s] : Quests.All())
                    if (s.Status == QuestStatus::Active && s.Order > best && QuestDefOf(qid)) { best = s.Order; id = qid; }
            }
            const QuestDef* d = id.empty() ? nullptr : QuestDefOf(id);
            return d ? sol::make_object(*Lua, QuestTable(*d)) : sol::make_object(*Lua, sol::lua_nil);
        });
        q.set_function("note", [this, need](const std::string& id, const std::string& text) { need(id); return Quests.AddNote(id, text); });
        q.set_function("revision", [this]() { return Quests.Revision(); });
        q.set_function("time", [this]() { return Quests.Time; });
        // define(table): a quest for this Play only (tests, generated quests), in the file's JSON form; replaces one of that id
        q.set_function("define", [this](sol::table t) {
            QuestDef d;
            std::string error;
            if (!QuestBook::QuestFromJson(ToJson(t), d, &error)) throw std::runtime_error("quest.define: " + error);
            if (d.Id.empty()) throw std::runtime_error("quest.define: the quest needs an id");
            for (const auto& o : d.Objectives) if (o.Id.empty()) throw std::runtime_error("quest.define: " + d.Id + ": an objective needs an id");
            InlineQuests[d.Id] = d;
            QuestCode.clear();
            QuestCodeFailed.clear();
            return d.Id;
        });
        q.set_function("ids", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (const QuestDef* d : AllQuestDefs()) t[i++] = d->Id;
            return t;
        });
        // markers{ all, givers }: where quests point now: the open (shown) objectives of the tracked quest (all = every
        // active one) with a marker, or a kill objective's living NPCs; givers = quests not started whose giver NPC is here
        q.set_function("markers", [this](sol::optional<sol::table> opts) {
            bool all = false, givers = true;
            if (opts) {
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key != "all" && key != "givers") throw std::runtime_error("quest.markers: unknown key '" + key + "'");
                }
                all = opts->get<sol::optional<bool>>("all").value_or(false);
                givers = opts->get<sol::optional<bool>>("givers").value_or(true);
            }
            std::vector<std::string> ids;
            if (all) { for (const auto& [qid, s] : Quests.All()) if (s.Status == QuestStatus::Active) ids.push_back(qid); }
            else {
                std::string id = Quests.Tracked;
                if (id.empty() || Quests.Status(id) != QuestStatus::Active) {
                    id.clear();
                    int best = -1;
                    for (const auto& [qid, s] : Quests.All())
                        if (s.Status == QuestStatus::Active && s.Order > best && QuestDefOf(qid)) { best = s.Order; id = qid; }
                }
                if (!id.empty()) ids.push_back(id);
            }
            auto& reg = ActiveScene->Registry();
            sol::table out = Lua->create_table();
            int n = 1;
            auto add = [&](const char* kind, const std::string& quest, const std::string& objective, const std::string& text,
                           const glm::vec3& pos, entt::entity e, const char* icon, const glm::vec3& color) {
                sol::table t = Lua->create_table_with("kind", kind, "quest", quest, "objective", objective, "text", text,
                                                      "position", pos, "icon", icon, "color", color);
                if (e != entt::null) t["entity"] = Wrap(e);
                out[n++] = t;
            };
            for (const std::string& id : ids) {
                const QuestDef* d = QuestDefOf(id);
                if (!d) continue;
                for (const auto& o : d->Objectives) {
                    const int count = Quests.Count(id, o.Id);
                    if (Quests.ObjectiveDone(id, o.Id) || (o.Hidden && count == 0)) continue;
                    if (Quests.ObjectiveMissed(id, o.Id) || Quests.ObjectiveClosed(*d, o.Id)) continue;
                    std::string text = o.Text;
                    for (auto [key, val] : { std::pair<std::string, int>{ "{count}", count }, { "{target}", o.Target } })
                        for (size_t p = text.find(key); p != std::string::npos; p = text.find(key, p)) text.replace(p, key.size(), std::to_string(val));
                    glm::vec3 pos;
                    entt::entity e = entt::null;
                    if (!o.Marker.empty()) {
                        if (MarkerTarget(o.Marker, pos, e)) add("objective", id, o.Id, text, pos, e, "diamond", glm::vec3(1.0f, 0.82f, 0.25f));
                    } else if (o.Kind == ObjectiveKind::Kill) {
                        for (auto [h, npc] : reg.view<NpcComponent>().each())
                            if (npc.Id == o.Npc && !npc.Dead)
                                add("objective", id, o.Id, text, glm::vec3(ActiveScene->GetWorldMatrix(h)[3]), h, "diamond", glm::vec3(1.0f, 0.35f, 0.25f));
                    }
                }
            }
            if (givers)
                for (const QuestDef* d : AllQuestDefs()) {
                    if (d->Giver.empty() || Quests.Status(d->Id) != QuestStatus::Inactive) continue;
                    for (auto [h, npc] : reg.view<NpcComponent>().each())
                        if (npc.Id == d->Giver && !npc.Dead)
                            add("giver", d->Id, "", d->Title, glm::vec3(ActiveScene->GetWorldMatrix(h)[3]), h, "exclaim", glm::vec3(1.0f, 0.82f, 0.25f));
                }
            return out;
        });

        // ---- markers: the scene's map markers (MapMarkerComponent), for the minimap / HUD to draw
        sol::table mk = lua.create_named_table("markers");
        mk.set_function("list", [this]() {
            sol::table out = Lua->create_table();
            int n = 1;
            auto& reg = ActiveScene->Registry();
            for (auto [h, m] : reg.view<MapMarkerComponent>().each()) {
                if (!m.Visible) continue;
                if (const auto* r = reg.try_get<MeshRendererComponent>(h); r && r->Hidden) continue;
                const glm::vec3 p = glm::vec3(ActiveScene->GetWorldMatrix(h)[3]);
                out[n++] = Lua->create_table_with("entity", Wrap(h), "position", p, "top", p + glm::vec3(0.0f, m.Height, 0.0f),
                    "icon", m.Icon, "color", m.Color, "label", Localization::Get().Expand(m.Label), "size", m.Size,
                    "world", m.World, "map", m.Map, "range", m.Range, "edge", m.Edge);
            }
            return out;
        });

        // project(pos [, margin]) -> { x, y, depth, on_screen, edge_x, edge_y, angle }: where a world point is on screen
        // through the game camera (x, y 0..1; on_screen = in front and inside, margin = 0..0.5 kept clear at the sides), and
        // the point on the screen's edge (inside the margin) in its direction, also when it is behind the camera; angle =
        // radians clockwise from up towards it. nil without a camera.
        mk.set_function("project", [this](const glm::vec3& world, sol::optional<float> marginOpt) -> sol::object {
            auto& reg = ActiveScene->Registry();
            entt::entity cam = entt::null;
            for (auto [e, c] : reg.view<CameraComponent>().each()) {
                if (cam == entt::null) cam = e;
                if (c.Primary) { cam = e; break; }
            }
            if (cam == entt::null) return sol::make_object(*Lua, sol::lua_nil);
            glm::vec3 p, scale;
            glm::quat q;
            Scene::Decompose(ActiveScene->GetWorldMatrix(cam), p, q, scale);
            const glm::vec3 local = glm::inverse(q) * (world - p);
            const float depth = -local.z;
            const float t = std::tan(glm::radians(reg.get<CameraComponent>(cam).FOV) * 0.5f);
            const float margin = std::clamp(marginOpt.value_or(0.04f), 0.0f, 0.45f);
            float x = 0.5f, y = 0.5f;
            bool on = false;
            if (depth > 1e-4f) {
                x = (local.x / depth) / (t * ViewAspect) * 0.5f + 0.5f;
                y = 0.5f - (local.y / depth) / t * 0.5f;
                on = x >= margin && x <= 1.0f - margin && y >= margin && y <= 1.0f - margin;
            }
            // the direction on screen: from the middle towards it (behind: the way to turn), aspect-correct
            glm::vec2 d(local.x / (t * ViewAspect), -local.y / t);
            if (depth <= 1e-4f) { if (glm::length(d) < 1e-5f) d = glm::vec2(0.0f, 1.0f); }
            else d /= depth;
            if (glm::length(d) < 1e-6f) d = glm::vec2(0.0f, -1.0f);
            const float half = 0.5f - margin;
            const float k = half / std::max(std::abs(d.x) * 0.5f, std::abs(d.y) * 0.5f);   // NDC half-extents 1 -> 0.5 of the view
            const float ex = on ? x : 0.5f + d.x * 0.5f * k, ey = on ? y : 0.5f + d.y * 0.5f * k;
            const float angle = std::atan2(d.x * ViewAspect, -d.y);
            return sol::make_object(*Lua, Lua->create_table_with("x", x, "y", y, "depth", depth, "on_screen", on,
                "edge_x", ex, "edge_y", ey, "angle", angle));
        });

        // ---- minimap: the level's map picture (Scene::Map; Scene Settings > Minimap)
        sol::table mp = lua.create_named_table("minimap");
        mp.set_function("info", [this]() -> sol::object {
            const auto& m = ActiveScene->Map;
            if (m.Size <= 0.0f || m.Image.empty()) return sol::make_object(*Lua, sol::lua_nil);
            const std::string image = m.Revision > 0 ? m.Image + "?" + std::to_string(m.Revision) : m.Image;
            return sol::make_object(*Lua, Lua->create_table_with("image", image, "file", m.Image,
                "center", glm::vec3(m.Center.x, 0.0f, m.Center.y), "size", m.Size, "fog", m.Fog, "reveal", m.Reveal));
        });
        // Fog of war on the map (Scene Settings > Minimap > Fog of war; minimap.set{ fog, reveal }): the explored part of
        // each map picture, kept with the campaign. reveal(pos [, radius = the map's reveal]) -> true if more was uncovered;
        // explored(pos) -> 0..1 (1 without a map); explored_share() -> 0..1 of the map; clear_explored() (this map's)
        mp.set_function("reveal", [this](const glm::vec3& p, sol::optional<float> radius) {
            return RevealMap(p, radius.value_or(ActiveScene->Map.Reveal));
        });
        mp.set_function("explored", [this](const glm::vec3& p) { return ExploredAt(p); });
        mp.set_function("explored_share", [this]() {
            const auto& m = ActiveScene->Map;
            auto it = Explored.find(m.Image);
            if (m.Size <= 0.0f || it == Explored.end() || it->second.Cells.empty()) return 0.0f;
            size_t seen = 0;
            for (uint8_t c : it->second.Cells) seen += c >= 128 ? 1 : 0;
            return (float)seen / (float)it->second.Cells.size();
        });
        mp.set_function("clear_explored", [this]() {
            auto it = Explored.find(ActiveScene->Map.Image);
            if (it == Explored.end()) return;
            it->second.Cells.assign((size_t)kExploredRes * kExploredRes, 0);
            PublishExplored(it->first, it->second);
        });
        // set{ image, center, size, fog, reveal } (or nil: no map) for this Play
        mp.set_function("set", [this](sol::optional<sol::table> t) {
            auto& m = ActiveScene->Map;
            if (!t) { m = Scene::MapSettings{ {}, {}, 0.0f, m.Revision + 1 }; return; }
            for (auto& [k, v] : *t) {
                const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                if (key != "image" && key != "center" && key != "size" && key != "fog" && key != "reveal")
                    throw std::runtime_error("minimap.set: unknown key '" + key + "'");
            }
            m.Image = t->get<sol::optional<std::string>>("image").value_or(m.Image);
            if (auto c = t->get<sol::optional<glm::vec3>>("center")) m.Center = glm::vec2(c->x, c->z);
            m.Size = std::max(t->get<sol::optional<float>>("size").value_or(m.Size), 0.0f);
            m.Fog = t->get<sol::optional<bool>>("fog").value_or(m.Fog);
            m.Reveal = std::clamp(t->get<sol::optional<float>>("reveal").value_or(m.Reveal), 1.0f, 10000.0f);
            m.Revision++;
        });
        // to_map(pos) -> u, v: where a world point is on the picture (0..1; u east, v south); nil without a map
        mp.set_function("to_map", [this](const glm::vec3& p) -> std::tuple<sol::object, sol::object> {
            const auto& m = ActiveScene->Map;
            if (m.Size <= 0.0f) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, sol::lua_nil) };
            return { sol::make_object(*Lua, (p.x - m.Center.x) / m.Size + 0.5f), sol::make_object(*Lua, (p.z - m.Center.y) / m.Size + 0.5f) };
        });
        // bake{ path ("Maps/<scene>.png"), center (vec3; default the level's middle), size (m), resolution (px) }:
        // draws the level from straight above into the picture and makes it the level's map -> true, or false + why
        mp.set_function("bake", [this](sol::optional<sol::table> t) -> std::tuple<bool, std::string> {
            if (!Baker) return { false, "this app can't bake maps" };
            std::string path = "Maps/map.png";
            glm::vec2 center(0.0f);
            float size = 0.0f;
            int px = 1024;
            bool hasCenter = false;
            if (t) {
                for (auto& [k, v] : *t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key != "path" && key != "center" && key != "size" && key != "resolution") throw std::runtime_error("minimap.bake: unknown key '" + key + "'");
                }
                path = t->get<sol::optional<std::string>>("path").value_or(path);
                if (auto c = t->get<sol::optional<glm::vec3>>("center")) { center = glm::vec2(c->x, c->z); hasCenter = true; }
                size = t->get<sol::optional<float>>("size").value_or(0.0f);
                px = std::clamp(t->get<sol::optional<int>>("resolution").value_or(px), 64, 4096);
            }
            if (size <= 0.0f || !hasCenter) {          // the level's extent: every mesh and terrain, a little margin
                glm::vec3 lo, hi;
                if (!ActiveScene->LevelBounds(lo, hi)) return { false, "the level has nothing to draw" };
                if (!hasCenter) center = glm::vec2((lo.x + hi.x) * 0.5f, (lo.z + hi.z) * 0.5f);
                if (size <= 0.0f) size = std::max(hi.x - lo.x, hi.z - lo.z) * 1.05f + 2.0f;
            }
            const std::string err = Baker(AssetDir + path, center, size, px);
            if (!err.empty()) return { false, err };
            auto& m = ActiveScene->Map;
            m.Image = path; m.Center = center; m.Size = size; m.Revision++;
            return { true, "" };
        });
    }

    void ScriptEngine::Impl::BindDatabase() {
        sol::state& lua = *Lua;
        RefreshDatabase();

        // ---- db: the design data (read-only; Assets/Data/database.json, edited in the editor's Database window)
        sol::table db = lua.create_named_table("db");
        db.set_function("item", [this](const std::string& id) { return Record("items", id); });
        db.set_function("npc", [this](const std::string& id) { return Record("npcs", id); });
        db.set_function("stat", [this](const std::string& id) { return Record("stats", id); });
        auto all = [this](const char* table) {
            auto it = DbJson.find(table);
            return it != DbJson.end() ? FromJson(*it) : sol::make_object(*Lua, Lua->create_table());
        };
        db.set_function("items", [all]() { return all("items"); });
        db.set_function("npcs", [all]() { return all("npcs"); });
        db.set_function("stats", [all]() { return all("stats"); });
        db.set_function("death_stat", [this]() { return DB().DeathStat; });

        auto trigger = [](const std::string& s) {
            if (s == "use") return EffectTrigger::Use;
            if (s == "equip") return EffectTrigger::Equip;
            if (s == "hit") return EffectTrigger::Hit;
            throw std::runtime_error("trigger must be \"use\", \"equip\" or \"hit\"");
        };

        // ---- e.npc: an NPC's live state
        lua.new_usertype<NpcRef>("Npc", sol::no_constructor,
            "id", sol::readonly_property([](const NpcRef& r) { return r.E.Get<NpcComponent>().Id; }),
            "name", sol::readonly_property([this](const NpcRef& r) {
                const NpcDef* d = DB().Npc(r.E.Get<NpcComponent>().Id);
                return d ? d->Name : r.E.Get<NpcComponent>().Id;
            }),
            "data", sol::readonly_property([this](const NpcRef& r) { return Record("npcs", r.E.Get<NpcComponent>().Id); }),
            "dead", sol::readonly_property([this](const NpcRef& r) { return Npc(r.E).Dead; }),
            "alive", sol::readonly_property([this](const NpcRef& r) { return !Npc(r.E).Dead; }),
            "stat", [this](const NpcRef& r, const std::string& s) { return Characters::Value(Npc(r.E), DB(), s); },
            "base", [this](const NpcRef& r, const std::string& s) { return Characters::Base(Npc(r.E), DB(), s); },
            "set", [this](const NpcRef& r, const std::string& s, float v) {
                auto& n = Npc(r.E);
                if (n.Dead) return false;
                const bool died = Characters::SetBase(n, DB(), s, v);
                if (died) Kill(r.E.Handle);
                return died;
            },
            "add", [this](const NpcRef& r, const std::string& s, float d) {
                auto& n = Npc(r.E);
                if (n.Dead) return false;
                const bool died = Characters::AddBase(n, DB(), s, d);
                if (died) Kill(r.E.Handle);
                return died;
            },
            // damage: off the death stat (health); returns true if this killed it
            "damage", [this](const NpcRef& r, float amount) {
                auto& n = Npc(r.E);
                if (n.Dead || amount <= 0.0f) return false;
                const bool died = Characters::AddBase(n, DB(), DB().DeathStat, -amount);
                if (died) Kill(r.E.Handle);
                return died;
            },
            "heal", [this](const NpcRef& r, float amount) {
                auto& n = Npc(r.E);
                if (!n.Dead && amount > 0.0f) Characters::AddBase(n, DB(), DB().DeathStat, amount);
            },
            "kill", [this](const NpcRef& r) { Npc(r.E); Kill(r.E.Handle); },
            "inventory", [this](const NpcRef& r) {
                sol::table t = Lua->create_table();
                for (const auto& it : Npc(r.E).Inventory) {
                    const ItemDef* d = DB().Item(it.Item);
                    t.add(Lua->create_table_with("item", it.Item, "count", it.Count, "equipped", it.Equipped,
                                                 "drop", it.Drop, "name", d ? d->Name : it.Item));
                }
                return t;
            },
            "count", [this](const NpcRef& r, const std::string& item) { return Characters::Count(Npc(r.E), item); },
            "give", [this](const NpcRef& r, const std::string& item, sol::optional<int> n) {
                if (!DB().Item(item)) throw std::runtime_error("no item \"" + item + "\" in the database");
                return Characters::Give(Npc(r.E), DB(), item, n.value_or(1));
            },
            "take", [this](const NpcRef& r, const std::string& item, sol::optional<int> n) {
                return Characters::Take(Npc(r.E), item, n.value_or(1));
            },
            "equip", [this](const NpcRef& r, const std::string& item) -> std::tuple<bool, sol::object> {
                Characters::Outcome o;
                std::string err;
                if (!Characters::Equip(Npc(r.E), DB(), item, true, o, &err)) return { false, sol::make_object(*Lua, err) };
                Outcome(r.E.Handle, item, o);
                return { true, sol::make_object(*Lua, sol::lua_nil) };
            },
            "unequip", [this](const NpcRef& r, const std::string& item) -> std::tuple<bool, sol::object> {
                Characters::Outcome o;
                std::string err;
                if (!Characters::Equip(Npc(r.E), DB(), item, false, o, &err)) return { false, sol::make_object(*Lua, err) };
                return { true, sol::make_object(*Lua, sol::lua_nil) };
            },
            // the item equipped in a slot, or nil
            "equipped", [this](const NpcRef& r, const std::string& slot) -> sol::object {
                for (const auto& it : Npc(r.E).Inventory) {
                    const ItemDef* d = it.Equipped ? DB().Item(it.Item) : nullptr;
                    if (d && d->Slot == slot) return sol::make_object(*Lua, it.Item);
                }
                return sol::make_object(*Lua, sol::lua_nil);
            },
            "use", [this](const NpcRef& r, const std::string& item) -> std::tuple<bool, sol::object> {
                Characters::Outcome o;
                std::string err;
                if (!Characters::Use(Npc(r.E), DB(), item, o, &err)) return { false, sol::make_object(*Lua, err) };
                Outcome(r.E.Handle, item, o);
                return { true, sol::make_object(*Lua, sol::lua_nil) };
            },
            // an item's effects of one trigger on this NPC, without it carrying the item (a weapon's "hit")
            "apply", [this, trigger](const NpcRef& r, const std::string& item, sol::optional<std::string> when) {
                if (!DB().Item(item)) throw std::runtime_error("no item \"" + item + "\" in the database");
                const auto o = Characters::Apply(Npc(r.E), DB(), item, trigger(when.value_or("hit")));
                Outcome(r.E.Handle, item, o);
                return o.Died;
            },
            // a running effect: +amount to a stat for `seconds` (nil or 0: for good), or per second with over_time
            "add_effect", [this](const NpcRef& r, const std::string& stat, float amount, sol::optional<float> seconds, sol::optional<bool> overTime) {
                auto& n = Npc(r.E);
                if (n.Dead) return;
                const float s = seconds.value_or(0.0f);
                n.Effects.push_back({ stat, "script", amount, s > 0.0f ? s : -1.0f, overTime.value_or(false) });
            },
            "effects", [this](const NpcRef& r) {
                sol::table t = Lua->create_table();
                for (const auto& e : Npc(r.E).Effects)
                    t.add(Lua->create_table_with("stat", e.Stat, "amount", e.Amount, "source", e.Source,
                                                 "remaining", e.Remaining, "over_time", e.OverTime));
                return t;
            },
            // take n of an item out of its inventory and put it on the ground next to it; the pickup entity
            "drop", [this](const NpcRef& r, const std::string& item, sol::optional<int> count) -> sol::object {
                const int n = count.value_or(1);
                if (!Characters::Take(Npc(r.E), item, n)) return sol::make_object(*Lua, sol::lua_nil);
                const glm::vec3 pos = glm::vec3(ActiveScene->GetWorldMatrix(r.E.Handle)[3]);
                std::uniform_real_distribution<float> U(0.0f, 6.2831853f);
                const float a = U(Rng);
                return MakeEntity(Characters::MakePickup(*ActiveScene, DB(), item, n, pos + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * 0.7f,
                                                         Resources, Prefabs));
            });

        sol::usertype<ScriptEntity> entity = lua["Entity"];
        entity["npc"] = sol::readonly_property([](const ScriptEntity& e) -> sol::optional<NpcRef> {
            if (e.Has<NpcComponent>()) return NpcRef{ e };
            return sol::nullopt;
        });
        // make this entity an NPC of the database (state from its definition; its looks are not changed)
        entity["add_npc"] = [this](const ScriptEntity& e, const std::string& id) {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            if (!DB().Npc(id)) throw std::runtime_error("no NPC \"" + id + "\" in the database");
            e.Owner->Registry().emplace_or_replace<NpcComponent>(e.Handle, NpcComponent{ id });
            Npc(e);
            return NpcRef{ e };
        };
        entity["pickup"] = sol::readonly_property([this](const ScriptEntity& e) -> sol::object {
            if (!e.Has<PickupComponent>()) return sol::make_object(*Lua, sol::lua_nil);
            const auto& p = e.Get<PickupComponent>();
            const ItemDef* d = DB().Item(p.Item);
            return sol::make_object(*Lua, Lua->create_table_with("item", p.Item, "count", p.Count, "name", d ? d->Name : p.Item));
        });

        sol::table scene = lua["scene"];
        // a new NPC of the database at a position (its model, graph, script and body from the database)
        scene.set_function("spawn_npc", [this](const std::string& id, sol::optional<glm::vec3> pos, sol::optional<float> yaw) {
            if (!DB().Npc(id)) throw std::runtime_error("no NPC \"" + id + "\" in the database");
            const entt::entity e = Characters::MakeNpc(*ActiveScene, DB(), id, Resources, Prefabs);
            auto& t = ActiveScene->Registry().get<TransformComponent>(e);
            if (pos) t.Position = *pos;
            if (yaw) t.Rotation.y = *yaw;
            Characters::Prepare(ActiveScene->Registry().get<NpcComponent>(e), DB(), Rng);
            return Wrap(e);
        });
        scene.set_function("spawn_pickup", [this](const std::string& item, sol::optional<int> count, sol::optional<glm::vec3> pos) {
            if (!DB().Item(item)) throw std::runtime_error("no item \"" + item + "\" in the database");
            return Wrap(Characters::MakePickup(*ActiveScene, DB(), item, count.value_or(1), pos.value_or(glm::vec3(0.0f)), Resources, Prefabs));
        });
        // the pickups (items lying in the world), nearest first; within `radius` of `pos` if given
        scene.set_function("pickups", [this](sol::optional<glm::vec3> pos, sol::optional<float> radius) {
            std::vector<std::pair<float, entt::entity>> found;
            for (auto [e, p] : ActiveScene->Registry().view<PickupComponent>().each()) {
                float d = 0.0f;
                if (pos) {
                    d = glm::length(glm::vec3(ActiveScene->GetWorldMatrix(e)[3]) - *pos);
                    if (radius && d > *radius) continue;
                }
                found.push_back({ d, e });
            }
            std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            sol::table t = Lua->create_table();
            for (const auto& f : found) t.add(Wrap(f.second));
            return t;
        });
        // every NPC (optionally only those with this database id), alive ones only unless `dead` is true
        scene.set_function("npcs", [this](sol::optional<std::string> id, sol::optional<bool> dead) {
            sol::table t = Lua->create_table();
            for (auto [e, n] : ActiveScene->Registry().view<NpcComponent>().each()) {
                if (id && !id->empty() && n.Id != *id) continue;
                if (n.Dead && !dead.value_or(false)) continue;
                t.add(Wrap(e));
            }
            return t;
        });
    }

    // Every queued event goes to every script with on_event(self, name, data). Events emitted meanwhile
    // are delivered in the same call, a few rounds deep at most.
} // namespace Engine
