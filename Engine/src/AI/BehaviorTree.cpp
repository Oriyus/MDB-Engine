#include "AI/BehaviorTree.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_set>

namespace Engine {

    using json = nlohmann::json;

    namespace {
        struct KindInfo { const char* Name; const char* Label; int MaxChildren; };
        constexpr KindInfo kKinds[] = {
            { "sequence", "Sequence", -1 }, { "selector", "Selector", -1 }, { "parallel", "Parallel", -1 },
            { "inverter", "Inverter", 1 }, { "succeeder", "Succeeder", 1 }, { "failer", "Failer", 1 }, { "repeat", "Repeat", 1 },
            { "cooldown", "Cooldown", 1 }, { "timeout", "Timeout", 1 }, { "if", "If", 1 },
            { "condition", "Condition", 0 }, { "action", "Action", 0 }, { "wait", "Wait", 0 }, { "move_to", "Move To", 0 },
            { "look_at", "Look At", 0 }, { "play_state", "Play State", 0 }, { "set_param", "Set Param", 0 }, { "set", "Set", 0 },
            { "log", "Log", 0 }, { "subtree", "Sub-tree", 0 },
        };
        static_assert(sizeof(kKinds) / sizeof(kKinds[0]) == (size_t)BTKind::Count, "a name for every kind");
    }

    const char* BehaviorTree::KindName(BTKind k) { return (int)k >= 0 && k < BTKind::Count ? kKinds[(int)k].Name : "?"; }
    const char* BehaviorTree::KindLabel(BTKind k) { return (int)k >= 0 && k < BTKind::Count ? kKinds[(int)k].Label : "?"; }
    int BehaviorTree::MaxChildren(BTKind k) { return (int)k >= 0 && k < BTKind::Count ? kKinds[(int)k].MaxChildren : 0; }
    bool BehaviorTree::KindFromName(const std::string& s, BTKind& k) {
        for (int i = 0; i < (int)BTKind::Count; i++) if (s == kKinds[i].Name) { k = (BTKind)i; return true; }
        return false;
    }

    const char* BTStatusName(BTStatus s) {
        switch (s) {
        case BTStatus::Running: return "running";
        case BTStatus::Success: return "success";
        case BTStatus::Failure: return "failure";
        default: return "idle";
        }
    }

    // ------------------------------------------------------------ the tree

    int BehaviorTree::IndexOf(int id) const {
        if (m_Index.size() != Nodes.size()) const_cast<BehaviorTree*>(this)->Reindex();
        auto it = m_Index.find(id);
        return it == m_Index.end() ? -1 : it->second;
    }

    void BehaviorTree::Reindex() {
        m_Index.clear();
        for (int i = 0; i < (int)Nodes.size(); i++) m_Index[Nodes[i].Id] = i;
    }

    int BehaviorTree::NewId() const {
        int id = 1;
        for (const auto& n : Nodes) id = std::max(id, n.Id + 1);
        return id;
    }

    int BehaviorTree::ParentOf(int id) const {
        for (const auto& n : Nodes)
            if (std::find(n.Children.begin(), n.Children.end(), id) != n.Children.end()) return n.Id;
        return 0;
    }

    std::vector<std::string> BehaviorTree::Issues(std::vector<int>* nodes) const {
        std::vector<std::string> out;
        auto add = [&](int node, const std::string& s) { out.push_back(s); if (nodes) nodes->push_back(node); };
        auto label = [&](const BTNode& n) { return (n.Name.empty() ? std::string(KindLabel(n.Kind)) : n.Name) + " (#" + std::to_string(n.Id) + ")"; };
        if (Nodes.empty()) { add(0, "The tree has no nodes"); return out; }
        if (!Find(Root)) add(0, "No root node (right-click a node: Make root)");

        std::unordered_map<int, int> parents;
        for (const auto& n : Nodes) {
            const int max = MaxChildren(n.Kind);
            if (max == 0 && !n.Children.empty() && n.Kind != BTKind::Subtree) add(n.Id, label(n) + ": a leaf with children (they never run)");
            if (max == 1 && n.Children.size() != 1) add(n.Id, label(n) + (n.Children.empty() ? ": needs a child" : ": has more than one child (only the first runs)"));
            if (max < 0 && n.Children.empty()) add(n.Id, label(n) + ": has no children");
            for (int c : n.Children) {
                if (!Find(c)) add(n.Id, label(n) + ": a child that doesn't exist (#" + std::to_string(c) + ")");
                else if (++parents[c] == 2) add(c, label(*Find(c)) + ": has more than one parent");
            }
            switch (n.Kind) {
            case BTKind::Condition: case BTKind::If:
                if (n.Code.empty()) add(n.Id, label(n) + ": no condition"); break;
            case BTKind::Action:
                if (n.Call.empty() && n.Code.empty()) add(n.Id, label(n) + ": neither a function to call nor code"); break;
            case BTKind::MoveTo: case BTKind::LookAt:
                if (n.Target.empty()) add(n.Id, label(n) + ": no target"); break;
            case BTKind::Subtree:
                if (n.File.empty()) add(n.Id, label(n) + ": no tree file"); break;
            case BTKind::Set: case BTKind::SetParam: case BTKind::PlayState:
                if (n.Key.empty()) add(n.Id, label(n) + (n.Kind == BTKind::PlayState ? ": no state" : ": no key")); break;
            default: break;
            }
        }
        if (parents.count(Root)) add(Root, "The root node has a parent");

        // Reachable from the root, and no loops
        std::unordered_set<int> seen, onPath;
        bool loop = false;
        std::function<void(int)> walk = [&](int id) {
            if (onPath.count(id)) { loop = true; return; }
            if (seen.count(id)) return;
            seen.insert(id);
            onPath.insert(id);
            if (const BTNode* n = Find(id)) for (int c : n->Children) walk(c);
            onPath.erase(id);
        };
        if (Find(Root)) walk(Root);
        if (loop) add(0, "The tree loops back on itself");
        for (const auto& n : Nodes)
            if (!seen.count(n.Id) && !parents.count(n.Id) && n.Id != Root) add(n.Id, label(n) + ": not connected to the root (never runs)");
        return out;
    }

    // ------------------------------------------------------------ JSON

    bool BehaviorTreeFromJson(const json& j, BehaviorTree& out, std::string& error) {
        out = BehaviorTree();
        if (!j.is_object()) { error = "not a JSON object"; return false; }
        out.Root = j.value("root", 0);
        if (j.contains("blackboard") && j["blackboard"].is_object()) out.Blackboard = j["blackboard"];
        if (!j.contains("nodes") || !j["nodes"].is_array()) { error = "no \"nodes\" list"; return false; }
        for (const auto& jn : j["nodes"]) {
            if (!jn.is_object()) continue;
            BTNode n;
            n.Id = jn.value("id", 0);
            const std::string kind = jn.value("kind", std::string("sequence"));
            if (!BehaviorTree::KindFromName(kind, n.Kind)) { error = "node " + std::to_string(n.Id) + ": unknown kind '" + kind + "'"; return false; }
            n.Name = jn.value("name", std::string());
            if (jn.contains("pos") && jn["pos"].is_array() && jn["pos"].size() == 2) n.Pos = { jn["pos"][0].get<float>(), jn["pos"][1].get<float>() };
            if (jn.contains("children") && jn["children"].is_array())
                for (const auto& c : jn["children"]) if (c.is_number_integer()) n.Children.push_back(c.get<int>());
            n.Reactive = jn.value("reactive", false);
            n.RequireAll = jn.value("all", false);
            n.Count = std::max(0, jn.value("count", 0));
            n.UntilFail = jn.value("untilFail", false);
            n.Seconds = std::max(0.0f, jn.value("seconds", 1.0f));
            n.Random = std::max(0.0f, jn.value("random", 0.0f));
            n.Code = jn.value("code", std::string());
            n.Call = jn.value("call", std::string());
            n.Target = jn.value("target", std::string());
            n.Key = jn.value("key", std::string());
            n.Speed = jn.value("speed", n.Kind == BTKind::LookAt ? 360.0f : 3.0f);
            n.Radius = std::max(0.0f, jn.value("radius", 0.5f));
            n.AnimParam = jn.value("animParam", std::string());
            if (auto a = jn.find("avoidUnits"); a != jn.end()) n.AvoidUnits = a->is_boolean() ? (a->get<bool>() ? 4.0f : 0.0f) : std::max(0.0f, a->is_number() ? a->get<float>() : 0.0f);
            n.Wait = std::max(0.0f, jn.value("wait", 10.0f));
            n.UseNavMesh = jn.value("navmesh", false);
            n.Layer = std::max(0, jn.value("layer", 0));
            n.Blend = std::max(0.0f, jn.value("blend", 0.2f));
            n.File = jn.value("tree", std::string());
            if (n.Id <= 0) { error = "a node without an id (ids are 1 and up)"; return false; }
            if (out.Find(n.Id)) { error = "two nodes with id " + std::to_string(n.Id); return false; }
            out.Nodes.push_back(std::move(n));
            out.Reindex();
        }
        return true;
    }

    json BehaviorTreeToJson(const BehaviorTree& t) {
        json nodes = json::array();
        for (const auto& n : t.Nodes) {
            json j = { { "id", n.Id }, { "kind", BehaviorTree::KindName(n.Kind) }, { "pos", { std::round(n.Pos.x), std::round(n.Pos.y) } } };
            if (!n.Name.empty()) j["name"] = n.Name;
            if (!n.Children.empty()) j["children"] = n.Children;
            switch (n.Kind) {
            case BTKind::Sequence: case BTKind::Selector: if (n.Reactive) j["reactive"] = true; break;
            case BTKind::Parallel: if (n.RequireAll) j["all"] = true; break;
            case BTKind::Repeat: if (n.Count) j["count"] = n.Count; if (n.UntilFail) j["untilFail"] = true; break;
            case BTKind::Cooldown: case BTKind::Timeout: j["seconds"] = n.Seconds; break;
            case BTKind::Wait: j["seconds"] = n.Seconds; if (n.Random > 0.0f) j["random"] = n.Random; break;
            case BTKind::If: case BTKind::Condition: case BTKind::Log: j["code"] = n.Code; break;
            case BTKind::Action: if (!n.Call.empty()) j["call"] = n.Call; if (!n.Code.empty()) j["code"] = n.Code; break;
            case BTKind::MoveTo:
                j["target"] = n.Target; j["speed"] = n.Speed; j["radius"] = n.Radius;
                if (!n.AnimParam.empty()) j["animParam"] = n.AnimParam;
                if (n.AvoidUnits > 0.0f) j["avoidUnits"] = n.AvoidUnits;
                if (n.Wait != 10.0f) j["wait"] = n.Wait;
                if (n.UseNavMesh) j["navmesh"] = true;
                break;
            case BTKind::LookAt: j["target"] = n.Target; j["speed"] = n.Speed; break;
            case BTKind::Subtree: j["tree"] = n.File; break;
            case BTKind::PlayState: j["key"] = n.Key; if (n.Layer) j["layer"] = n.Layer; j["blend"] = n.Blend; break;
            case BTKind::SetParam: case BTKind::Set: j["key"] = n.Key; j["code"] = n.Code; break;
            default: break;
            }
            nodes.push_back(std::move(j));
        }
        return { { "version", 1 }, { "root", t.Root }, { "blackboard", t.Blackboard }, { "nodes", std::move(nodes) } };
    }

    // ------------------------------------------------------------ sub-trees

    std::shared_ptr<const BehaviorTree> ResolveBehaviorTree(std::shared_ptr<const BehaviorTree> raw,
        const std::function<std::shared_ptr<const BehaviorTree>(const std::string&, std::string&)>& load,
        std::vector<std::string>& problems) {
        if (!raw) return raw;
        bool any = false;
        for (const auto& n : raw->Nodes) any = any || n.Kind == BTKind::Subtree;
        if (!any) return raw;
        auto out = std::make_shared<BehaviorTree>(*raw);
        const size_t own = out->Nodes.size();
        for (size_t i = 0; i < own; i++) {
            if (out->Nodes[i].Kind != BTKind::Subtree) continue;
            out->Nodes[i].Children.clear();
            const std::string file = out->Nodes[i].File;
            const int at = out->Nodes[i].Id;
            const std::string label = out->Nodes[i].Name.empty() ? "Sub-tree #" + std::to_string(at) : out->Nodes[i].Name;
            if (file.empty()) continue;
            std::string err;
            auto sub = load(file, err);
            if (!sub) { problems.push_back(label + ": " + (err.empty() ? "can't read " + file : err)); continue; }
            if (!sub->Find(sub->Root)) { problems.push_back(label + ": " + file + " has no root"); continue; }
            const int offset = out->NewId() - 1;
            for (const BTNode& s : sub->Nodes) {
                BTNode c = s;
                c.Id += offset;
                for (int& ch : c.Children) ch += offset;
                c.FromSubtree = s.FromSubtree ? s.FromSubtree + offset : at;
                out->Nodes.push_back(std::move(c));
            }
            out->Nodes[i].Children = { sub->Root + offset };
            for (auto& [key, value] : sub->Blackboard.items())
                if (!out->Blackboard.contains(key)) out->Blackboard[key] = value;
            auto addUse = [&](const std::string& u) {
                if (std::find(out->Uses.begin(), out->Uses.end(), u) == out->Uses.end()) out->Uses.push_back(u);
            };
            addUse(file);
            for (const auto& u : sub->Uses) addUse(u);
        }
        out->Reindex();
        return out;
    }

    // ------------------------------------------------------------ running it

    void BTInstance::SetTree(std::shared_ptr<const BehaviorTree> tree) {
        m_Tree = std::move(tree);
        m_States.assign(m_Tree ? m_Tree->Nodes.size() : 0, BTNodeState{});
        m_Ticks = m_Runs = 0;
        m_Last = BTStatus::Idle;
    }

    void BTInstance::Reset(BTHost* host) {
        if (m_Tree && host) {
            const int root = m_Tree->IndexOf(m_Tree->Root);
            if (root >= 0) Abort(*host, root);
        }
        m_States.assign(m_Tree ? m_Tree->Nodes.size() : 0, BTNodeState{});
        m_Last = BTStatus::Idle;
    }

    BTStatus BTInstance::Tick(BTHost& host, float dt) {
        if (!m_Tree) return BTStatus::Idle;
        const int root = m_Tree->IndexOf(m_Tree->Root);
        if (root < 0) return BTStatus::Idle;
        m_Ticks++;
        m_Time += dt;
        m_Last = Exec(host, root, dt);
        if (m_Last != BTStatus::Running) m_Runs++;
        return m_Last;
    }

    json BTInstance::Save() const {
        json ids = json::array(), states = json::array();
        if (m_Tree)
            for (size_t i = 0; i < m_Tree->Nodes.size(); i++) {
                ids.push_back(m_Tree->Nodes[i].Id);
                const BTNodeState& s = m_States[i];
                states.push_back({ (int)s.Status, s.Open, s.Child, s.Count, s.Timer, s.Until, s.CooldownUntil });
            }
        return { { "nodes", ids }, { "states", states }, { "time", m_Time }, { "ticks", m_Ticks }, { "runs", m_Runs },
                 { "last", (int)m_Last } };
    }

    bool BTInstance::Load(const json& j) {
        if (!m_Tree || !j.is_object()) return false;
        const json& ids = j.value("nodes", json::array());
        const json& states = j.value("states", json::array());
        const size_t n = m_Tree->Nodes.size();
        if (!ids.is_array() || !states.is_array() || ids.size() != n || states.size() != n) return false;
        for (size_t i = 0; i < n; i++)
            if (!ids[i].is_number_integer() || ids[i].get<int>() != m_Tree->Nodes[i].Id || !states[i].is_array() || states[i].size() != 7)
                return false;
        for (size_t i = 0; i < n; i++) {
            const json& a = states[i];
            BTNodeState s;
            s.Status = (BTStatus)std::clamp(a[0].get<int>(), 0, 3);
            s.Open = a[1].get<bool>();
            s.Child = a[2].get<int>();
            s.Count = a[3].get<int>();
            s.Timer = a[4].get<float>();
            s.Until = a[5].get<float>();
            s.CooldownUntil = a[6].get<double>();
            // a host leaf that was running starts over (its path / mem / animation wasn't saved)
            if (s.Open && BehaviorTree::IsHostLeaf(m_Tree->Nodes[i].Kind)) { s.Open = false; s.Status = BTStatus::Idle; }
            m_States[i] = s;
        }
        m_Time = j.value("time", 0.0);
        m_Ticks = j.value("ticks", 0u);
        m_Runs = j.value("runs", 0u);
        m_Last = (BTStatus)std::clamp(j.value("last", 0), 0, 3);
        return true;
    }

    std::vector<int> BTInstance::Active() const {
        std::vector<int> out;
        if (!m_Tree) return out;
        std::function<void(int)> walk = [&](int id) {
            const int i = m_Tree->IndexOf(id);
            if (i < 0 || !m_States[i].Open) return;
            out.push_back(id);
            for (int c : m_Tree->Nodes[i].Children) walk(c);
        };
        walk(m_Tree->Root);
        return out;
    }

    void BTInstance::Abort(BTHost& host, int index) {
        BTNodeState& st = m_States[index];
        if (!st.Open) return;
        const BTNode& n = m_Tree->Nodes[index];
        for (int c : n.Children) if (const int ci = m_Tree->IndexOf(c); ci >= 0) Abort(host, ci);
        st.Open = false;
        st.Status = BTStatus::Idle;
        if (BehaviorTree::IsHostLeaf(n.Kind)) host.Abort(n, index);
    }

    BTStatus BTInstance::Finish(BTHost& host, int index, BTStatus s) {
        BTNodeState& st = m_States[index];
        st.Status = s;
        if (s != BTStatus::Running) {
            const BTNode& n = m_Tree->Nodes[index];
            for (int c : n.Children) if (const int ci = m_Tree->IndexOf(c); ci >= 0) Abort(host, ci);   // anything still open below
            st.Open = false;
            if (BehaviorTree::IsHostLeaf(n.Kind)) host.Finished(n, index);
        }
        return s;
    }

    BTStatus BTInstance::Exec(BTHost& host, int index, float dt) {
        const BTNode& n = m_Tree->Nodes[index];
        BTNodeState& st = m_States[index];
        const bool first = !st.Open;
        if (first) { st.Open = true; st.Child = 0; st.Count = 0; st.Timer = 0.0f; st.Until = 0.0f; }
        st.Ticked = m_Ticks;
        st.Status = BTStatus::Running;
        auto child = [&](size_t i) { return i < n.Children.size() ? m_Tree->IndexOf(n.Children[i]) : -1; };

        switch (n.Kind) {
        case BTKind::Sequence:
        case BTKind::Selector: {
            const BTStatus stop = n.Kind == BTKind::Sequence ? BTStatus::Failure : BTStatus::Success;   // ends the run
            for (int i = n.Reactive ? 0 : st.Child; i < (int)n.Children.size(); i++) {
                const int ci = child(i);
                if (ci < 0) continue;
                const BTStatus r = Exec(host, ci, dt);
                if (r == BTStatus::Running) {
                    // reactive: an earlier child took over from a later running one
                    for (int k = i + 1; k < (int)n.Children.size(); k++) if (const int ck = child(k); ck >= 0) Abort(host, ck);
                    st.Child = i;
                    return BTStatus::Running;
                }
                if (r == stop) return Finish(host, index, stop);
            }
            return Finish(host, index, stop == BTStatus::Failure ? BTStatus::Success : BTStatus::Failure);
        }
        case BTKind::Parallel: {
            int succeeded = 0, failed = 0, counted = 0;
            for (size_t i = 0; i < n.Children.size(); i++) {
                const int ci = child(i);
                if (ci < 0) continue;
                counted++;
                BTNodeState& cs = m_States[ci];
                BTStatus r = cs.Status;
                // a child that finished during this run keeps its result (Ticked marks it as part of this run)
                if (first || cs.Open || r == BTStatus::Idle || r == BTStatus::Running) r = Exec(host, ci, dt);
                if (r == BTStatus::Success) succeeded++;
                else if (r == BTStatus::Failure) failed++;
            }
            if (n.RequireAll) {
                if (failed > 0) return Finish(host, index, BTStatus::Failure);
                if (succeeded == counted) return Finish(host, index, BTStatus::Success);
            }
            else {
                if (succeeded > 0) return Finish(host, index, BTStatus::Success);
                if (failed == counted) return Finish(host, index, BTStatus::Failure);
            }
            return BTStatus::Running;
        }
        case BTKind::Inverter: case BTKind::Succeeder: case BTKind::Failer: {
            const int ci = child(0);
            if (ci < 0) return Finish(host, index, BTStatus::Failure);
            const BTStatus r = Exec(host, ci, dt);
            if (r == BTStatus::Running) return r;
            if (n.Kind == BTKind::Succeeder) return Finish(host, index, BTStatus::Success);
            if (n.Kind == BTKind::Failer) return Finish(host, index, BTStatus::Failure);
            return Finish(host, index, r == BTStatus::Success ? BTStatus::Failure : BTStatus::Success);
        }
        case BTKind::Repeat: {
            const int ci = child(0);
            if (ci < 0) return Finish(host, index, BTStatus::Failure);
            const BTStatus r = Exec(host, ci, dt);
            if (r == BTStatus::Running) return r;
            if (r == BTStatus::Failure) return Finish(host, index, n.UntilFail ? BTStatus::Success : BTStatus::Failure);
            st.Count++;
            if (n.Count > 0 && st.Count >= n.Count) return Finish(host, index, BTStatus::Success);
            return BTStatus::Running;              // the child starts again next tick
        }
        case BTKind::Cooldown: {
            const int ci = child(0);
            if (ci < 0) return Finish(host, index, BTStatus::Failure);
            if (first && m_Time < st.CooldownUntil) return Finish(host, index, BTStatus::Failure);
            const BTStatus r = Exec(host, ci, dt);
            if (r == BTStatus::Running) return r;
            st.CooldownUntil = m_Time + n.Seconds;
            return Finish(host, index, r);
        }
        case BTKind::Timeout: {
            const int ci = child(0);
            if (ci < 0) return Finish(host, index, BTStatus::Failure);
            if (!first) st.Timer += dt;
            if (st.Timer >= n.Seconds) return Finish(host, index, BTStatus::Failure);   // Finish stops the child
            const BTStatus r = Exec(host, ci, dt);
            return r == BTStatus::Running ? r : Finish(host, index, r);
        }
        case BTKind::If: {
            const int ci = child(0);
            if (ci < 0 || !host.Check(n, index)) return Finish(host, index, BTStatus::Failure);
            const BTStatus r = Exec(host, ci, dt);
            return r == BTStatus::Running ? r : Finish(host, index, r);
        }
        case BTKind::Subtree: {                     // its tree's root, copied in as its child
            const int ci = child(0);
            if (ci < 0) return Finish(host, index, BTStatus::Failure);
            const BTStatus r = Exec(host, ci, dt);
            return r == BTStatus::Running ? r : Finish(host, index, r);
        }
        case BTKind::Condition:
            return Finish(host, index, host.Check(n, index) ? BTStatus::Success : BTStatus::Failure);
        case BTKind::Wait: {
            if (first) st.Until = n.Seconds + (n.Random > 0.0f ? host.Random01() * n.Random : 0.0f);
            else st.Timer += dt;
            return st.Timer >= st.Until ? Finish(host, index, BTStatus::Success) : BTStatus::Running;
        }
        default: {
            const BTStatus r = host.Leaf(n, index, first, dt);
            return r == BTStatus::Running ? r : Finish(host, index, r == BTStatus::Idle ? BTStatus::Success : r);
        }
        }
    }

} // namespace Engine
