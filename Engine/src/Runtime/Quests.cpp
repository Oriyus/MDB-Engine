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
        if (auto n = j.find("next"); n != j.end()) {
            if (n->is_string()) q.Next.push_back(n->get<std::string>());
            else if (n->is_array()) for (const auto& s : *n) if (s.is_string()) q.Next.push_back(s.get<std::string>());
        }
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
                required = required || !o.Optional;
            }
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
                for (const auto& n : d->Next) {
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

    bool QuestLog::RequiredDone(const QuestDef& def) const {
        for (const auto& o : def.Objectives)
            if (!o.Optional && !ObjectiveDone(def.Id, o.Id)) return false;
        return true;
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
        if (!o || it->second.Done[o->Id]) return false;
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

    bool QuestLog::Fail(const QuestDef& def, std::vector<QuestChange>& out) {
        auto it = m_States.find(def.Id);
        if (it == m_States.end() || it->second.Status != QuestStatus::Active) return false;
        it->second.Status = QuestStatus::Failed;
        it->second.Finished = Time;
        if (Tracked == def.Id) Tracked.clear();
        m_Revision++;
        out.push_back({ QuestChange::What::Failed, def.Id });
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
                if (auto n = js.find("notes"); n != js.end() && n->is_array())
                    for (const auto& jn : *n) if (jn.is_object()) s.Notes.push_back({ jn.value("time", 0.0f), jn.value("text", std::string()) });
                m_NextOrder = std::max(m_NextOrder, s.Order);
                m_States[id] = std::move(s);
            }
        m_Revision++;
    }

} // namespace Engine
