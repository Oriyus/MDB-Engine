#include "EditorHistory.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/EntityJson.h"
#include "Scene/SceneSerializer.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <set>
#include <unordered_map>

using namespace Engine;

namespace {

    struct EntityText {
        std::string Name, Transform, Rest;      // Rest: prefab link + components
        std::string All() const { return Name + '\n' + Transform + '\n' + Rest; }
    };

    std::vector<EntityText> Describe(Scene& scene, const ResourceRegistry& res) {
        std::vector<EntityText> out;
        auto& reg = scene.Registry();
        for (auto h : reg.view<TagComponent>()) {
            Entity e(h, &scene);
            EntityText t;
            t.Name = e.Get<TagComponent>().Tag;
            t.Transform = TransformToJson(e.Get<TransformComponent>()).dump();
            nlohmann::json rest = ComponentsToJson(e, res);
            if (e.Has<PrefabComponent>()) rest["prefab"] = e.Get<PrefabComponent>().Path;
            if (e.Has<ParentComponent>()) rest["parent"] = e.Get<ParentComponent>().Parent;
            rest["id"] = scene.GetID(h);
            t.Rest = rest.dump();
            out.push_back(std::move(t));
        }
        return out;
    }

    std::string Join(const std::vector<EntityText>& v) {
        std::string s;
        for (const auto& e : v) { s += e.All(); s += "\n\n"; }
        return s;
    }

    // Name a change by what differs between two scenes, e.g. "Add Cube", "Move Coin",
    // "Edit Sun", "Delete 3 entities". Entities are matched as text (a multiset difference).
    std::string Describe(const std::vector<EntityText>& before, const std::vector<EntityText>& after) {
        std::vector<std::string> a, b;
        for (const auto& e : before) a.push_back(e.All());
        for (const auto& e : after) b.push_back(e.All());
        std::sort(a.begin(), a.end());
        std::sort(b.begin(), b.end());
        std::vector<std::string> removed, added;
        std::set_difference(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(removed));
        std::set_difference(b.begin(), b.end(), a.begin(), a.end(), std::back_inserter(added));

        auto find = [](const std::vector<EntityText>& v, const std::string& all) -> const EntityText* {
            for (const auto& e : v) if (e.All() == all) return &e;
            return nullptr;
        };
        auto plural = [](size_t n) { return std::to_string(n) + " entities"; };

        if (before.size() < after.size()) {
            const size_t n = after.size() - before.size();
            if (n == 1 && added.size() == 1) return "Add " + find(after, added[0])->Name;
            return "Add " + plural(n);
        }
        if (before.size() > after.size()) {
            const size_t n = before.size() - after.size();
            if (n == 1 && removed.size() == 1) return "Delete " + find(before, removed[0])->Name;
            return "Delete " + plural(n);
        }
        if (added.size() == 1 && removed.size() == 1) {
            const EntityText* was = find(before, removed[0]);
            const EntityText* now = find(after, added[0]);
            if (was->Name != now->Name && was->Transform == now->Transform && was->Rest == now->Rest)
                return "Rename " + was->Name;
            if (was->Rest == now->Rest && was->Name == now->Name) {
                // Only the transform changed: say which part
                const auto a = nlohmann::json::parse(was->Transform), b = nlohmann::json::parse(now->Transform);
                const bool p = a["position"] != b["position"], r = a["rotation"] != b["rotation"], s = a["scale"] != b["scale"];
                if (p && !r && !s) return "Move " + now->Name;
                if (r && !p && !s) return "Rotate " + now->Name;
                if (s && !p && !r) return "Scale " + now->Name;
                return "Transform " + now->Name;
            }
            return "Edit " + now->Name;
        }
        return added.empty() ? "Reorder" : "Edit " + plural(added.size());
    }

    int IndexOf(Scene& scene, entt::entity selected) {
        if (selected == entt::null) return -1;
        int i = 0;
        for (auto h : scene.Registry().view<TagComponent>()) {
            if (h == selected) return i;
            i++;
        }
        return -1;
    }

    const std::string kNothing;

} // namespace

// "Change Post Processing" / "Change Sky, Shadows": the settings sections that differ (top-level keys of the block)
static std::string SettingsLabel(const std::string& before, const std::string& after) {
    const nlohmann::json a = nlohmann::json::parse(before, nullptr, false), b = nlohmann::json::parse(after, nullptr, false);
    if (!a.is_object() || !b.is_object()) return "Change Scene Settings";
    static const std::pair<const char*, const char*> kNames[] = {
        { "environment", "Environment" }, { "post", "Post Processing" }, { "shadows", "Shadows" }, { "ao", "Ambient Occlusion" },
        { "bloom", "Bloom" }, { "volumetricFog", "Volumetric Fog" }, { "physics", "Gravity" }, { "wind", "Wind" },
        { "lod", "Levels of Detail" }, { "sky", "Sky" }, { "map", "Minimap" }, { "lightmaps", "Baked Lighting" }, { "navMesh", "Navigation Mesh" },
        { "music", "Music" }, { "ssr", "Screen-Space Reflections" }, { "cameraEffects", "Camera Effects" } };
    std::string out;
    std::set<std::string> keys;
    for (auto& [k, v] : a.items()) keys.insert(k);
    for (auto& [k, v] : b.items()) keys.insert(k);
    for (const std::string& k : keys) {
        if (a.contains(k) && b.contains(k) && a[k] == b[k]) continue;
        std::string name = k;
        for (const auto& [key, n] : kNames) if (k == key) name = n;
        out += (out.empty() ? "" : ", ") + name;
    }
    return out.empty() ? "Change Scene Settings" : "Change " + out;
}

void EditorHistory::PutSettings(size_t from, size_t to) {
    if (!ApplySettings || to >= m_States.size()) return;
    const std::string& want = m_States[to].Settings;
    if (want.empty() || (from < m_States.size() && m_States[from].Settings == want)) return;
    ApplySettings(want);
}

std::string EditorHistory::MakeKey(Scene& scene, const ResourceRegistry& res) {
    return Join(::Describe(scene, res));
}

void EditorHistory::Reset(Scene& scene, entt::entity selected, const ResourceRegistry& res) {
    m_States.clear();
    State s;
    int unused = -1;
    s.Snapshot = scene.Capture(entt::null, unused);
    s.Selected = IndexOf(scene, selected);
    s.Key = MakeKey(scene, res);
    if (SettingsKey) s.Settings = SettingsKey();
    m_States.push_back(std::move(s));
    m_Index = 0;
    m_Saved = 0;
}

bool EditorHistory::Track(Scene& scene, entt::entity selected, const ResourceRegistry& res, const std::string& givenLabel) {
    if (m_States.empty()) { Reset(scene, selected, res); return false; }

    const auto now = ::Describe(scene, res);
    std::string key = Join(now);
    if (m_States[m_Index].Key.empty()) {           // undone into without its key (shouldn't happen): this is it
        m_States[m_Index].Key = std::move(key);
        return false;
    }
    std::string settings = SettingsKey ? SettingsKey() : std::string();
    const bool sameSettings = settings == m_States[m_Index].Settings || m_States[m_Index].Settings.empty();
    if (m_States[m_Index].Settings.empty()) m_States[m_Index].Settings = settings;   // read without them: these are its
    if (key == m_States[m_Index].Key && sameSettings) {
        m_States[m_Index].Selected = IndexOf(scene, selected);   // keep the latest selection for this state
        return false;
    }

    // Describe the step against the current state (re-derived from its snapshot)
    std::string label = givenLabel;
    if (label.empty() && key == m_States[m_Index].Key) label = SettingsLabel(m_States[m_Index].Settings, settings);
    if (label.empty()) {
        Scene before;
        before.Restore(m_States[m_Index].Snapshot, -1);
        label = ::Describe(::Describe(before, res), now);
    }

    m_States.resize(m_Index + 1);                 // a new edit drops the redo branch
    if (m_Saved > (long)m_Index) m_Saved = -1;    // the saved state was on that branch

    State s;
    int unused = -1;
    s.Snapshot = scene.Capture(entt::null, unused);
    s.Selected = IndexOf(scene, selected);
    s.Key = std::move(key);
    s.Label = std::move(label);
    s.Settings = std::move(settings);
    m_States.push_back(std::move(s));
    m_Index++;

    if (m_States.size() > m_Limit) {              // forget the oldest
        m_States.erase(m_States.begin());
        m_Index--;
        m_Saved = m_Saved > 0 ? m_Saved - 1 : -1;
    }
    return true;
}

const std::string& EditorHistory::UndoLabel() const { return CanUndo() ? m_States[m_Index].Label : kNothing; }
const std::string& EditorHistory::RedoLabel() const { return CanRedo() ? m_States[m_Index + 1].Label : kNothing; }

entt::entity EditorHistory::Undo(Scene& scene, const ResourceRegistry* res) {
    if (!CanUndo()) return entt::null;
    m_Index--;
    PutSettings(m_Index + 1, m_Index);
    const entt::entity e = scene.Restore(m_States[m_Index].Snapshot, m_States[m_Index].Selected);   // its selection, as it was
    if (m_States[m_Index].Key.empty() && res) m_States[m_Index].Key = MakeKey(scene, *res);   // a state read from a file
    return e;
}

entt::entity EditorHistory::Redo(Scene& scene, const ResourceRegistry* res) {
    if (!CanRedo()) return entt::null;
    m_Index++;
    PutSettings(m_Index - 1, m_Index);
    const entt::entity e = scene.Restore(m_States[m_Index].Snapshot, m_States[m_Index].Selected);
    if (m_States[m_Index].Key.empty() && res) m_States[m_Index].Key = MakeKey(scene, *res);
    return e;
}

void EditorHistory::RewritePaths(const std::function<void(Engine::EntitySnapshot&)>& patch,
    const std::function<std::string(const std::string&)>& rewriteKey) {
    for (State& s : m_States) {
        s.Texts.reset();
        for (Engine::EntitySnapshot& e : s.Snapshot) patch(e);
        s.Key = rewriteKey(s.Key);
    }
}

// ------------------------------------------------------------------ undo across restarts
#include "Runtime/LevelState.h"
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace {
    constexpr int kHistoryVersion = 1;

    // Every entity of a snapshot as id -> EntityState text, in the scene's order; the selected one's id
    const std::vector<std::pair<uint64_t, std::string>>& StateEntities(const EditorHistory::State& s, const ResourceRegistry& res,
        uint64_t& selectedId) {
        if (!s.Texts) {
            Scene scratch;
            const entt::entity sel = scratch.Restore(s.Snapshot, s.Selected);
            s.SelectedId = sel != entt::null ? scratch.GetID(sel) : 0;
            auto out = std::make_shared<std::vector<std::pair<uint64_t, std::string>>>();
            for (auto h : scratch.Registry().view<TagComponent>())
                out->emplace_back(scratch.GetID(h), EntityState(scratch, h, res).dump());
            s.Texts = std::move(out);
        }
        selectedId = s.SelectedId;
        return *s.Texts;
    }
}

bool EditorHistory::WriteFile(const std::string& path, const std::string& sceneName, const std::string& fileHash,
    const ResourceRegistry& res, std::string* why) const {
    if (m_States.empty()) { if (why) *why = "no history"; return false; }
    nlohmann::json j;
    j["version"] = kHistoryVersion;
    j["scene"] = sceneName;
    j["fileHash"] = fileHash;
    j["index"] = (int64_t)m_Index;
    j["saved"] = (int64_t)m_Saved;
    nlohmann::json states = nlohmann::json::array();
    std::map<uint64_t, std::string> prev;
    std::string prevSettings;
    for (size_t i = 0; i < m_States.size(); i++) {
        uint64_t sel = 0;
        const auto& now = StateEntities(m_States[i], res, sel);
        nlohmann::json s;
        s["label"] = m_States[i].Label;
        if (!m_States[i].Settings.empty() && m_States[i].Settings != prevSettings) {
            nlohmann::json js = nlohmann::json::parse(m_States[i].Settings, nullptr, false);
            if (!js.is_discarded()) s["settings"] = std::move(js);
            prevSettings = m_States[i].Settings;
        }
        if (sel) s["selected"] = std::to_string(sel);
        nlohmann::json ents = nlohmann::json::array(), removed = nlohmann::json::array();
        std::map<uint64_t, std::string> cur;
        for (const auto& [id, text] : now) {
            auto it = prev.find(id);
            if (it == prev.end() || it->second != text) ents.push_back(nlohmann::json::parse(text));
            cur.emplace(id, text);
        }
        for (const auto& [id, text] : prev) if (!cur.count(id)) removed.push_back(std::to_string(id));
        // the order the scene lists them in (so a rebuilt state reads the same)
        nlohmann::json order = nlohmann::json::array();
        for (const auto& [id, text] : now) order.push_back(std::to_string(id));
        s["entities"] = std::move(ents);
        if (!removed.empty()) s["removed"] = std::move(removed);
        s["order"] = std::move(order);
        states.push_back(std::move(s));
        prev = std::move(cur);
    }
    j["states"] = std::move(states);

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    fs::create_directories(p.parent_path(), ec);
    const fs::path tmp = fs::u8path(path + ".tmp");
    {
        std::ofstream f(tmp, std::ios::binary);
        if (!f) { if (why) *why = "can't write " + path; return false; }
        f << j.dump();
        if (!f) { if (why) *why = "can't write " + path; return false; }
    }
    fs::rename(tmp, p, ec);
    if (ec) { fs::remove(tmp, ec); if (why) *why = "can't write " + path; return false; }
    return true;
}

bool EditorHistory::ReadFile(const std::string& path, const std::string& fileHash, Scene& scene, entt::entity selected,
    const ResourceRegistry& res, std::string* why) {
    auto fail = [&](const std::string& w) { if (why) *why = w; return false; };
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
    if (!f) return fail("no history file");
    std::stringstream ss;
    ss << f.rdbuf();
    nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return fail("the history file doesn't parse");
    if (j.value("version", 0) != kHistoryVersion) return fail("another history format");
    if (j.value("fileHash", std::string()) != fileHash) return fail("the scene file changed since");
    const long saved = (long)j.value("saved", (int64_t)-1);
    const auto& states = j["states"];
    if (!states.is_array() || saved < 0 || saved >= (long)states.size()) return fail("the scene was never saved from it");

    std::vector<State> out;
    try {
        Scene built;
        std::string settings;                      // carried forward: written only when they changed
        for (size_t i = 0; i < states.size(); i++) {
            const auto& s = states[i];
            for (const auto& e : s.at("entities")) ApplyEntityState(built, e, res);
            if (auto r = s.find("removed"); r != s.end())
                for (const auto& id : *r) {
                    const entt::entity h = built.FindByID(std::stoull(id.get<std::string>()));
                    if (h != entt::null && built.Registry().valid(h)) built.DestroyEntity(Entity(h, &built));
                }
            // The snapshot in the listed order, so the state lists its entities as the scene did (a snapshot restores in
            // its own order). Its key is worked out when it is first undone / redone into (Undo / Redo with res).
            std::unordered_map<uint64_t, size_t> place;
            auto texts = std::make_shared<std::vector<std::pair<uint64_t, std::string>>>();
            for (const auto& idText : s.at("order")) {
                const uint64_t id = std::stoull(idText.get<std::string>());
                const entt::entity h = built.FindByID(id);
                if (h == entt::null) throw std::runtime_error("an entity the order names is missing");
                place[id] = place.size();
                texts->emplace_back(id, EntityState(built, h, res).dump());
            }
            State st;
            int unused = -1;
            const uint64_t selId = s.contains("selected") ? std::stoull(s["selected"].get<std::string>()) : 0;
            st.Snapshot = built.Capture(entt::null, unused);
            if (st.Snapshot.size() != place.size()) throw std::runtime_error("the state has more entities than it lists");
            std::sort(st.Snapshot.begin(), st.Snapshot.end(), [&](const EntitySnapshot& a, const EntitySnapshot& b) {
                return place.at(a.ID) < place.at(b.ID);
            });
            st.Selected = -1;
            if (selId) for (size_t k = 0; k < st.Snapshot.size(); k++) if (st.Snapshot[k].ID == selId) st.Selected = (int)k;
            if (auto js = s.find("settings"); js != s.end() && js->is_object()) settings = js->dump();
            st.Settings = settings;
            st.Label = s.value("label", std::string());
            st.Texts = std::move(texts);           // the next WriteFile needn't work them out again
            st.SelectedId = selId;
            out.push_back(std::move(st));
        }
    }
    catch (const std::exception& e) { return fail(std::string("the history doesn't rebuild: ") + e.what()); }

    // The loaded scene is the saved state (the file is unchanged): use it as it is
    int unused = -1;
    out[saved].Snapshot = scene.Capture(entt::null, unused);
    out[saved].Key = MakeKey(scene, res);
    out[saved].Selected = IndexOf(scene, selected);
    if (SettingsKey) out[saved].Settings = SettingsKey();   // the scene as loaded
    m_States = std::move(out);
    m_Index = (size_t)saved;
    m_Saved = saved;
    while (m_States.size() > m_Limit) {            // a smaller limit than when written: forget the oldest
        if (m_Index == 0) break;
        m_States.erase(m_States.begin());
        m_Index--;
        m_Saved--;
    }
    return true;
}
