#include "Runtime/Replay.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace Engine {

    using json = nlohmann::json;

    float Replay::Length() const {
        double t = 0.0;
        for (const ReplayFrame& f : Frames) t += f.Single ? 1.0 / 60.0 : f.Dt;
        return (float)t;
    }

    namespace {
        uint32_t PadButtons(const GamepadState& p) {
            uint32_t b = 0;
            for (int i = 0; i < Pad::ButtonCount; i++) if (p.Buttons[i]) b |= 1u << i;
            return b;
        }
        int PtrFlags(const RawInput& r) { return (r.PtrInside ? 1 : 0) | (r.PtrDown ? 2 : 0) | (r.PtrRight ? 4 : 0); }
        std::string Hex(uint64_t v) { char b[17]; std::snprintf(b, sizeof(b), "%016llx", (unsigned long long)v); return b; }
    }

    json Replay::ToJson() const {
        json frames = json::array();
        RawInput prev;
        for (const ReplayFrame& f : Frames) {
            const RawInput& r = f.In;
            json c = json::object();
            if (r.Keys != prev.Keys) c["k"] = r.Keys;
            if (r.Mouse != prev.Mouse) c["m"] = r.Mouse;
            if (r.PtrX != prev.PtrX || r.PtrY != prev.PtrY || r.Wheel != prev.Wheel || PtrFlags(r) != PtrFlags(prev))
                c["p"] = json::array({ r.PtrX, r.PtrY, r.Wheel, PtrFlags(r) });
            if (r.MouseDX != 0.0f || r.MouseDY != 0.0f) c["d"] = json::array({ r.MouseDX, r.MouseDY });
            if (r.Pad.Connected != prev.Pad.Connected || r.Pad.Name != prev.Pad.Name || r.Pad.Buttons != prev.Pad.Buttons ||
                r.Pad.Axes != prev.Pad.Axes)
                c["g"] = { { "c", r.Pad.Connected }, { "n", r.Pad.Name }, { "b", PadButtons(r.Pad) }, { "a", r.Pad.Axes } };
            if (!r.Text.empty()) {
                json t = json::array();
                for (const TextEvent& e : r.Text) t.push_back(json::array({ e.Char, e.Key, e.Mods }));
                c["t"] = t;
            }
            if (r.Aspect != prev.Aspect) c["a"] = r.Aspect;
            if (f.Single) c["s"] = 1;
            json fr = json::array({ f.Dt });
            if (!c.empty()) fr.push_back(std::move(c));
            frames.push_back(std::move(fr));
            prev = r;
        }
        json checks = json::array();
        for (uint64_t h : Checks) checks.push_back(Hex(h));
        return { { "format", "mdb-replay" }, { "version", kVersion }, { "name", Name }, { "created", Created }, { "level", Level },
                 { "seed", Seed }, { "length", Length() }, { "playTime", PlayTime }, { "entry", Entry }, { "visited", Visited },
                 { "meta", Meta }, { "frames", frames }, { "checks", checks }, { "levels", LevelFrames } };
    }

    bool Replay::FromJson(const json& j, std::string& error) {
        if (!j.is_object() || j.value("format", std::string()) != "mdb-replay") { error = "not a replay file"; return false; }
        if (j.value("version", 0) > kVersion) { error = "made by a newer version of the engine"; return false; }
        try {
            Name = j.value("name", std::string());
            Created = j.value("created", std::string());
            Level = j.value("level", std::string());
            Seed = j.value("seed", 0u);
            PlayTime = j.value("playTime", 0.0f);
            Entry = j.value("entry", json());
            Visited = j.value("visited", json::object());
            Meta = j.value("meta", json::object());
            if (!Entry.is_object()) { error = "the replay has no starting state"; return false; }
            Frames.clear();
            RawInput cur;
            for (const json& fr : j.at("frames")) {
                ReplayFrame f;
                f.Dt = fr.at(0).get<float>();
                cur.MouseDX = cur.MouseDY = 0.0f;
                cur.Text.clear();
                if (fr.size() > 1) {
                    const json& c = fr[1];
                    if (auto it = c.find("k"); it != c.end()) cur.Keys = it->get<std::vector<uint16_t>>();
                    if (auto it = c.find("m"); it != c.end()) cur.Mouse = it->get<uint32_t>();
                    if (auto it = c.find("p"); it != c.end()) {
                        cur.PtrX = (*it)[0]; cur.PtrY = (*it)[1]; cur.Wheel = (*it)[2];
                        const int fl = (*it)[3];
                        cur.PtrInside = fl & 1; cur.PtrDown = fl & 2; cur.PtrRight = fl & 4;
                    }
                    if (auto it = c.find("d"); it != c.end()) { cur.MouseDX = (*it)[0]; cur.MouseDY = (*it)[1]; }
                    if (auto it = c.find("g"); it != c.end()) {
                        cur.Pad.Connected = it->value("c", false);
                        cur.Pad.Name = it->value("n", std::string());
                        const uint32_t b = it->value("b", 0u);
                        for (int i = 0; i < Pad::ButtonCount; i++) cur.Pad.Buttons[i] = (b >> i) & 1u;
                        const json& a = (*it)["a"];
                        for (int i = 0; i < Pad::AxisCount && i < (int)a.size(); i++) cur.Pad.Axes[i] = a[i];
                    }
                    if (auto it = c.find("t"); it != c.end())
                        for (const json& e : *it) cur.Text.push_back(TextEvent{ e[0].get<uint32_t>(), e[1].get<int>(), e[2].get<int>() });
                    if (auto it = c.find("a"); it != c.end()) cur.Aspect = *it;
                    f.Single = c.value("s", 0) != 0;
                }
                f.In = cur;
                Frames.push_back(std::move(f));
            }
            Checks.clear();
            for (const json& h : j.value("checks", json::array())) Checks.push_back(std::stoull(h.get<std::string>(), nullptr, 16));
            LevelFrames = j.value("levels", std::vector<int>());
        }
        catch (const std::exception& ex) { error = std::string("a broken replay file: ") + ex.what(); return false; }
        return true;
    }

    uint64_t ReplayStateHash(Scene& scene) {
        auto& reg = scene.Registry();
        std::vector<std::pair<uint64_t, const TransformComponent*>> all;
        for (auto [e, id, t] : reg.view<IDComponent, TransformComponent>().each()) {
            if (reg.all_of<TransientComponent>(e)) continue;
            all.emplace_back(id.ID, &t);
        }
        std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        uint64_t h = 1469598103934665603ull;            // FNV-1a over the ids and the transforms' bytes
        auto mix = [&h](const void* p, size_t n) {
            const unsigned char* c = (const unsigned char*)p;
            for (size_t i = 0; i < n; i++) { h ^= c[i]; h *= 1099511628211ull; }
        };
        for (const auto& [id, t] : all) {
            mix(&id, sizeof(id));
            mix(&t->Position, sizeof(t->Position));
            mix(&t->Rotation, sizeof(t->Rotation));
            mix(&t->Scale, sizeof(t->Scale));
        }
        return h;
    }

} // namespace Engine
