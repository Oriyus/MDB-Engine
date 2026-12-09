#include "Runtime/LevelStreaming.h"
#include "Core/Mounts.h"
#include "Runtime/LevelState.h"
#include "Runtime/AssetPrefetch.h"
#include "Runtime/ResourceLibrary.h"
#include "Scene/Scene.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/SceneSerializer.h"
#include "Scripting/ScriptEngine.h"
#include "Core/Log.h"
#include <algorithm>
#include <filesystem>
#include <unordered_set>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace Engine {

    namespace {
        // A streamed entity's id: stable for (stream, id in the file), never 0
        uint64_t MixID(uint64_t stream, uint64_t id) {
            uint64_t z = stream ^ (id + 0x9E3779B97F4A7C15ull + (stream << 6) + (stream >> 2));
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            z ^= z >> 31;
            return z ? z : 1;
        }
    }

    LevelStreamer::LevelStreamer(Scene& scene, const std::string& assetDir, const ResourceRegistry& resources, PrefabLibrary* prefabs)
        : m_Scene(scene), m_AssetDir(assetDir), m_Resources(resources), m_Prefabs(prefabs) {}

    void LevelStreamer::Reset() {
        for (auto& [id, s] : m_Slots)
            if (s.State == StreamState::Loading && !s.File.empty()) AssetPrefetch::Release(s.File);
        m_Slots.clear();
        m_Viewer = 0;
    }

    std::vector<uint64_t> LevelStreamer::Streams() const {
        std::vector<uint64_t> out;
        for (auto [e, ls, id] : m_Scene.Registry().view<LevelStreamComponent, IDComponent>().each()) out.push_back(id.ID);
        return out;
    }

    bool LevelStreamer::ViewerPosition(glm::vec3& out) const {
        auto& reg = m_Scene.Registry();
        entt::entity v = m_Viewer ? m_Scene.FindByID(m_Viewer) : entt::null;
        if (v == entt::null) {
            for (auto [e, c] : reg.view<CameraComponent>().each()) {
                if (v == entt::null) v = e;
                if (c.Primary) { v = e; break; }
            }
        }
        if (v == entt::null) return false;
        out = glm::vec3(m_Scene.GetWorldMatrix(v)[3]);
        return true;
    }

    float LevelStreamer::DistanceTo(uint64_t streamId, const glm::vec3& viewer) const {
        const entt::entity e = m_Scene.FindByID(streamId);
        if (e == entt::null) return -1.0f;
        const auto* ls = m_Scene.Registry().try_get<LevelStreamComponent>(e);
        if (!ls) return -1.0f;
        // Nearest point of the stream's box (its local space, centred on the entity; the entity's scale applies)
        const glm::mat4 world = m_Scene.GetWorldMatrix(e);
        const glm::vec3 local = glm::vec3(glm::inverse(world) * glm::vec4(viewer, 1.0f));
        const glm::vec3 half = glm::max(ls->Size * 0.5f, glm::vec3(0.0f));
        const glm::vec3 nearest = glm::clamp(local, -half, half);
        return glm::length(glm::vec3(world * glm::vec4(nearest, 1.0f)) - viewer);
    }

    float LevelStreamer::Distance(uint64_t streamId) const {
        glm::vec3 v;
        return ViewerPosition(v) ? DistanceTo(streamId, v) : -1.0f;
    }

    StreamState LevelStreamer::State(uint64_t streamId) const {
        auto it = m_Slots.find(streamId);
        return it == m_Slots.end() ? StreamState::Unloaded : it->second.State;
    }

    float LevelStreamer::Progress(uint64_t streamId) const {
        auto it = m_Slots.find(streamId);
        if (it == m_Slots.end() || it->second.State == StreamState::Unloaded) return 0.0f;
        if (it->second.State == StreamState::Loaded) return 1.0f;
        return std::max(AssetPrefetch::Progress(it->second.File), 0.0f);
    }

    int LevelStreamer::EntityCount(uint64_t streamId) const {
        int n = 0;
        for (auto [e, s] : m_Scene.Registry().view<StreamedComponent>().each()) n += s.Stream == streamId ? 1 : 0;
        return n;
    }

    void LevelStreamer::Emit(const char* name, uint64_t streamId, int count) {
        if (!OnEvent) return;
        const entt::entity e = m_Scene.FindByID(streamId);
        const auto* ls = e != entt::null ? m_Scene.Registry().try_get<LevelStreamComponent>(e) : nullptr;
        OnEvent(name, { { "stream", { { "$entity", streamId } } }, { "scene", ls ? ls->Scene : std::string() }, { "entities", count } });
    }

    bool LevelStreamer::Load(uint64_t streamId, bool now) {
        const entt::entity e = m_Scene.FindByID(streamId);
        if (e == entt::null) return false;
        const auto* ls = m_Scene.Registry().try_get<LevelStreamComponent>(e);
        if (!ls || ls->Scene.empty()) return false;
        Slot& slot = m_Slots[streamId];
        if (slot.State == StreamState::Loaded) return true;
        if (slot.State == StreamState::Unloaded) {
            slot.File = Mounts::File(m_AssetDir, ls->Scene);
            if (!fs::exists(fs::u8path(slot.File))) {
                ENGINE_ERROR("Level stream '{}': there is no {}", m_Scene.Registry().get<TagComponent>(e).Tag, ls->Scene);
                m_Slots.erase(streamId);
                return false;
            }
            slot.State = StreamState::Loading;
            slot.WaitedFrames = 0;
            if (AssetPrefetch::Enabled()) AssetPrefetch::StartStream(slot.File, AssetPrefetch::SourcesFrom(m_Resources));
        }
        if (now) return Build(streamId, slot);
        return true;
    }

    // Build a stream's entities: from its memory if it was unloaded before, else from the file (through a scratch scene,
    // so the file's prefab instances and settings resolve as a level load would)
    bool LevelStreamer::Build(uint64_t streamId, Slot& slot) {
        const entt::entity streamEntity = m_Scene.FindByID(streamId);
        if (streamEntity == entt::null) { m_Slots.erase(streamId); return false; }
        auto& reg = m_Scene.Registry();
        int count = 0;
        if (!slot.States.is_null()) {
            try {
                for (const json& st : slot.States) {
                    const entt::entity x = ApplyEntityState(m_Scene, st, m_Resources);
                    reg.emplace_or_replace<StreamedComponent>(x, StreamedComponent{ streamId });
                    count++;
                }
            }
            catch (const std::exception& ex) {
                ENGINE_ERROR("Level stream: a remembered entity is malformed ({})", ex.what());
            }
            if (m_Scripts && slot.Scripts.is_object() && !slot.Scripts.empty()) m_Scripts->AddScriptRestore(slot.Scripts);
            if (!slot.File.empty()) AssetPrefetch::Release(slot.File);    // nothing to take from it
        }
        else {
            Scene scratch;
            if (!SceneSerializer(scratch, m_Resources, m_Prefabs).Load(slot.File, nullptr)) {
                ENGINE_ERROR("Level stream: could not load {}", slot.File);
                slot.State = StreamState::Unloaded;
                return false;
            }
            auto& sreg = scratch.Registry();
            // Parents before children, so CreateFromSnapshot finds them
            std::vector<entt::entity> order;
            for (auto h : sreg.view<TagComponent>())
                if (!sreg.all_of<ParentComponent>(h) || scratch.FindByID(sreg.get<ParentComponent>(h).Parent) == entt::null)
                    for (entt::entity x : Subtree(scratch, h)) order.push_back(x);
            std::vector<EntitySnapshot> copies;
            copies.reserve(order.size());
            for (entt::entity h : order) copies.push_back(scratch.CaptureEntity(h));
            std::unordered_set<uint64_t> fileIds;
            for (const auto& s : copies) fileIds.insert(s.ID);
            auto remap = [&](uint64_t id) { return fileIds.contains(id) ? MixID(streamId, id) : id; };
            for (auto& s : copies) {
                s.ID = MixID(streamId, s.ID);
                if (s.Parent && fileIds.contains(s.Parent->Parent)) s.Parent->Parent = MixID(streamId, s.Parent->Parent);
                else s.Parent = ParentComponent{ streamId };          // the file's roots hang under the stream entity
                if (s.Joint && s.Joint->ConnectedID) s.Joint->ConnectedID = remap(s.Joint->ConnectedID);
                if (s.Vehicle) for (auto& w : s.Vehicle->Wheels) if (w.Visual) w.Visual = remap(w.Visual);
            }
            for (const auto& s : copies) {
                if (m_Scene.FindByID(s.ID) != entt::null) continue;   // already there (a save restored it)
                const entt::entity x = m_Scene.CreateFromSnapshot(s);
                reg.emplace_or_replace<StreamedComponent>(x, StreamedComponent{ streamId });
                count++;
            }
        }
        slot.State = StreamState::Loaded;
        slot.File.clear();
        slot.States = nullptr;
        slot.Scripts = nullptr;
        ENGINE_INFO("Level stream '{}': {} entities in", reg.get<TagComponent>(streamEntity).Tag, count);
        Emit("stream_loaded", streamId, count);
        return true;
    }

    bool LevelStreamer::Unload(uint64_t streamId) {
        auto it = m_Slots.find(streamId);
        if (it == m_Slots.end()) return false;
        Slot& slot = it->second;
        if (slot.State == StreamState::Loading) {        // never built: just stop reading
            if (!slot.File.empty()) AssetPrefetch::Release(slot.File);
            slot.File.clear();
            slot.State = StreamState::Unloaded;
            return true;
        }
        if (slot.State != StreamState::Loaded) return false;
        auto& reg = m_Scene.Registry();
        // Its entities, parents first (a streamed entity under another streamed one comes after it)
        std::vector<entt::entity> roots;
        for (auto [e, s] : reg.view<StreamedComponent>().each()) {
            if (s.Stream != streamId) continue;
            const entt::entity p = m_Scene.GetParent(e);
            const auto* ps = p != entt::null ? reg.try_get<StreamedComponent>(p) : nullptr;
            if (!ps || ps->Stream != streamId) roots.push_back(e);
        }
        json states = json::array();
        std::unordered_set<uint64_t> uids;
        std::vector<entt::entity> all;
        for (entt::entity r : roots)
            for (entt::entity x : Subtree(m_Scene, r)) {
                const auto* s = reg.try_get<StreamedComponent>(x);
                if (!s || s->Stream != streamId || reg.all_of<TransientComponent>(x)) continue;
                states.push_back(EntityState(m_Scene, x, m_Resources));
                uids.insert(m_Scene.GetID(x));
                all.push_back(x);
            }
        slot.States = std::move(states);
        slot.Scripts = m_Scripts ? m_Scripts->CaptureState([&](uint64_t uid) { return uids.contains(uid); }, true)["scripts"] : json::object();
        const int count = (int)all.size();
        for (entt::entity r : roots) {   // through the scripts when running (on_destroy; never while they iterate)
            if (!reg.valid(r)) continue;
            reg.remove<StreamedComponent>(r);           // already out as far as the stream is concerned
            for (entt::entity x : Subtree(m_Scene, r)) reg.remove<StreamedComponent>(x);
            if (m_Scripts) m_Scripts->DestroyLater(r); else m_Scene.DestroyEntity(Entity(r, &m_Scene));
        }
        slot.State = StreamState::Unloaded;
        const entt::entity se = m_Scene.FindByID(streamId);
        ENGINE_INFO("Level stream '{}': {} entities out", se != entt::null ? reg.get<TagComponent>(se).Tag : std::string("?"), count);
        Emit("stream_unloaded", streamId, count);
        return true;
    }

    void LevelStreamer::Update() {
        auto& reg = m_Scene.Registry();
        // Streams whose entity went away: forget them (their entities stay as they are)
        for (auto it = m_Slots.begin(); it != m_Slots.end();) {
            if (m_Scene.FindByID(it->first) == entt::null || !reg.all_of<LevelStreamComponent>(m_Scene.FindByID(it->first))) {
                if (it->second.State == StreamState::Loading && !it->second.File.empty()) AssetPrefetch::Release(it->second.File);
                it = m_Slots.erase(it);
            }
            else ++it;
        }
        glm::vec3 viewer;
        const bool haveViewer = ViewerPosition(viewer);
        std::vector<std::pair<uint64_t, bool>> todo;   // id, load (else unload)
        for (auto [e, ls, id] : reg.view<LevelStreamComponent, IDComponent>().each()) {
            if (!ls.Auto || !haveViewer) continue;
            const float d = DistanceTo(id.ID, viewer);
            const StreamState st = State(id.ID);
            if (st == StreamState::Unloaded && d <= ls.LoadDistance) todo.push_back({ id.ID, true });
            else if (st != StreamState::Unloaded && d > std::max(ls.UnloadDistance, ls.LoadDistance)) todo.push_back({ id.ID, false });
        }
        for (auto [id, load] : todo) { if (load) Load(id, false); else Unload(id); }
        // Loads whose files are read: build them (one a frame, so two finishing together don't stall one frame twice)
        for (auto& [id, slot] : m_Slots) {
            if (slot.State != StreamState::Loading) continue;
            slot.WaitedFrames++;
            const float p = slot.File.empty() ? -1.0f : AssetPrefetch::Progress(slot.File);
            if (p < 0.0f || AssetPrefetch::Ready(slot.File) || !slot.States.is_null()) { Build(id, slot); break; }
        }
    }

    json LevelStreamer::Capture() {
        json out = json::object();
        auto& reg = m_Scene.Registry();
        for (auto& [id, slot] : m_Slots) {
            if (slot.State == StreamState::Loaded) {
                json states = json::array();
                for (auto [e, s] : reg.view<StreamedComponent>().each())
                    if (s.Stream == id && !reg.all_of<TransientComponent>(e)) states.push_back(EntityState(m_Scene, e, m_Resources));
                // parents before children
                std::unordered_set<uint64_t> placed;
                json ordered = json::array();
                for (size_t guard = 0; ordered.size() < states.size() && guard <= states.size(); guard++)
                    for (auto& st : states) {
                        const uint64_t sid = st.value("id", (uint64_t)0);
                        if (placed.contains(sid)) continue;
                        const uint64_t parent = st.value("parent", (uint64_t)0);
                        bool parentStreamed = false;
                        for (auto& o : states) if (o.value("id", (uint64_t)0) == parent) { parentStreamed = true; break; }
                        if (parentStreamed && !placed.contains(parent)) continue;
                        placed.insert(sid);
                        ordered.push_back(st);
                    }
                out[std::to_string(id)] = { { "loaded", true }, { "states", ordered } };
            }
            else if (!slot.States.is_null())
                out[std::to_string(id)] = { { "loaded", false }, { "states", slot.States }, { "scripts", slot.Scripts } };
        }
        return out;
    }

    void LevelStreamer::Restore(const json& streams) {
        Reset();
        if (!streams.is_object()) return;
        auto events = std::move(OnEvent);            // scripts haven't started: no stream_loaded for what was there already
        OnEvent = nullptr;
        for (auto it = streams.begin(); it != streams.end(); ++it) {
            uint64_t id = 0;
            try { id = std::stoull(it.key()); } catch (...) { continue; }
            Slot slot;
            slot.States = it->value("states", json());
            slot.Scripts = it->value("scripts", json::object());
            const bool loaded = it->value("loaded", false);
            auto& stored = m_Slots[id] = std::move(slot);
            if (loaded) {
                stored.Scripts = json::object();         // in the level's own script capture
                stored.State = StreamState::Loading;
                Build(id, stored);
            }
        }
        OnEvent = std::move(events);
    }

} // namespace Engine
