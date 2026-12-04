#include "Runtime/LevelState.h"
#include "Scene/Scene.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/EntityJson.h"
#include "Scene/SceneSerializer.h"
#include "Core/Log.h"
#include "Scene/Terrain.h"
#include <cstring>

namespace Engine {

    using json = nlohmann::json;

    namespace {
        // Where an Animator is in its playback (runtime state the scene file never has): the graph's parameters and
        // each layer's state, phase and fade, or the clip and its time. Only save games and level changes keep it
        // (EntityState below), so scene files, prefab overrides and the undo history don't see it.
        // One state machine level's runtime (a layer's, or a Machine state's inside: "sub", and the machine fading
        // out: "fromSub"); a fade from a held pose (kept only in memory) ends at once when loaded
        json LevelToJson(const AnimGraphLayerState& l, int depth) {
            json jl = { { "state", l.State },{ "phase", l.Phase },{ "time", l.StateTime } };
            if (l.Exited) jl["exited"] = true;
            const bool fading = l.Fade < 1.0f && l.From >= 0 && !l.FromHeld;
            if (fading) {
                jl["from"] = l.From;
                jl["fromPhase"] = l.FromPhase;
                jl["fade"] = l.Fade;
                jl["fadeDuration"] = l.FadeDuration;
                jl["transition"] = l.Transition;
            }
            if (depth < 8) {
                if (!l.Sub.empty()) jl["sub"] = LevelToJson(l.Sub.front(), depth + 1);
                if (fading && !l.FromSub.empty()) jl["fromSub"] = LevelToJson(l.FromSub.front(), depth + 1);
            }
            return jl;
        }
        void LevelFromJson(const json& jl, AnimGraphLayerState& l, int depth) {
            l.State = jl.value("state", -1);
            l.Phase = jl.value("phase", 0.0f);
            l.StateTime = jl.value("time", 0.0f);
            l.Exited = jl.value("exited", false);
            l.From = jl.value("from", -1);
            l.FromPhase = jl.value("fromPhase", 0.0f);
            l.Fade = l.From >= 0 ? jl.value("fade", 1.0f) : 1.0f;
            l.FadeDuration = jl.value("fadeDuration", 0.0f);
            l.Transition = l.From >= 0 ? jl.value("transition", -1) : -1;
            if (depth >= 8) return;
            if (auto s = jl.find("sub"); s != jl.end() && s->is_object()) { l.Sub.resize(1); LevelFromJson(*s, l.Sub.front(), depth + 1); }
            if (auto s = jl.find("fromSub"); s != jl.end() && s->is_object() && l.From >= 0) { l.FromSub.resize(1); LevelFromJson(*s, l.FromSub.front(), depth + 1); }
        }

        json AnimStateToJson(const AnimatorComponent& a) {
            json j;
            if (a.GraphData && !a.GraphLayers.empty()) {
                json params = json::object();
                for (const auto& [name, v] : a.Params) params[name] = v;
                json layers = json::array();
                for (const AnimGraphLayerState& l : a.GraphLayers) layers.push_back(LevelToJson(l, 0));
                j["params"] = params;
                j["layers"] = layers;
            }
            if (!a.ActiveClip.empty()) {
                j["clip"] = a.ActiveClip;
                j["time"] = a.Time;
                if (a.Fade < 1.0f && !a.FadeFrom.empty())
                    j["fadeFrom"] = { { "clip", a.FadeFrom },{ "time", a.FadeFromTime },{ "fade", a.Fade } };
            }
            return j;
        }

        // After ComponentsFromJson made the Animator afresh. A state the graph no longer has is replaced by its entry
        // state on the next update (EvaluateAnimGraph), parameters it gained get their defaults, lost ones are unused.
        void AnimStateFromJson(const json& j, AnimatorComponent& a) {
            if (auto p = j.find("params"); p != j.end() && p->is_object())
                for (const auto& [name, v] : p->items()) if (v.is_number()) a.Params[name] = v.get<float>();
            if (auto ls = j.find("layers"); ls != j.end() && ls->is_array()) {
                a.GraphLayers.assign(ls->size(), AnimGraphLayerState{});
                for (size_t i = 0; i < ls->size(); i++) LevelFromJson((*ls)[i], a.GraphLayers[i], 0);
            }
            if (auto c = j.find("clip"); c != j.end() && c->is_string()) {
                a.ActiveClip = c->get<std::string>();
                a.Time = j.value("time", 0.0f);
                a.Fade = 1.0f;
                a.FadeFrom.clear();
                if (auto f = j.find("fadeFrom"); f != j.end() && f->is_object()) {
                    a.FadeFrom = f->value("clip", std::string());
                    a.FadeFromTime = f->value("time", 0.0f);
                    a.Fade = a.FadeFrom.empty() ? 1.0f : f->value("fade", 1.0f);
                }
            }
        }
    }

    // ---- terrains sculpted at run time: what differs from the terrain file, as base64 bytes
    namespace {
        const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string ToBase64(const void* data, size_t size) {
            const uint8_t* p = static_cast<const uint8_t*>(data);
            std::string out;
            out.reserve((size + 2) / 3 * 4);
            for (size_t i = 0; i < size; i += 3) {
                const uint32_t v = (uint32_t(p[i]) << 16) | (i + 1 < size ? uint32_t(p[i + 1]) << 8 : 0) | (i + 2 < size ? p[i + 2] : 0);
                out += kB64[(v >> 18) & 63];
                out += kB64[(v >> 12) & 63];
                out += i + 1 < size ? kB64[(v >> 6) & 63] : '=';
                out += i + 2 < size ? kB64[v & 63] : '=';
            }
            return out;
        }
        bool FromBase64(const std::string& s, std::vector<uint8_t>& out) {
            out.clear();
            uint32_t v = 0;
            int bits = 0;
            for (char c : s) {
                if (c == '=') break;
                const char* f = std::strchr(kB64, c);
                if (!f || !c) return false;
                v = (v << 6) | uint32_t(f - kB64);
                bits += 6;
                if (bits >= 8) { bits -= 8; out.push_back(uint8_t(v >> bits)); }
            }
            return true;
        }
        // The terrain an entity's file gives (flat when it has none)
        std::shared_ptr<TerrainData> TerrainBase(const TerrainComponent& t, const ResourceRegistry& resources) {
            std::shared_ptr<TerrainData> base;
            if (!t.DataPath.empty() && resources.LoadTerrain) base = resources.LoadTerrain(t.DataPath);
            if (!base) base = std::make_shared<TerrainData>(t.Data ? t.Data->Resolution() : 129u);
            return base;
        }
        json PatchToJson(const TerrainData::Patch& p) {
            json j;
            if (p.Rect.z >= p.Rect.x) {
                j["rect"] = { p.Rect.x, p.Rect.y, p.Rect.z, p.Rect.w };
                j["heights"] = ToBase64(p.Heights.data(), p.Heights.size() * sizeof(float));
                if (!p.Holes.empty()) j["holes"] = ToBase64(p.Holes.data(), p.Holes.size());
            }
            if (p.SplatRect.z >= p.SplatRect.x) {
                j["splatRect"] = { p.SplatRect.x, p.SplatRect.y, p.SplatRect.z, p.SplatRect.w };
                j["splat"] = ToBase64(p.Splat.data(), p.Splat.size());
            }
            return j;
        }
        bool PatchFromJson(const json& j, TerrainData::Patch& p) {
            std::vector<uint8_t> bytes;
            auto rect = [](const json& r) { return glm::ivec4(r.at(0).get<int>(), r.at(1).get<int>(), r.at(2).get<int>(), r.at(3).get<int>()); };
            if (j.contains("rect")) {
                p.Rect = rect(j["rect"]);
                if (!FromBase64(j.value("heights", std::string()), bytes) || bytes.size() % sizeof(float)) return false;
                p.Heights.resize(bytes.size() / sizeof(float));
                std::memcpy(p.Heights.data(), bytes.data(), bytes.size());
                if (j.contains("holes") && !FromBase64(j["holes"].get<std::string>(), p.Holes)) return false;
            }
            if (j.contains("splatRect")) {
                p.SplatRect = rect(j["splatRect"]);
                if (!FromBase64(j.value("splat", std::string()), p.Splat)) return false;
            }
            return true;
        }
    }

    json EntityState(Scene& scene, entt::entity handle, const ResourceRegistry& resources) {
        Entity e(handle, &scene);
        json j;
        j["name"] = e.Get<TagComponent>().Tag;
        j["id"] = scene.GetID(handle);
        if (e.Has<ParentComponent>()) j["parent"] = e.Get<ParentComponent>().Parent;
        j["transform"] = TransformToJson(e.Get<TransformComponent>());
        if (e.Has<PrefabComponent>()) {
            const auto& pc = e.Get<PrefabComponent>();
            j["prefab"] = pc.Path;
            if (pc.Node != 0) j["node"] = pc.Node;
        }
        j.update(ComponentsToJson(e, resources));
        if (const auto* an = scene.Registry().try_get<AnimatorComponent>(handle)) {
            json as = AnimStateToJson(*an);
            if (!as.empty()) j["animState"] = std::move(as);
        }
        // A fallen ragdoll: where its bones lie (bones in world space), so a load puts it back there instead of falling again
        if (const auto* rc = scene.Registry().try_get<RagdollComponent>(handle);
            rc && rc->Active && !rc->PartWorld.empty() && rc->PartWorld.size() == rc->PartNodes.size()) {
            json nodes = json::array(), world = json::array();
            for (size_t i = 0; i < rc->PartWorld.size(); i++) {
                nodes.push_back(rc->PartNodes[i]);
                json m = json::array();
                const float* f = &rc->PartWorld[i][0][0];
                for (int c = 0; c < 16; c++) m.push_back(f[c]);
                world.push_back(std::move(m));
            }
            j["ragdollPose"] = { { "nodes", std::move(nodes) }, { "world", std::move(world) } };
        }
        // A simulated cloth: where its vertices are (world, float32 base64) and the triangles torn out, so a load puts it
        // back as it hung instead of falling from its rest shape again
        if (const auto* cc = scene.Registry().try_get<ClothComponent>(handle); cc && cc->Active && !cc->Pose.empty()) {
            json jc = { { "count", cc->Pose.size() }, { "points", ToBase64(cc->Pose.data(), cc->Pose.size() * sizeof(glm::vec3)) } };
            if (!cc->Torn.empty()) jc["torn"] = cc->Torn;
            j["clothPose"] = std::move(jc);
        }
        // A terrain sculpted or painted at run time (terrain.sculpt): the rectangle that differs from its file
        if (const auto* tc = scene.Registry().try_get<TerrainComponent>(handle); tc && tc->Data) {
            const std::shared_ptr<TerrainData> base = TerrainBase(*tc, resources);
            TerrainData::Patch patch;
            if (base.get() != tc->Data.get() && base->Hash() != tc->Data->Hash()) {
                if (tc->Data->PatchFrom(*base, patch)) { if (!patch.Empty()) j["terrainPatch"] = PatchToJson(patch); }
                else ENGINE_WARN("Saving '{}': its terrain's resolution differs from its file, the changes are not kept", j["name"].get<std::string>());
            }
        }
        return j;
    }

    entt::entity ApplyEntityState(Scene& scene, const json& j, const ResourceRegistry& resources) {
        const uint64_t id = j.at("id").get<uint64_t>();
        const std::string name = j.at("name").get<std::string>();
        entt::entity h = scene.FindByID(id);
        Entity e;
        if (h == entt::null) {
            e = scene.CreateEntity(name);
            e.Add<IDComponent>(IDComponent{ id });
        }
        else {
            e = Entity(h, &scene);
            ClearComponents(e);
            e.Get<TagComponent>().Tag = name;
        }
        if (j.contains("transform")) TransformFromJson(j["transform"], e.Get<TransformComponent>());
        if (j.contains("parent")) e.Add<ParentComponent>(ParentComponent{ j["parent"].get<uint64_t>() });
        else if (e.Has<ParentComponent>()) e.Remove<ParentComponent>();
        if (j.contains("prefab")) e.Add<PrefabComponent>(PrefabComponent{ j["prefab"].get<std::string>(), j.value("node", uint64_t(0)) });
        else if (e.Has<PrefabComponent>()) e.Remove<PrefabComponent>();
        ComponentsFromJson(j, e, resources);
        if (auto as = j.find("animState"); as != j.end() && as->is_object())
            if (auto* an = scene.Registry().try_get<AnimatorComponent>(e.GetHandle())) AnimStateFromJson(*as, *an);
        // A terrain: its file's data plus what was sculpted (the data object it may still have can hold later edits)
        if (auto* tc = scene.Registry().try_get<TerrainComponent>(e.GetHandle()); tc && tc->Data && j.contains("terrain")) {
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)tc->Data->Hash());
            const std::string want = j["terrain"].value("dataHash", std::string());
            if (!want.empty() && want != hex) {
                std::shared_ptr<TerrainData> base = TerrainBase(*tc, resources);
                auto data = std::make_shared<TerrainData>(*base);
                TerrainData::Patch patch;
                if (auto tp = j.find("terrainPatch"); tp != j.end() && tp->is_object())
                    if (!PatchFromJson(*tp, patch) || !data->ApplyPatch(patch))
                        ENGINE_WARN("'{}': the saved terrain changes don't fit its terrain file any more", name);
                tc->Data = std::move(data);
            }
        }
        if (auto cp = j.find("clothPose"); cp != j.end() && cp->is_object())
            if (auto* cc = scene.Registry().try_get<ClothComponent>(e.GetHandle())) {
                std::vector<uint8_t> bytes;
                const size_t count = cp->value("count", size_t(0));
                cc->RestorePose.clear();
                if (FromBase64(cp->value("points", std::string()), bytes) && bytes.size() == count * sizeof(glm::vec3)) {
                    cc->RestorePose.resize(count);
                    std::memcpy(cc->RestorePose.data(), bytes.data(), bytes.size());
                }
                else ENGINE_WARN("'{}': the saved cloth pose doesn't read", name);
                cc->RestoreTorn = cp->value("torn", std::vector<uint32_t>());
            }
        if (auto rp = j.find("ragdollPose"); rp != j.end() && rp->is_object())
            if (auto* rc = scene.Registry().try_get<RagdollComponent>(e.GetHandle()); rc && rc->Active) {
                rc->RestoreNodes.clear();
                rc->RestoreWorld.clear();
                const json& nodes = (*rp)["nodes"];
                const json& world = (*rp)["world"];
                if (nodes.is_array() && world.is_array() && nodes.size() == world.size())
                    for (size_t i = 0; i < nodes.size(); i++) {
                        if (!world[i].is_array() || world[i].size() != 16) { rc->RestoreNodes.clear(); rc->RestoreWorld.clear(); break; }
                        glm::mat4 m;
                        float* f = &m[0][0];
                        for (int c = 0; c < 16; c++) f[c] = world[i][c].get<float>();
                        rc->RestoreNodes.push_back(nodes[i].get<int>());
                        rc->RestoreWorld.push_back(m);
                    }
            }
        return e.GetHandle();
    }

    bool ReadLevelBase(const std::string& path, const ResourceRegistry& resources, PrefabLibrary* prefabs, LevelBase& out) {
        out.clear();
        Scene scratch;
        if (!SceneSerializer(scratch, resources, prefabs).Load(path, nullptr)) return false;
        for (auto h : scratch.Registry().view<TagComponent>())
            out[scratch.GetID(h)] = EntityState(scratch, h, resources).dump();
        return true;
    }

    std::vector<entt::entity> Subtree(Scene& scene, entt::entity e) {
        std::vector<entt::entity> out{ e };
        for (size_t i = 0; i < out.size(); i++)
            for (entt::entity c : scene.GetChildren(out[i])) out.push_back(c);
        return out;
    }

    json DiffLevel(Scene& scene, const LevelBase& base, const ResourceRegistry& resources,
        const std::unordered_set<uint64_t>& exclude) {
        auto& reg = scene.Registry();

        // Absent: transient entities, excluded ones, and everything under either
        std::unordered_set<entt::entity> absent;
        for (auto h : reg.view<TagComponent>()) {
            if (absent.contains(h)) continue;
            if (reg.any_of<TransientComponent, StreamedComponent>(h) || exclude.contains(scene.GetID(h)))   // streams keep their own
                for (entt::entity x : Subtree(scene, h)) absent.insert(x);
        }

        json entities = json::array(), removed = json::array();
        std::unordered_set<uint64_t> present;
        for (auto h : reg.view<TagComponent>()) {
            if (absent.contains(h)) continue;
            const uint64_t id = scene.GetID(h);
            present.insert(id);
            json state = EntityState(scene, h, resources);
            auto it = base.find(id);
            if (it == base.end() || it->second != state.dump()) entities.push_back(std::move(state));
        }
        for (const auto& [id, text] : base)
            if (!present.contains(id)) removed.push_back(id);
        return { { "entities", std::move(entities) }, { "removed", std::move(removed) } };
    }

    void ApplyLevelDiff(Scene& scene, const json& diff, const ResourceRegistry& resources) {
        // Changed and added entities first (they may move children away from a removed parent),
        // then the removals (DestroyEntity takes whatever is still below them)
        if (auto it = diff.find("entities"); it != diff.end())
            for (const json& j : *it) ApplyEntityState(scene, j, resources);
        if (auto it = diff.find("removed"); it != diff.end())
            for (const json& id : *it) {
                const entt::entity h = scene.FindByID(id.get<uint64_t>());
                if (h != entt::null) scene.DestroyEntity(Entity(h, &scene));
            }
    }

} // namespace Engine
