#include "Runtime/Quests.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <set>

namespace Engine {

    using json = nlohmann::json;

    namespace {
        const char* kKinds[] = { "count", "event", "kill", "check" };
        const char* kStatuses[] = { "inactive", "active", "completed", "failed" };
    }

    const char* ObjectiveKindName(ObjectiveKind k) { return kKinds[(int)k]; }
    bool ObjectiveKindFromName(const std::string& name, ObjectiveKind& out) {
        for (int i = 0; i < 4; i++) if (name == kKinds[i]) { out = (ObjectiveKind)i; return true; }
        return false;
    }
    const char* QuestStatusName(QuestStatus s) { return kStatuses[(int)s]; }
    bool QuestStatusFromName(const std::string& name, QuestStatus& out) {
        for (int i = 0; i < 4; i++) if (name == kStatuses[i]) { out = (QuestStatus)i; return true; }
        return false;
    }

    const QuestObjective* QuestDef::Objective(const std::string& id) const {
        for (const auto& o : Objectives) if (o.Id == id) return &o;
        return nullptr;
    }

    bool QuestDef::HasTimers() const {
        if (TimeLimit > 0.0f) return true;
        for (const auto& o : Objectives) if (o.TimeLimit > 0.0f) return true;
        return false;
    }

    const QuestDef* QuestBook::Quest(const std::string& id) const {
        for (const auto& q : Quests) if (q.Id == id) return &q;
        return nullptr;
    }

    // ---------------------------------------------------------------- JSON
    template<typename J> J QuestJson(const QuestDef& q) {
        J j;
        j["id"] = q.Id;
        j["title"] = q.Title;
        if (!q.Description.empty()) j["description"] = q.Description;
        if (q.Category != "side") j["category"] = q.Category;
        if (!q.Giver.empty()) j["giver"] = q.Giver;
        if (!q.Rewards.empty()) j["rewards"] = q.Rewards;
        if (!q.AutoComplete) j["autoComplete"] = false;
        if (!q.OnStart.empty()) j["onStart"] = q.OnStart;
        if (!q.OnComplete.empty()) j["onComplete"] = q.OnComplete;
        if (!q.OnFail.empty()) j["onFail"] = q.OnFail;
        if (!q.Next.empty()) j["next"] = q.Next;
        if (q.TimeLimit > 0.0f) j["timeLimit"] = q.TimeLimit;
        if (q.TimeoutCompletes) j["timeout"] = "complete";
        J objs = J::array();
        for (const auto& o : q.Objectives) {
            J jo;
            jo["id"] = o.Id;
            jo["text"] = o.Text;
            jo["kind"] = ObjectiveKindName(o.Kind);
            if (o.Kind != ObjectiveKind::Check && o.Target != 1) jo["target"] = o.Target;
            if (o.Kind == ObjectiveKind::Event) jo["event"] = o.Event;
            if (o.Kind == ObjectiveKind::Kill) jo["npc"] = o.Npc;
            if (o.Kind == ObjectiveKind::Check) jo["check"] = o.Check;
            if (!o.Marker.empty()) jo["marker"] = o.Marker;
            if (o.Optional) jo["optional"] = true;
            if (o.Hidden) jo["hidden"] = true;
            if (o.TimeLimit > 0.0f) jo["timeLimit"] = o.TimeLimit;
            if (!o.Group.empty()) jo["group"] = o.Group;
            if (!o.Next.empty()) jo["next"] = o.Next;
            objs.push_back(std::move(jo));
        }
        j["objectives"] = std::move(objs);
        return j;
    }

    json QuestBook::QuestToJson(const QuestDef& q) { return QuestJson<json>(q); }

    std::string QuestBook::Dump() const {
        nlohmann::ordered_json qs = nlohmann::ordered_json::array();
        for (const auto& q : Quests) qs.push_back(QuestJson<nlohmann::ordered_json>(q));
        nlohmann::ordered_json j;
        j["version"] = 1;
        j["quests"] = std::move(qs);
        return j.dump(2) + "\n";
    }

    bool QuestBook::QuestFromJson(const json& j, QuestDef& q, std::string* error) {
        auto fail = [&](const std::string& why) { if (error) *error = why; return false; };
        if (!j.is_object()) return fail("a quest must be an object");
        q = QuestDef();
        q.Id = j.value("id", std::string());
        q.Title = j.value("title", std::string());
        q.Description = j.value("description", std::string());
        q.Category = j.value("category", std::string("side"));
        q.Giver = j.value("giver", std::string());
        q.Rewards = j.value("rewards", std::string());
        q.AutoComplete = j.value("autoComplete", true);
        q.OnStart = j.value("onStart", std::string());
        q.OnComplete = j.value("onComplete", std::string());
        q.OnFail = j.value("onFail", std::string());
        auto readIds = [](const json& jj, std::vector<std::string>& out) {
            if (auto n = jj.find("next"); n != jj.end()) {
                if (n->is_string()) out.push_back(n->get<std::string>());
                else if (n->is_array()) for (const auto& s : *n) if (s.is_string()) out.push_back(s.get<std::string>());
            }
        };
        readIds(j, q.Next);
        q.TimeLimit = std::max(0.0f, j.value("timeLimit", 0.0f));
        const std::string timeout = j.value("timeout", std::string("fail"));
        if (timeout != "fail" && timeout != "complete") return fail("quest " + q.Id + ": timeout must be \"fail\" or \"complete\", not '" + timeout + "'");
        q.TimeoutCompletes = timeout == "complete";
        if (auto os = j.find("objectives"); os != j.end() && os->is_array())
            for (const auto& jo : *os) {
                if (!jo.is_object()) return fail("quest " + q.Id + ": an objective must be an object");
                QuestObjective o;
                o.Id = jo.value("id", std::string());
                o.Text = jo.value("text", std::string());
                const std::string kind = jo.value("kind", std::string("count"));
                if (!ObjectiveKindFromName(kind, o.Kind)) return fail("quest " + q.Id + ": unknown objective kind '" + kind + "'");
                o.Target = std::max(1, jo.value("target", 1));
                o.Event = jo.value("event", std::string());
                o.Npc = jo.value("npc", std::string());
                o.Check = jo.value("check", std::string());
                o.Marker = jo.value("marker", std::string());
                o.Optional = jo.value("optional", false);
                o.Hidden = jo.value("hidden", false);
                o.TimeLimit = std::max(0.0f, jo.value("timeLimit", 0.0f));
                o.Group = jo.value("group", std::string());
                readIds(jo, o.Next);
                if (o.Kind == ObjectiveKind::Check) o.Target = 1;
                q.Objectives.push_back(std::move(o));
            }
        return true;
    }

    json QuestBook::ToJson() const {
        json qs = json::array();
        for (const auto& q : Quests) qs.push_back(QuestToJson(q));
        return { { "version", 1 }, { "quests", qs } };
    }

    bool QuestBook::FromJson(const json& j, QuestBook& out, std::string* error) {
        out = QuestBook();
        if (!j.is_object()) { if (error) *error = "not a JSON object"; return false; }
        if (auto qs = j.find("quests"); qs != j.end() && qs->is_array())
            for (const auto& jq : *qs) {
                QuestDef q;
                if (!QuestFromJson(jq, q, error)) return false;
                out.Quests.push_back(std::move(q));
            }
        return true;
    }

    std::shared_ptr<QuestBook> QuestBook::Load(const std::string& file, std::string* error) {
        std::ifstream in(file, std::ios::binary);
        if (!in) { if (error) *error = "can't read " + file; return nullptr; }
        auto book = std::make_shared<QuestBook>();
        try {
            if (!FromJson(json::parse(in), *book, error)) return nullptr;
        }
        catch (const std::exception& ex) { if (error) *error = ex.what(); return nullptr; }
        return book;
    }

    std::vector<std::string> QuestBook::Issues(const std::vector<std::string>* npcIds) const {
        std::vector<std::string> out;
        std::set<std::string> ids;
        auto knownNpc = [&](const std::string& id) {
            return !npcIds || std::find(npcIds->begin(), npcIds->end(), id) != npcIds->end();
        };
        for (const auto& q : Quests) {
            const std::string name = q.Id.empty() ? "(a quest without an id)" : q.Id;
            if (q.Id.empty()) out.push_back("A quest has no id");
            else if (!ids.insert(q.Id).second) out.push_back(name + ": the id is used twice");
            if (q.Title.empty()) out.push_back(name + ": no title");
            if (q.Objectives.empty()) out.push_back(name + ": no objectives");
            if (!q.Giver.empty() && !knownNpc(q.Giver)) out.push_back(name + ": giver '" + q.Giver + "' is not an NPC in the database");
            std::set<std::string> objIds;
            bool required = false;
            for (const auto& o : q.Objectives) {
                const std::string on = name + ": objective " + (o.Id.empty() ? "(no id)" : o.Id);
                if (o.Id.empty()) out.push_back(name + ": an objective has no id");
                else if (!objIds.insert(o.Id).second) out.push_back(on + ": the id is used twice");
                if (o.Text.empty()) out.push_back(on + ": no text");
                if (o.Kind == ObjectiveKind::Event && o.Event.empty()) out.push_back(on + ": no event named");
                if (o.Kind == ObjectiveKind::Kill && o.Npc.empty()) out.push_back(on + ": no NPC named");
                if (o.Kind == ObjectiveKind::Kill && !o.Npc.empty() && !knownNpc(o.Npc)) out.push_back(on + ": '" + o.Npc + "' is not an NPC in the database");
                if (o.Kind == ObjectiveKind::Check && o.Check.empty()) out.push_back(on + ": no condition");
                for (const auto& n : o.Next)
                    if (!Quest(n)) out.push_back(on + ": next quest '" + n + "' doesn't exist");
                required = required || !o.Optional;
            }
            // groups: alternatives need company, and all of one kind (required or optional)
            std::map<std::string, std::pair<int, int>> groups;      // name -> members, optional members
            for (const auto& o : q.Objectives)
                if (!o.Group.empty()) { groups[o.Group].first++; if (o.Optional) groups[o.Group].second++; }
            for (const auto& [g, n] : groups) {
                if (n.first < 2) out.push_back(name + ": group '" + g + "' has only one objective (alternatives need two or more)");
                else if (n.second > 0 && n.second < n.first) out.push_back(name + ": group '" + g + "' mixes optional and required objectives (it counts as required)");
            }
            if (q.TimeoutCompletes && q.TimeLimit <= 0.0f) out.push_back(name + ": completes when time runs out, but has no time limit");
            if (!q.Objectives.empty() && !required && q.AutoComplete) out.push_back(name + ": every objective is optional, so it completes at once");
            for (const auto& n : q.Next)
                if (!Quest(n)) out.push_back(name + ": next quest '" + n + "' doesn't exist");
        }
        // chains that come back to where they started
        for (const auto& q : Quests) {
            std::set<std::string> seen;
            std::function<bool(const std::string&)> loops = [&](const std::string& id) {
                const QuestDef* d = Quest(id);
                if (!d) return false;
                std::vector<std::string> next = d->Next;
                for (const auto& o : d->Objectives) next.insert(next.end(), o.Next.begin(), o.Next.end());
                for (const auto& n : next) {
                    if (n == q.Id) return true;
                    if (seen.insert(n).second && loops(n)) return true;
                }
                return false;
            };
            if (loops(q.Id)) out.push_back(q.Id + ": its next quests lead back to it");
        }
        return out;
    }

    // ---------------------------------------------------------------- progress
    const QuestState* QuestLog::State(const std::string& id) const {
        auto it = m_States.find(id);
        return it == m_States.end() ? nullptr : &it->second;
    }

    QuestStatus QuestLog::Status(const std::string& id) const {
        const QuestState* s = State(id);
        return s ? s->Status : QuestStatus::Inactive;
    }

    int QuestLog::Count(const std::string& quest, const std::string& objective) const {
        const QuestState* s = State(quest);
        if (!s) return 0;
        auto it = s->Progress.find(objective);
        return it == s->Progress.end() ? 0 : it->second;
    }

    bool QuestLog::ObjectiveDone(const std::string& quest, const std::string& objective) const {
        const QuestState* s = State(quest);
        if (!s) return false;
        auto it = s->Done.find(objective);
        return it != s->Done.end() && it->second;
    }

    bool QuestLog::ObjectiveMissed(const std::string& quest, const std::string& objective) const {
        const QuestState* s = State(quest);
        if (!s) return false;
        auto it = s->Missed.find(objective);
        return it != s->Missed.end() && it->second;
    }

    std::string QuestLog::Branch(const QuestDef& def, const std::string& group) const {
        if (group.empty()) return {};
        for (const auto& o : def.Objectives)
            if (o.Group == group && ObjectiveDone(def.Id, o.Id)) return o.Id;
        return {};
    }

    bool QuestLog::ObjectiveClosed(const QuestDef& def, const std::string& objective) const {
        const QuestObjective* o = def.Objective(objective);
        if (!o || o->Group.empty() || ObjectiveDone(def.Id, objective)) return false;
        return !Branch(def, o->Group).empty();
    }

    float QuestLog::TimeLeft(const QuestDef& def, const std::string& objective) const {
        const QuestState* s = State(def.Id);
        if (!s || s->Status != QuestStatus::Active) return -1.0f;
        float limit = def.TimeLimit;
        if (!objective.empty()) {
            const QuestObjective* o = def.Objective(objective);
            if (!o || ObjectiveDone(def.Id, objective) || ObjectiveMissed(def.Id, objective) || ObjectiveClosed(def, objective)) return -1.0f;
            limit = o->TimeLimit;
        }
        if (limit <= 0.0f) return -1.0f;
        return std::max(0.0f, s->Started + limit - Time);
    }

    bool QuestLog::RequiredDone(const QuestDef& def) const {
        std::set<std::string> groupsDone, groupsRequired;
        for (const auto& o : def.Objectives) {
            if (o.Group.empty()) {
                if (!o.Optional && !ObjectiveDone(def.Id, o.Id)) return false;
                continue;
            }
            if (!o.Optional) groupsRequired.insert(o.Group);
            if (ObjectiveDone(def.Id, o.Id)) groupsDone.insert(o.Group);
        }
        for (const auto& g : groupsRequired) if (!groupsDone.count(g)) return false;
        return true;
    }

    bool QuestLog::Expire(const QuestDef& def, std::vector<QuestChange>& out) {
        auto it = m_States.find(def.Id);
        if (it == m_States.end() || it->second.Status != QuestStatus::Active) return false;
        bool changed = false;
        QuestState& s = it->second;
        for (const auto& o : def.Objectives) {
            if (o.TimeLimit <= 0.0f || Time < s.Started + o.TimeLimit) continue;
            if (s.Done[o.Id] || s.Missed[o.Id] || ObjectiveClosed(def, o.Id)) continue;
            s.Missed[o.Id] = true;
            m_Revision++;
            changed = true;
            out.push_back({ QuestChange::What::ObjectiveMissed, def.Id, o.Id, Count(def.Id, o.Id), o.Target });
        }
        if (changed) {
            // a required objective (or every member of a required group) that can no longer be done fails the quest
            std::map<std::string, bool> groupOpen;       // required group -> a member is done or still possible
            for (const auto& o : def.Objectives) {
                const bool possible = s.Done[o.Id] || !s.Missed[o.Id];
                if (o.Group.empty()) {
                    if (!o.Optional && !possible) return Fail(def, out, "objective"), true;
                    continue;
                }
                bool& open = groupOpen[o.Group];
                open = open || possible;
            }
            for (const auto& o : def.Objectives)
                if (!o.Group.empty() && !o.Optional && !groupOpen[o.Group]) return Fail(def, out, "objective"), true;
        }
        if (def.TimeLimit > 0.0f && Time >= s.Started + def.TimeLimit) {
            if (def.TimeoutCompletes) Complete(def, out);
            else Fail(def, out, "time");
            return true;
        }
        return changed;
    }

    bool QuestLog::Start(const QuestDef& def, std::vector<QuestChange>& out) {
        QuestState& s = m_States[def.Id];
        if (s.Status == QuestStatus::Active || s.Status == QuestStatus::Completed) return false;
        const auto notes = std::move(s.Notes);
        s = QuestState();
        s.Notes = notes;
        s.Status = QuestStatus::Active;
        s.Started = Time;
        s.Order = ++m_NextOrder;
        m_Revision++;
        out.push_back({ QuestChange::What::Started, def.Id });
        MaybeComplete(def, out);     // nothing required: done at once
        return true;
    }

    bool QuestLog::Progress(const QuestDef& def, const std::string& objective, int n, std::vector<QuestChange>& out, bool set) {
        auto it = m_States.find(def.Id);
        if (it == m_States.end() || it->second.Status != QuestStatus::Active) return false;
        const QuestObjective* o = def.Objective(objective);
        if (!o) return false;
        QuestState& s = it->second;
        if (s.Done[o->Id] && !set) return false;          // finished objectives stay where they ended
        if (s.Missed[o->Id] || ObjectiveClosed(def, o->Id)) return false;   // out of time, or another branch was taken
        int& c = s.Progress[o->Id];
        const int before = c;
        c = std::clamp(set ? n : c + n, 0, o->Target);
        if (c == before) return false;
        m_Revision++;
        out.push_back({ QuestChange::What::Updated, def.Id, o->Id, c, o->Target });
        if (c >= o->Target && !s.Done[o->Id]) {
            s.Done[o->Id] = true;
            out.push_back({ QuestChange::What::ObjectiveDone, def.Id, o->Id, c, o->Target });
            MaybeComplete(def, out);
        }
        else if (c < o->Target) s.Done[o->Id] = false;
        return true;
    }

    bool QuestLog::CompleteObjective(const QuestDef& def, const std::string& objective, std::vector<QuestChange>& out) {
        auto it = m_States.find(def.Id);
        if (it == m_States.end() || it->second.Status != QuestStatus::Active) return false;
        const QuestObjective* o = def.Objective(objective);
        if (!o || it->second.Done[o->Id] || it->second.Missed[o->Id] || ObjectiveClosed(def, o->Id)) return false;
        it->second.Progress[o->Id] = o->Target;
        it->second.Done[o->Id] = true;
        m_Revision++;
        out.push_back({ QuestChange::What::Updated, def.Id, o->Id, o->Target, o->Target });
        out.push_back({ QuestChange::What::ObjectiveDone, def.Id, o->Id, o->Target, o->Target });
        MaybeComplete(def, out);
        return true;
    }

    void QuestLog::MaybeComplete(const QuestDef& def, std::vector<QuestChange>& out) {
        if (def.AutoComplete && RequiredDone(def)) Complete(def, out);
    }

    bool QuestLog::Complete(const QuestDef& def, std::vector<QuestChange>& out) {
        auto it = m_States.find(def.Id);
        if (it == m_States.end() || it->second.Status != QuestStatus::Active) return false;
        it->second.Status = QuestStatus::Completed;
        it->second.Finished = Time;
        if (Tracked == def.Id) Tracked.clear();
        m_Revision++;
        out.push_back({ QuestChange::What::Completed, def.Id });
        return true;
    }

    bool QuestLog::Fail(const QuestDef& def, std::vector<QuestChange>& out, const std::string& reason) {
        auto it = m_States.find(def.Id);
        if (it == m_States.end() || it->second.Status != QuestStatus::Active) return false;
        it->second.Status = QuestStatus::Failed;
        it->second.Finished = Time;
        it->second.Reason = reason;
        if (Tracked == def.Id) Tracked.clear();
        m_Revision++;
        QuestChange c{ QuestChange::What::Failed, def.Id };
        c.Reason = reason;
        out.push_back(c);
        return true;
    }

    bool QuestLog::Reset(const std::string& id) {
        if (!m_States.erase(id)) return false;
        if (Tracked == id) Tracked.clear();
        m_Revision++;
        return true;
    }

    bool QuestLog::AddNote(const std::string& id, const std::string& text) {
        auto it = m_States.find(id);
        if (it == m_States.end() || it->second.Status == QuestStatus::Inactive) return false;
        it->second.Notes.push_back({ Time, text });
        m_Revision++;
        return true;
    }

    json QuestLog::ToJson() const {
        json qs = json::object();
        for (const auto& [id, s] : m_States) {
            json js = { { "status", QuestStatusName(s.Status) }, { "started", s.Started }, { "order", s.Order } };
            if (s.Finished >= 0.0f) js["finished"] = s.Finished;
            if (!s.Progress.empty()) js["progress"] = s.Progress;
            json done = json::array();
            for (const auto& [o, d] : s.Done) if (d) done.push_back(o);
            if (!done.empty()) js["done"] = done;
            json missed = json::array();
            for (const auto& [o, m] : s.Missed) if (m) missed.push_back(o);
            if (!missed.empty()) js["missed"] = missed;
            if (!s.Reason.empty()) js["reason"] = s.Reason;
            if (!s.Notes.empty()) {
                json notes = json::array();
                for (const auto& n : s.Notes) notes.push_back({ { "time", n.Time }, { "text", n.Text } });
                js["notes"] = notes;
            }
            qs[id] = std::move(js);
        }
        json j = { { "time", Time }, { "quests", qs } };
        if (!Tracked.empty()) j["tracked"] = Tracked;
        return j;
    }

    void QuestLog::FromJson(const json& j) {
        Clear();
        if (!j.is_object()) return;
        Time = j.value("time", 0.0f);
        Tracked = j.value("tracked", std::string());
        if (auto qs = j.find("quests"); qs != j.end() && qs->is_object())
            for (const auto& [id, js] : qs->items()) {
                if (!js.is_object()) continue;
                QuestState s;
                if (!QuestStatusFromName(js.value("status", std::string()), s.Status)) continue;
                s.Started = js.value("started", -1.0f);
                s.Finished = js.value("finished", -1.0f);
                s.Order = js.value("order", 0);
                if (auto p = js.find("progress"); p != js.end() && p->is_object())
                    for (const auto& [o, c] : p->items()) if (c.is_number()) s.Progress[o] = c.get<int>();
                if (auto d = js.find("done"); d != js.end() && d->is_array())
                    for (const auto& o : *d) if (o.is_string()) s.Done[o.get<std::string>()] = true;
                if (auto m = js.find("missed"); m != js.end() && m->is_array())
                    for (const auto& o : *m) if (o.is_string()) s.Missed[o.get<std::string>()] = true;
                s.Reason = js.value("reason", std::string());
                if (auto n = js.find("notes"); n != js.end() && n->is_array())
                    for (const auto& jn : *n) if (jn.is_object()) s.Notes.push_back({ jn.value("time", 0.0f), jn.value("text", std::string()) });
                m_NextOrder = std::max(m_NextOrder, s.Order);
                m_States[id] = std::move(s);
            }
        m_Revision++;
    }

} // namespace Engine
