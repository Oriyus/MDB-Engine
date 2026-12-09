#include "Scene/Prefab.h"
#include "Core/Mounts.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scene/EntityJson.h"
#include "Scene/SceneSerializer.h"
#include "Core/Log.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <unordered_map>
#include <unordered_set>

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace Engine {

    // ---------------------------------------------------------------- overrides as JSON
    json DiffComponents(const json& prefab, const json& instance) {
        json out = json::object();
        for (auto it = instance.begin(); it != instance.end(); ++it) {
            if (!prefab.contains(it.key())) { out[it.key()] = it.value(); continue; }   // added
            const json& base = prefab[it.key()];
            if (!it.value().is_object() || !base.is_object()) {
                if (it.value() != base) out[it.key()] = it.value();
                continue;
            }
            json fields = json::object();
            for (auto f = it.value().begin(); f != it.value().end(); ++f)
                if (!base.contains(f.key()) || base[f.key()] != f.value()) fields[f.key()] = f.value();
            if (!fields.empty()) out[it.key()] = std::move(fields);
        }
        for (auto it = prefab.begin(); it != prefab.end(); ++it)
            if (!instance.contains(it.key())) out[it.key()] = nullptr;                    // removed
        return out;
    }

    json MergeOverrides(const json& prefab, const json& overrides) {
        json out = prefab;
        if (!overrides.is_object()) return out;
        for (auto it = overrides.begin(); it != overrides.end(); ++it) {
            if (it.value().is_null()) { out.erase(it.key()); continue; }
            if (!out.contains(it.key()) || !it.value().is_object() || !out[it.key()].is_object()) {
                out[it.key()] = it.value();
                continue;
            }
            for (auto f = it.value().begin(); f != it.value().end(); ++f) out[it.key()][f.key()] = f.value();
        }
        return out;
    }

    namespace {

        uint64_t NodeOf(Entity e) { return e.Has<PrefabComponent>() ? e.Get<PrefabComponent>().Node : 0; }

        bool LinkedTo(Entity e, const std::string& path) {
            return e.IsValid() && e.Has<PrefabComponent>() && e.Get<PrefabComponent>().Path == path;
        }

        // The node with this key under (and including) `node`; key 0 is the root
        const json* FindNode(const json& node, uint64_t key) {
            if (key == 0) return &node;
            if (!node.contains("children")) return nullptr;
            for (const auto& c : node["children"]) {
                if (c.value("key", uint64_t(0)) == key) return &c;
                if (const json* found = FindNode(c, key)) return found;
            }
            return nullptr;
        }

        void CollectKeys(const json& node, std::vector<uint64_t>& out) {
            if (!node.contains("children")) return;
            for (const auto& c : node["children"]) {
                out.push_back(c.value("key", uint64_t(0)));
                CollectKeys(c, out);
            }
        }

        // An instance's linked parts: the root and every descendant linked to the same prefab
        void CollectParts(Scene& scene, entt::entity h, const std::string& path, std::vector<entt::entity>& out) {
            if (LinkedTo(Entity(h, &scene), path)) out.push_back(h);
            for (auto c : scene.GetChildren(h)) CollectParts(scene, c, path, out);
        }

        // The key a nested prefab's node gets in the prefab that nests it: the reference's own key for the inner
        // root, else a mix of both (splitmix64), never 0. The same every time, so links in scene files stay valid.
        uint64_t ComposeKey(uint64_t ref, uint64_t inner) {
            if (inner == 0) return ref;
            uint64_t x = ref * 0x9E3779B97F4A7C15ull ^ inner;
            x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull;
            x ^= x >> 27; x *= 0x94D049BB133111EBull;
            x ^= x >> 31;
            return x ? x : 1;
        }

        // The node of an expanded reference (ref key) that came from the inner node `inner`
        json* FindNested(json& node, uint64_t ref, uint64_t inner) {
            if (node.contains("nested") && node["nested"].value("ref", uint64_t(0)) == ref &&
                node["nested"].value("inner", uint64_t(0)) == inner) return &node;
            if (node.contains("children"))
                for (auto& c : node["children"]) if (json* f = FindNested(c, ref, inner)) return f;
            return nullptr;
        }

    } // namespace

    struct PrefabLibrary::Impl {
        std::string AssetDir;
        ResourceRegistry Resources;

        struct Cached {
            json File;                             // the whole prefab file, nested references expanded, normalised
            fs::file_time_type Time{};
            std::vector<std::pair<std::string, fs::file_time_type>> Deps;   // every prefab file it nests, at any depth
        };
        std::unordered_map<std::string, Cached> Cache;
        std::unordered_set<std::string> Warned;    // report a broken prefab once, not every frame
        std::vector<std::string> Resolving;        // the files being expanded (a prefab that nests itself is an error)

        bool DepsCurrent(const Cached& c) {
            for (const auto& [p, t] : c.Deps) {
                std::error_code ec;
                const auto now = fs::last_write_time(fs::u8path(Mounts::File(AssetDir, p)), ec);
                if (ec || now != t) return false;
            }
            return true;
        }

        bool DependsOn(const std::string& path, const std::string& dep) {
            const json* p = Get(path);
            if (!p) return false;
            auto it = Cache.find(path);
            if (it == Cache.end()) return false;
            for (const auto& d : it->second.Deps) if (d.first == dep) return true;
            return false;
        }

        // Children that are references to other prefabs become those prefabs' trees (see Prefab.h); recursive
        void Expand(json& node, std::vector<std::pair<std::string, fs::file_time_type>>& deps) {
            if (!node.contains("children") || !node["children"].is_array()) return;
            for (auto& c : node["children"]) {
                if (c.contains("prefab") && c["prefab"].is_string()) c = ExpandRef(c, deps);
                else Expand(c, deps);
            }
        }

        json ExpandRef(const json& ref, std::vector<std::pair<std::string, fs::file_time_type>>& deps) {
            const std::string inner = ref["prefab"].get<std::string>();
            const uint64_t refKey = ref.value("key", uint64_t(0));
            const json* tree = Get(inner);
            if (!tree) {
                // Kept as an empty node that remembers the reference, so saving writes it back unchanged
                ENGINE_WARN("Prefab {} is nested but can't be read: an empty part stands in", inner);
                json n = { { "key", refKey }, { "name", ref.value("name", fs::path(inner).stem().string()) },
                           { "components", json::object() },
                           { "nested", { { "prefab", inner }, { "ref", refKey }, { "inner", 0 }, { "missing", true }, { "source", ref } } } };
                if (ref.contains("transform")) n["transform"] = ref["transform"];
                return n;
            }
            {
                std::error_code ec;
                deps.emplace_back(inner, fs::last_write_time(fs::u8path(Mounts::File(AssetDir, inner)), ec));
                if (auto it = Cache.find(inner); it != Cache.end())
                    deps.insert(deps.end(), it->second.Deps.begin(), it->second.Deps.end());
            }
            json out = *tree;
            const json nodes = ref.contains("nodes") && ref["nodes"].is_object() ? ref["nodes"] : json::object();
            std::unordered_set<uint64_t> removed;
            if (ref.contains("removed") && ref["removed"].is_array())
                for (const auto& k : ref["removed"]) if (k.is_number_unsigned()) removed.insert(k.get<uint64_t>());

            std::function<void(json&, uint64_t)> walk = [&](json& n, uint64_t ik) {
                const std::string id = std::to_string(ik);
                if (nodes.contains(id) && nodes[id].is_object()) {
                    const json& o = nodes[id];
                    if (o.contains("components")) n["components"] = MergeOverrides(n["components"], o["components"]);
                    if (o.contains("name")) n["name"] = o["name"];
                    if (ik != 0 && o.contains("transform")) n["transform"] = o["transform"];
                }
                n["nested"] = { { "prefab", inner }, { "ref", refKey }, { "inner", ik } };
                if (ik != 0) n["key"] = ComposeKey(refKey, ik);
                if (n.contains("children")) {
                    json kept = json::array();
                    for (auto& ch : n["children"]) {
                        const uint64_t ck = ch.value("key", uint64_t(0));
                        if (removed.count(ck)) continue;
                        walk(ch, ck);
                        kept.push_back(std::move(ch));
                    }
                    n["children"] = std::move(kept);
                }
            };
            walk(out, 0);
            out.erase("version");
            out["key"] = refKey;
            if (ref.contains("name")) out["name"] = ref["name"];
            if (ref.contains("transform")) out["transform"] = ref["transform"];

            // Nodes this prefab added under parts of the nested one (ordinary nodes of this file)
            if (ref.contains("added") && ref["added"].is_array())
                for (const auto& a : ref["added"]) {
                    if (!a.contains("node") || !a["node"].is_object()) continue;
                    json node = a["node"];
                    if (!node.contains("components")) node["components"] = json::object();
                    if (node.contains("prefab") && node["prefab"].is_string()) node = ExpandRef(node, deps);
                    else Expand(node, deps);
                    json* target = FindNested(out, refKey, a.value("parent", uint64_t(0)));
                    if (!target) target = &out;
                    if (!target->contains("children")) (*target)["children"] = json::array();
                    (*target)["children"].push_back(std::move(node));
                }
            return out;
        }

        // Canonical form: every node's components and transform go through a scratch entity and
        // back. A hand-edited "0.2" becomes the float the engine actually stores, so parts compare
        // equal to it and overrides only list real differences.
        void Normalise(json& node, Scene& scratch) {
            Entity probe = scratch.CreateEntity(node.value("name", std::string("Prefab part")));   // named: older looks become files named after it
            ComponentsFromJson(node["components"], probe, Resources);
            node["components"] = ComponentsToJson(probe, Resources);
            if (node.contains("transform")) {
                TransformComponent t;
                TransformFromJson(node["transform"], t);
                node["transform"] = TransformToJson(t);
            }
            scratch.DestroyEntity(probe);
            if (node.contains("children"))
                for (auto& c : node["children"]) {
                    if (!c.contains("components")) c["components"] = json::object();
                    Normalise(c, scratch);
                }
        }

        // The parsed prefab, re-read if the file changed. Null if missing or malformed.
        const json* Get(const std::string& path) {
            std::error_code ec;
            const fs::path full = fs::u8path(Mounts::File(AssetDir, path));
            const auto time = fs::last_write_time(full, ec);
            if (ec) {
                if (Warned.insert(path).second) ENGINE_WARN("Prefab not found: {}", path);
                Cache.erase(path);
                return nullptr;
            }
            auto it = Cache.find(path);
            if (it != Cache.end() && it->second.Time == time && DepsCurrent(it->second)) return &it->second.File;

            if (std::find(Resolving.begin(), Resolving.end(), path) != Resolving.end()) {
                if (Warned.insert(path + "#loop").second) ENGINE_ERROR("Prefab {} nests itself (through other prefabs): that part is left empty", path);
                return nullptr;
            }
            Resolving.push_back(path);
            try {
                std::ifstream in(full);
                json j;
                in >> j;
                if (!j.contains("components") || !j["components"].is_object())
                    throw std::runtime_error("no \"components\" object");
                std::vector<std::pair<std::string, fs::file_time_type>> deps;
                Expand(j, deps);
                Scene scratch;
                Normalise(j, scratch);
                Warned.erase(path);
                Resolving.pop_back();
                return &(Cache[path] = Cached{ std::move(j), time, std::move(deps) }).File;
            }
            catch (const std::exception& ex) {
                Resolving.pop_back();
                if (Warned.insert(path).second) ENGINE_ERROR("Prefab {} is malformed: {}", path, ex.what());
                Cache.erase(path);
                return nullptr;
            }
        }

        const json* Node(const std::string& path, uint64_t key) {
            const json* p = Get(path);
            return p ? FindNode(*p, key) : nullptr;
        }

        bool Write(const std::string& path, const json& j) {
            std::error_code ec;
            const fs::path full = fs::path(AssetDir) / path;      // (writes go into the project, never a mod)
            fs::create_directories(full.parent_path(), ec);
            std::ofstream out(full);
            if (!out) { ENGINE_ERROR("Could not write prefab: {}", full.string()); return false; }
            out << j.dump(2);
            out.close();
            Cache.erase(path);                     // re-read (and re-timestamp) on next use
            for (auto it = Cache.begin(); it != Cache.end();) {   // and every prefab that nests it
                bool dep = false;
                for (const auto& d : it->second.Deps) dep = dep || d.first == path;
                it = dep ? Cache.erase(it) : std::next(it);
            }
            Warned.erase(path);
            return true;
        }

        // A part = its node's components with the part's overrides laid on top
        bool Fill(Entity e, const std::string& path, uint64_t key, const json& overrides, bool takeTransform) {
            const json* n = Node(path, key);
            if (!n) return false;
            try {
                const json merged = MergeOverrides((*n)["components"], overrides);
                ClearComponents(e);
                ComponentsFromJson(merged, e, Resources);
                if (takeTransform && key != 0 && n->contains("transform"))
                    TransformFromJson((*n)["transform"], e.Get<TransformComponent>());
            }
            catch (const std::exception& ex) {
                ENGINE_ERROR("Prefab {} (or an instance's overrides) has a bad component: {}", path, ex.what());
                return false;
            }
            e.Add<PrefabComponent>(PrefabComponent{ path, key });
            return true;
        }

        json OverridesOf(Entity e) {
            if (!e.Has<PrefabComponent>()) return json::object();
            const auto& pc = e.Get<PrefabComponent>();
            const json* n = Node(pc.Path, pc.Node);
            if (!n) return json::object();
            return DiffComponents((*n)["components"], ComponentsToJson(e, Resources));
        }

        bool TransformOverridden(Entity e) {
            if (!e.Has<PrefabComponent>() || e.Get<PrefabComponent>().Node == 0) return false;   // roots are placed freely
            const auto& pc = e.Get<PrefabComponent>();
            const json* n = Node(pc.Path, pc.Node);
            if (!n || !n->contains("transform")) return false;
            return TransformToJson(e.Get<TransformComponent>()) != (*n)["transform"];
        }

        // A new entity (and its subtree) for a node, under `parent`
        Entity Build(Scene& scene, const std::string& path, const json& node, uint64_t key, entt::entity parent) {
            Entity e = scene.CreateEntity(node.value("name", fs::path(path).stem().string()));
            if (parent != entt::null) e.Add<ParentComponent>(ParentComponent{ scene.GetID(parent) });
            if (node.contains("transform")) {
                try { TransformFromJson(node["transform"], e.Get<TransformComponent>()); }
                catch (const std::exception&) {}   // keep the default transform
            }
            if (!Fill(e, path, key, json::object(), false)) { scene.DestroyEntity(e); return {}; }
            const json children = node.contains("children") ? node["children"] : json::array();   // copy: Fill may re-read
            for (const auto& c : children) Build(scene, path, c, c.value("key", uint64_t(0)), e.GetHandle());
            return e;
        }

        // The prefab tree for an entity and its descendants. Parts already linked to this prefab
        // keep their node keys, so Apply doesn't break other instances' links.
        // The "nested" note of a part's node (empty if it isn't from a nested prefab)
        json NestedMeta(Entity e) {
            if (!e.Has<PrefabComponent>()) return json();
            const auto& pc = e.Get<PrefabComponent>();
            const json* n = Node(pc.Path, pc.Node);
            return n && n->contains("nested") ? (*n)["nested"] : json();
        }

        // A nested reference for the subtree at h: an instance of another prefab (`inner`) inside the prefab being
        // written. Its parts are compared with the inner prefab's nodes; what differs becomes the reference's
        // overrides, entities that are no part of it become "added" nodes, and inner nodes it lacks "removed".
        // isPart(entity) -> the inner node key, or nothing.
        json BuildRef(Scene& scene, entt::entity h, const std::string& path, const std::string& inner, uint64_t refKey,
            const std::function<std::optional<uint64_t>(Entity)>& isPart, std::unordered_map<entt::entity, uint64_t>& keys) {
            Entity e(h, &scene);
            const json* tp = Get(inner);
            const json tree = tp ? *tp : json();
            json ref = { { "key", refKey }, { "name", e.Get<TagComponent>().Tag }, { "prefab", inner },
                         { "transform", TransformToJson(e.Get<TransformComponent>()) } };
            json nodes = json::object(), added = json::array();
            std::unordered_set<uint64_t> present{ 0 };
            auto record = [&](Entity part, uint64_t ik, const json& n) {
                json o = json::object();
                json diff = DiffComponents(n["components"], ComponentsToJson(part, Resources));
                if (!diff.empty()) o["components"] = std::move(diff);
                if (ik != 0) {
                    const json t = TransformToJson(part.Get<TransformComponent>());
                    if (!n.contains("transform") || t != n["transform"]) o["transform"] = t;
                    if (part.Get<TagComponent>().Tag != n.value("name", std::string())) o["name"] = part.Get<TagComponent>().Tag;
                }
                if (!o.empty()) nodes[std::to_string(ik)] = std::move(o);
            };
            record(e, 0, tree);
            keys[h] = refKey;
            std::function<void(entt::entity, uint64_t)> visit = [&](entt::entity ch, uint64_t parentInner) {
                Entity c(ch, &scene);
                const std::optional<uint64_t> ik = isPart(c);
                const json* n = ik ? FindNode(tree, *ik) : nullptr;
                if (!n || present.count(*ik)) {               // not a part of it (or its node is gone): an added node
                    added.push_back({ { "parent", parentInner }, { "node", BuildNode(scene, ch, path, false, keys) } });
                    return;
                }
                present.insert(*ik);
                record(c, *ik, *n);
                keys[ch] = ComposeKey(refKey, *ik);
                for (auto g : scene.GetChildren(ch)) visit(g, *ik);
            };
            for (auto ch : scene.GetChildren(h)) visit(ch, 0);
            std::vector<uint64_t> all;
            CollectKeys(tree, all);
            json removed = json::array();
            for (auto k : all) if (!present.count(k)) removed.push_back(k);
            if (!nodes.empty()) ref["nodes"] = std::move(nodes);
            if (!removed.empty()) ref["removed"] = std::move(removed);
            if (!added.empty()) ref["added"] = std::move(added);
            return ref;
        }

        json BuildNode(Scene& scene, entt::entity h, const std::string& path, bool isRoot,
            std::unordered_map<entt::entity, uint64_t>& keys) {
            Entity e(h, &scene);
            if (!isRoot && e.Has<PrefabComponent>()) {
                const auto pc = e.Get<PrefabComponent>();
                const json meta = NestedMeta(e);
                // The root of a nested reference (in this prefab, or in the one an instance being saved as a new prefab came
                // from): written as that reference again
                if (meta.is_object() && meta.value("inner", uint64_t(1)) == 0 &&
                    meta.value("prefab", std::string()) != path && !DependsOn(meta.value("prefab", std::string()), path)) {   // (not a loop)
                    const uint64_t refKey = meta.value("ref", pc.Node);
                    if (meta.value("missing", false)) {      // its file can't be read: the reference as it was
                        keys[h] = refKey;
                        return meta["source"];
                    }
                    return BuildRef(scene, h, path, meta["prefab"].get<std::string>(), refKey, [&](Entity c) -> std::optional<uint64_t> {
                        if (!LinkedTo(c, pc.Path)) return std::nullopt;
                        const json m = NestedMeta(c);
                        if (!m.is_object() || m.value("ref", uint64_t(0)) != refKey) return std::nullopt;
                        return m.value("inner", uint64_t(0));
                    }, keys);
                }
                // The root of an instance of another prefab: nested, as a new reference
                if (pc.Path != path && pc.Node == 0 && Get(pc.Path)) {
                    if (DependsOn(pc.Path, path)) {         // it nests the prefab being written: a loop
                        ENGINE_WARN("{} nests {}, so it can't be nested in it: its parts are copied in", pc.Path, path);
                        goto plain;
                    }
                    const std::string inner = pc.Path;
                    return BuildRef(scene, h, path, inner, Scene::NewID(), [&](Entity c) -> std::optional<uint64_t> {
                        if (!LinkedTo(c, inner) || NodeOf(c) == 0) return std::nullopt;   // node 0: another instance
                        return NodeOf(c);
                    }, keys);
                }
            }
        plain:
            TransformComponent t = e.Get<TransformComponent>();
            if (isRoot) t.Position = glm::vec3(0.0f);                // instances are placed freely
            json n = { { "name", e.Get<TagComponent>().Tag }, { "transform", TransformToJson(t) },
                       { "components", ComponentsToJson(e, Resources) } };
            if (!isRoot) {
                const uint64_t key = (LinkedTo(e, path) && NodeOf(e) != 0) ? NodeOf(e) : Scene::NewID();
                n["key"] = key;
                keys[h] = key;
            }
            json children = json::array();
            for (auto c : scene.GetChildren(h)) children.push_back(BuildNode(scene, c, path, false, keys));
            if (!children.empty()) n["children"] = std::move(children);
            return n;
        }
    };

    PrefabLibrary::PrefabLibrary(std::string assetDir, const ResourceRegistry& resources)
        : m_Impl(std::make_unique<Impl>()) {
        m_Impl->AssetDir = std::move(assetDir);
        m_Impl->Resources = resources;
    }

    PrefabLibrary::~PrefabLibrary() = default;

    std::string PrefabLibrary::Resolve(const std::string& name) {
        if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) return name;
        if (fs::path(name).extension() == ".json") return "Prefabs/" + name;
        return "Prefabs/" + name + ".json";
    }

    bool PrefabLibrary::Exists(const std::string& path) const {
        std::error_code ec;
        return fs::exists(fs::u8path(Mounts::File(m_Impl->AssetDir, path)), ec);
    }

    std::vector<std::string> PrefabLibrary::List() const {
        std::vector<std::string> out;
        std::error_code ec;
        for (const auto& f : fs::directory_iterator(fs::path(m_Impl->AssetDir) / "Prefabs", ec))
            if (f.path().extension() == ".json") out.push_back("Prefabs/" + f.path().filename().string());
        std::sort(out.begin(), out.end());
        return out;
    }

    bool PrefabLibrary::CanLoad(const std::string& path) { return m_Impl->Get(path) != nullptr; }
    bool PrefabLibrary::HasNode(const std::string& path, uint64_t node) { return m_Impl->Node(path, node) != nullptr; }

    Entity PrefabLibrary::Instantiate(Scene& scene, const std::string& path) {
        const json* p = m_Impl->Get(path);
        if (!p) return {};
        const json root = *p;                      // a copy: building may re-read the cache
        Entity e = m_Impl->Build(scene, path, root, 0, entt::null);
        if (e) e.Get<TransformComponent>().Position = glm::vec3(0.0f);
        return e;
    }

    bool PrefabLibrary::ApplyPrefabTo(Entity e, const std::string& path, uint64_t node, const json& overrides,
        bool takeNodeTransform) {
        return m_Impl->Fill(e, path, node, overrides, takeNodeTransform);
    }

    std::vector<uint64_t> PrefabLibrary::MissingNodes(Scene& scene, Entity root) {
        std::vector<uint64_t> missing;
        if (!root.Has<PrefabComponent>()) return missing;
        const std::string path = root.Get<PrefabComponent>().Path;
        const json* p = m_Impl->Get(path);
        if (!p) return missing;
        std::vector<entt::entity> parts;
        CollectParts(scene, root.GetHandle(), path, parts);
        std::unordered_set<uint64_t> have;
        for (auto h : parts) have.insert(NodeOf(Entity(h, &scene)));
        std::vector<uint64_t> all;
        CollectKeys(*p, all);
        for (auto k : all) if (!have.count(k)) missing.push_back(k);
        return missing;
    }

    void PrefabLibrary::SyncInstance(Scene& scene, Entity root, const std::vector<uint64_t>& skip) {
        if (!root.Has<PrefabComponent>() || root.Get<PrefabComponent>().Node != 0) return;
        const std::string path = root.Get<PrefabComponent>().Path;
        const json* p = m_Impl->Get(path);
        if (!p) return;
        const json tree = *p;

        std::vector<entt::entity> parts;
        CollectParts(scene, root.GetHandle(), path, parts);
        std::unordered_map<uint64_t, entt::entity> byNode;
        for (auto h : parts) byNode[NodeOf(Entity(h, &scene))] = h;

        // Parts whose node the prefab no longer has: keep them, as plain entities
        for (auto h : parts) {
            Entity e(h, &scene);
            if (NodeOf(e) != 0 && !FindNode(tree, NodeOf(e))) {
                ENGINE_INFO("'{}' is no longer part of prefab {}: kept as a plain entity", e.Get<TagComponent>().Tag, path);
                e.Remove<PrefabComponent>();
            }
        }

        // Nodes the instance lacks: build them under the right parent part
        const std::unordered_set<uint64_t> skipped(skip.begin(), skip.end());
        std::function<void(const json&, entt::entity)> walk = [&](const json& node, entt::entity parent) {
            if (!node.contains("children")) return;
            for (const auto& c : node["children"]) {
                const uint64_t key = c.value("key", uint64_t(0));
                if (auto it = byNode.find(key); it != byNode.end()) walk(c, it->second);
                else if (!skipped.count(key)) m_Impl->Build(scene, path, c, key, parent);
            }
        };
        walk(tree, root.GetHandle());
    }

    bool PrefabLibrary::Save(Entity e, const std::string& path) {
        Scene& scene = *e.GetScene();
        std::unordered_map<entt::entity, uint64_t> keys;
        json j = m_Impl->BuildNode(scene, e.GetHandle(), path, true, keys);
        j["version"] = 2;
        if (!m_Impl->Write(path, j)) return false;

        // Link the whole group to the file
        e.Add<PrefabComponent>(PrefabComponent{ path, 0 });
        for (auto& [h, key] : keys) {
            Entity part(h, &scene);
            part.Add<PrefabComponent>(PrefabComponent{ path, key });
        }
        ENGINE_INFO("Saved prefab {} ({} entities)", path, keys.size() + 1);
        return true;
    }

    Entity PrefabLibrary::InstanceRoot(Entity part) {
        if (!part.IsValid() || !part.Has<PrefabComponent>()) return {};
        Scene& scene = *part.GetScene();
        const std::string path = part.Get<PrefabComponent>().Path;
        Entity e = part;
        int guard = 0;
        while (NodeOf(e) != 0 && guard++ < 256) {
            const entt::entity p = scene.GetParent(e.GetHandle());
            if (p == entt::null || !LinkedTo(Entity(p, &scene), path)) return {};   // a stray part: no root
            e = Entity(p, &scene);
        }
        return NodeOf(e) == 0 ? e : Entity{};
    }

    // Every instance root (of `only` and of every prefab nesting it, or of any prefab when empty): each part's
    // overrides and whether it was moved, plus the child nodes it deleted, all measured against the prefab as it is
    json PrefabLibrary::RememberInstances(Scene& scene, const std::string& only) {
        json list = json::array();
        std::vector<entt::entity> roots;
        for (auto [h, pc] : scene.Registry().view<PrefabComponent>().each())
            if (pc.Node == 0 && (only.empty() || pc.Path == only || m_Impl->DependsOn(pc.Path, only))) roots.push_back(h);
        for (auto h : roots) {
            Entity root(h, &scene);
            const std::string path = root.Get<PrefabComponent>().Path;
            json o = { { "root", scene.GetID(h) }, { "path", path }, { "missing", MissingNodes(scene, root) }, { "parts", json::array() } };
            std::vector<entt::entity> parts;
            CollectParts(scene, h, path, parts);
            for (auto ph : parts) {
                Entity pe(ph, &scene);
                o["parts"].push_back({ { "id", scene.GetID(ph) }, { "node", NodeOf(pe) }, { "overrides", m_Impl->OverridesOf(pe) },
                                       { "keep", m_Impl->TransformOverridden(pe) } });
            }
            list.push_back(std::move(o));
        }
        return { { "instances", std::move(list) } };
    }

    int PrefabLibrary::RefreshInstances(Scene& scene, const json& memo, const std::vector<std::string>& changed) {
        if (!memo.contains("instances") || changed.empty()) return 0;
        int count = 0;
        for (const auto& o : memo["instances"]) {
            const std::string path = o.value("path", std::string());
            bool hit = false;
            for (const auto& c : changed) if (path == c || m_Impl->DependsOn(path, c)) { hit = true; break; }
            if (!hit) continue;
            const entt::entity rh = scene.FindByID(o.value("root", uint64_t(0)));
            if (rh == entt::null || !scene.Registry().all_of<PrefabComponent>(rh)) continue;
            for (const auto& pt : o["parts"]) {
                const entt::entity ph = scene.FindByID(pt.value("id", uint64_t(0)));
                if (ph == entt::null || !scene.Registry().all_of<PrefabComponent>(ph)) continue;
                const uint64_t node = pt.value("node", uint64_t(0));
                // (a part whose node is gone is unlinked by SyncInstance below)
                if (m_Impl->Node(path, node)) m_Impl->Fill(Entity(ph, &scene), path, node, pt["overrides"], !pt.value("keep", false));
            }
            SyncInstance(scene, Entity(rh, &scene), o.value("missing", std::vector<uint64_t>()));
            count++;
        }
        return count;
    }

    int PrefabLibrary::Apply(Scene& scene, Entity part) {
        Entity root = InstanceRoot(part);
        if (!root) { ENGINE_WARN("Apply: this entity's instance has no root"); return -1; }
        const std::string path = root.Get<PrefabComponent>().Path;

        // Every other instance (of this prefab, and of every prefab that nests it), measured against the old prefab
        json memo = RememberInstances(scene, path);
        const uint64_t self = scene.GetID(root.GetHandle());
        auto& list = memo["instances"];
        for (size_t i = 0; i < list.size(); i++)
            if (list[i].value("root", uint64_t(0)) == self) { list.erase(i); break; }

        if (!Save(root, path)) return -1;
        const int n = RefreshInstances(scene, memo, { path });
        ENGINE_INFO("Applied to prefab {}: {} other instance(s) updated", path, n);
        return n;
    }

    bool PrefabLibrary::Revert(Entity part) {
        if (!part.Has<PrefabComponent>()) return false;
        const auto pc = part.Get<PrefabComponent>();
        return m_Impl->Fill(part, pc.Path, pc.Node, json::object(), true);
    }

    bool PrefabLibrary::IsModified(Entity part) {
        if (!part.Has<PrefabComponent>()) return false;
        const auto& pc = part.Get<PrefabComponent>();
        if (!m_Impl->Node(pc.Path, pc.Node)) return true;
        return !m_Impl->OverridesOf(part).empty() || m_Impl->TransformOverridden(part);
    }

    bool PrefabLibrary::TransformOverridden(Entity part) { return m_Impl->TransformOverridden(part); }

    json PrefabLibrary::NestedInfo(Entity part) {
        json m = m_Impl->NestedMeta(part);
        if (m.is_object()) { m.erase("source"); m.erase("missing"); }
        return m;
    }

    bool PrefabLibrary::DependsOn(const std::string& path, const std::string& nested) { return m_Impl->DependsOn(path, nested); }

    json PrefabLibrary::GetOverrides(Entity part) { return m_Impl->OverridesOf(part); }

    std::vector<std::string> PrefabLibrary::ListOverrides(Entity part) {
        std::vector<std::string> out;
        if (!part.Has<PrefabComponent>()) return out;
        const auto& pc = part.Get<PrefabComponent>();
        const json* n = m_Impl->Node(pc.Path, pc.Node);
        if (!n) return out;
        if (m_Impl->TransformOverridden(part)) out.push_back("transform");
        const json overrides = m_Impl->OverridesOf(part);
        for (auto it = overrides.begin(); it != overrides.end(); ++it) {
            if (it.value().is_null()) out.push_back("-" + it.key());
            else if (!(*n)["components"].contains(it.key())) out.push_back("+" + it.key());
            else for (auto f = it.value().begin(); f != it.value().end(); ++f) out.push_back(it.key() + "." + f.key());
        }
        return out;
    }

    bool PrefabLibrary::RevertOverride(Entity part, const std::string& item) {
        if (!part.Has<PrefabComponent>() || item.empty()) return false;
        const auto pc = part.Get<PrefabComponent>();
        if (item == "transform") {
            const json* n = m_Impl->Node(pc.Path, pc.Node);
            if (!n || pc.Node == 0 || !n->contains("transform")) return false;
            TransformFromJson((*n)["transform"], part.Get<TransformComponent>());
            return true;
        }
        json overrides = m_Impl->OverridesOf(part);
        if (item[0] == '-' || item[0] == '+') {
            overrides.erase(item.substr(1));
        }
        else {
            const size_t dot = item.find('.');
            if (dot == std::string::npos) return false;
            const std::string comp = item.substr(0, dot), field = item.substr(dot + 1);
            if (!overrides.contains(comp) || !overrides[comp].is_object()) return false;
            overrides[comp].erase(field);
            if (overrides[comp].empty()) overrides.erase(comp);
        }
        return m_Impl->Fill(part, pc.Path, pc.Node, overrides, false);
    }

} // namespace Engine
