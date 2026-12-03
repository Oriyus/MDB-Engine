#include "Runtime/Sequence.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Animation/AnimGraph.h"
#include "Core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace Engine {

    namespace {
        const char* kKinds[] = { "transform", "camera", "animation", "audio", "event", "visibility", "sequence" };
        const char* kEases[] = { "linear", "smooth", "step", "in", "out", "bezier" };
        const char* kValues[] = { "position", "rotation", "scale", "fov" };

        double R(float v) { return std::round((double)v * 1e4) / 1e4; }   // clean numbers in files (no float noise)
        json Vec(const glm::vec3& v) { return json::array({ R(v.x), R(v.y), R(v.z) }); }
        glm::vec3 Vec(const json& j, const glm::vec3& def) {
            if (!j.is_array() || j.size() != 3) return def;
            return { j[0].get<float>(), j[1].get<float>(), j[2].get<float>() };
        }

        void SetHidden(Scene& scene, entt::entity e, bool hidden) {
            auto& reg = scene.Registry();
            std::vector<entt::entity> todo{ e };
            for (size_t i = 0; i < todo.size(); i++) {
                if (auto* mr = reg.try_get<MeshRendererComponent>(todo[i])) mr->Hidden = hidden;
                for (entt::entity c : scene.GetChildren(todo[i])) todo.push_back(c);
            }
        }

        void ApplyAnimationKey(Scene& scene, entt::entity e, const SeqKey& k) {
            auto* an = scene.Registry().try_get<AnimatorComponent>(e);
            if (!an || k.Text.empty()) return;
            if (an->GraphData) {
                if (!AnimGraphPlayState(*an, 0, k.Text, k.Blend))
                    ENGINE_WARN("Sequence: no state \"{}\" in the animation graph of {}", k.Text, scene.Registry().get<TagComponent>(e).Tag);
                return;
            }
            an->BlendTime = std::max(k.Blend, 0.0f);
            an->Clip = k.Text;
            an->Speed = k.Value;
            an->Loop = k.Flag;
            an->Playing = true;
        }

        void ApplyPose(Scene& scene, entt::entity e, const SeqPose& p) {
            auto& t = scene.Registry().get<TransformComponent>(e);
            t.Position = p.Position;
            t.Rotation = Scene::EulerFromQuat(p.Rotation);
            t.Scale = p.Scale;
            if (p.Fov > 0.0f)
                if (auto* c = scene.Registry().try_get<CameraComponent>(e)) c->FOV = p.Fov;
        }

    }

    const char* SeqTrackKindName(SeqTrackKind kind) { return kKinds[(int)kind]; }
    bool SeqTrackKindFromName(const std::string& name, SeqTrackKind& out) {
        for (int i = 0; i < kSeqKinds; i++) if (name == kKinds[i]) { out = (SeqTrackKind)i; return true; }
        return false;
    }
    const char* SeqEaseName(SeqEase ease) { return kEases[(int)ease]; }
    bool SeqEaseFromName(const std::string& name, SeqEase& out) {
        for (int i = 0; i < kSeqEases; i++) if (name == kEases[i]) { out = (SeqEase)i; return true; }
        return false;
    }
    const char* SeqValueName(SeqValue v) { return kValues[(int)v]; }
    float SeqEaseCurve(SeqEase e, float s) {
        switch (e) {
        case SeqEase::Step:   return 0.0f;
        case SeqEase::Smooth: return s * s * (3.0f - 2.0f * s);
        case SeqEase::In:     return s * s;
        case SeqEase::Out:    return 1.0f - (1.0f - s) * (1.0f - s);
        case SeqEase::Bezier: return SeqBezier(glm::vec4(0.42f, 0.0f, 0.58f, 1.0f), s);
        default:              return s;
        }
    }
    float SeqBezier(const glm::vec4& h, float s) {
        s = std::clamp(s, 0.0f, 1.0f);
        const float x1 = std::clamp(h.x, 0.0f, 1.0f), x2 = std::clamp(h.z, 0.0f, 1.0f);   // x must rise: time only goes on
        auto bez = [](float a, float b, float u) { const float v = 1.0f - u; return 3.0f * v * v * u * a + 3.0f * v * u * u * b + u * u * u; };
        auto dbez = [](float a, float b, float u) { const float v = 1.0f - u; return 3.0f * v * v * a + 6.0f * v * u * (b - a) + 3.0f * u * u * (1.0f - b); };
        float u = s;                                       // Newton on x(u) = s, then bisection if it strays
        for (int i = 0; i < 6; i++) {
            const float d = dbez(x1, x2, u);
            if (std::fabs(d) < 1e-6f) break;
            u = std::clamp(u - (bez(x1, x2, u) - s) / d, 0.0f, 1.0f);
        }
        if (std::fabs(bez(x1, x2, u) - s) > 1e-4f) {
            float lo = 0.0f, hi = 1.0f;
            for (int i = 0; i < 30; i++) { u = 0.5f * (lo + hi); (bez(x1, x2, u) < s ? lo : hi) = u; }
        }
        return bez(h.y, h.w, u);
    }
    float SeqSubTime(const SeqKey& k, float t, float L) {
        float local = k.Start + std::max(t - k.Time, 0.0f) * std::max(k.Value, 0.0f);
        if (k.Flag && L > 1e-4f) { local = std::fmod(local, L); if (local < 0.0f) local += L; }
        else local = std::clamp(local, 0.0f, std::max(L, 0.0f));
        return local;
    }
    SeqResolve SeqSubResolve(const SeqResolve& outside, const json& bindings) {
        if (!bindings.is_object() || bindings.empty()) return outside;
        return [outside, bindings](const std::string& name) -> entt::entity {
            auto it = bindings.find(name);
            return outside(it != bindings.end() && it->is_string() ? it->get<std::string>() : name);
        };
    }

    bool SeqTrackHasTarget(SeqTrackKind k) {
        return k == SeqTrackKind::Transform || k == SeqTrackKind::Animation || k == SeqTrackKind::Visibility;
    }

    void SeqTrack::Sort() {
        std::stable_sort(Keys.begin(), Keys.end(), [](const SeqKey& a, const SeqKey& b) { return a.Time < b.Time; });
    }

    std::string SeqTrack::Label() const {
        if (!Name.empty()) return Name;
        std::string k = SeqTrackKindName(Kind);
        k[0] = (char)std::toupper((unsigned char)k[0]);
        return SeqTrackHasTarget(Kind) ? k + ": " + (Target.empty() ? "(none)" : Target) : k;
    }

    void Sequence::Sort() { for (auto& t : Tracks) t.Sort(); }

    // ---- files

    bool SequenceFromJson(const json& j, Sequence& out, std::string* error) {
        try {
            if (!j.is_object()) throw std::runtime_error("not an object");
            Sequence s;
            s.Length = std::max(j.value("length", 5.0f), 0.0f);
            if (j.contains("tracks")) {
                if (!j["tracks"].is_array()) throw std::runtime_error("\"tracks\" is not a list");
                for (const auto& jt : j["tracks"]) {
                    SeqTrack t;
                    if (!SeqTrackKindFromName(jt.value("kind", std::string("transform")), t.Kind))
                        throw std::runtime_error("unknown track kind \"" + jt.value("kind", std::string()) + "\"");
                    t.Target = jt.value("target", std::string());
                    t.Name = jt.value("name", std::string());
                    t.Spline = jt.value("spline", true);
                    t.Muted = jt.value("muted", false);
                    if (jt.contains("keys") && jt["keys"].is_array())
                        for (const auto& jk : jt["keys"]) {
                            SeqKey k;
                            k.Time = std::max(jk.value("t", 0.0f), 0.0f);
                            switch (t.Kind) {
                            case SeqTrackKind::Transform: {
                                k.Position = Vec(jk.value("position", json()), glm::vec3(0.0f));
                                k.Rotation = Vec(jk.value("rotation", json()), glm::vec3(0.0f));
                                k.Scale = Vec(jk.value("scale", json()), glm::vec3(1.0f));
                                k.Fov = jk.value("fov", 0.0f);
                                if (!SeqEaseFromName(jk.value("ease", std::string("smooth")), k.Ease)) k.Ease = SeqEase::Smooth;
                                if (jk.contains("eases") && jk["eases"].is_object())
                                    for (int v = 0; v < kSeqValues; v++) {
                                        SeqEase e;
                                        if (jk["eases"].contains(kValues[v]) && jk["eases"][kValues[v]].is_string() &&
                                            SeqEaseFromName(jk["eases"][kValues[v]].get<std::string>(), e)) k.Eases[v] = (int8_t)e;
                                    }
                                if (jk.contains("bezier") && jk["bezier"].is_array() && jk["bezier"].size() == 4)
                                    for (int c = 0; c < 4; c++) k.Bezier[c] = jk["bezier"][c].get<float>();
                                break;
                            }
                            case SeqTrackKind::Camera: k.Text = jk.value("camera", std::string()); break;
                            case SeqTrackKind::Animation:
                                k.Text = jk.value("clip", std::string());
                                k.Blend = jk.value("blend", 0.2f);
                                k.Value = jk.value("speed", 1.0f);
                                k.Flag = jk.value("loop", true);
                                break;
                            case SeqTrackKind::Audio:
                                k.Text = jk.value("sound", std::string());
                                k.Value = jk.value("volume", 1.0f);
                                k.Bus = jk.value("bus", std::string("sfx"));
                                k.At = jk.value("at", std::string());
                                break;
                            case SeqTrackKind::Event:
                                k.Text = jk.value("event", std::string());
                                if (jk.contains("data") && jk["data"].is_object()) k.Data = jk["data"];
                                break;
                            case SeqTrackKind::Visibility: k.Flag = jk.value("visible", true); break;
                            case SeqTrackKind::Sub:
                                k.Text = jk.value("sequence", std::string());
                                k.Start = std::max(jk.value("start", 0.0f), 0.0f);
                                k.Value = std::max(jk.value("speed", 1.0f), 0.0f);
                                k.Flag = jk.value("loop", false);
                                if (jk.contains("bindings") && jk["bindings"].is_object()) k.Data = jk["bindings"];
                                break;
                            }
                            t.Keys.push_back(std::move(k));
                        }
                    s.Tracks.push_back(std::move(t));
                }
            }
            s.Sort();
            out = std::move(s);
            return true;
        }
        catch (const std::exception& ex) {
            if (error) *error = ex.what();
            return false;
        }
    }

    json SequenceToJson(const Sequence& s) {
        json tracks = json::array();
        for (const auto& t : s.Tracks) {
            json jt = { { "kind", SeqTrackKindName(t.Kind) } };
            if (SeqTrackHasTarget(t.Kind)) jt["target"] = t.Target;
            if (!t.Name.empty()) jt["name"] = t.Name;
            if (t.Kind == SeqTrackKind::Transform && !t.Spline) jt["spline"] = false;
            if (t.Muted) jt["muted"] = true;
            json keys = json::array();
            for (const auto& k : t.Keys) {
                json jk = { { "t", R(k.Time) } };
                switch (t.Kind) {
                case SeqTrackKind::Transform:
                    jk["position"] = Vec(k.Position);
                    jk["rotation"] = Vec(k.Rotation);
                    if (k.Scale != glm::vec3(1.0f)) jk["scale"] = Vec(k.Scale);
                    if (k.Fov > 0.0f) jk["fov"] = R(k.Fov);
                    if (k.Ease != SeqEase::Smooth) jk["ease"] = SeqEaseName(k.Ease);
                    for (int v = 0; v < kSeqValues; v++)
                        if (k.Eases[v] >= 0 && (SeqEase)k.Eases[v] != k.Ease) jk["eases"][kValues[v]] = SeqEaseName((SeqEase)k.Eases[v]);
                    {
                        bool bez = k.Ease == SeqEase::Bezier;
                        for (int v = 0; v < kSeqValues; v++) bez = bez || k.EaseOf((SeqValue)v) == SeqEase::Bezier;
                        if (bez) jk["bezier"] = json::array({ R(k.Bezier.x), R(k.Bezier.y), R(k.Bezier.z), R(k.Bezier.w) });
                    }
                    break;
                case SeqTrackKind::Camera: jk["camera"] = k.Text; break;
                case SeqTrackKind::Animation:
                    jk["clip"] = k.Text;
                    if (k.Blend != 0.2f) jk["blend"] = R(k.Blend);
                    if (k.Value != 1.0f) jk["speed"] = R(k.Value);
                    if (!k.Flag) jk["loop"] = false;
                    break;
                case SeqTrackKind::Audio:
                    jk["sound"] = k.Text;
                    if (k.Value != 1.0f) jk["volume"] = R(k.Value);
                    if (k.Bus != "sfx") jk["bus"] = k.Bus;
                    if (!k.At.empty()) jk["at"] = k.At;
                    break;
                case SeqTrackKind::Event:
                    jk["event"] = k.Text;
                    if (k.Data.is_object() && !k.Data.empty()) jk["data"] = k.Data;
                    break;
                case SeqTrackKind::Visibility: jk["visible"] = k.Flag; break;
                case SeqTrackKind::Sub:
                    jk["sequence"] = k.Text;
                    if (k.Start != 0.0f) jk["start"] = R(k.Start);
                    if (k.Value != 1.0f) jk["speed"] = R(k.Value);
                    if (k.Flag) jk["loop"] = true;
                    if (k.Data.is_object() && !k.Data.empty()) jk["bindings"] = k.Data;
                    break;
                }
                keys.push_back(std::move(jk));
            }
            jt["keys"] = std::move(keys);
            tracks.push_back(std::move(jt));
        }
        return { { "version", 1 }, { "length", R(s.Length) }, { "tracks", std::move(tracks) } };
    }

    bool LoadSequenceFile(const std::string& fullPath, Sequence& out, std::string* error) {
        std::ifstream in(fullPath);
        if (!in) { if (error) *error = "can't open " + fullPath; return false; }
        json j;
        try { in >> j; }
        catch (const std::exception& ex) { if (error) *error = ex.what(); return false; }
        return SequenceFromJson(j, out, error);
    }

    bool SaveSequenceFile(const std::string& fullPath, const Sequence& s) {
        std::error_code ec;
        fs::create_directories(fs::path(fullPath).parent_path(), ec);
        const std::string tmp = fullPath + ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary);
            if (!out) return false;
            out << SequenceToJson(s).dump(2);
            if (!out) return false;
        }
        fs::rename(tmp, fullPath, ec);
        if (ec) { fs::remove(tmp, ec); return false; }
        return true;
    }

    // ---- sampling

    int KeyAtOrBefore(const SeqTrack& track, float t) {
        int found = -1;
        for (int i = 0; i < (int)track.Keys.size(); i++) {
            if (track.Keys[i].Time <= t + 1e-6f) found = i;
            else break;
        }
        return found;
    }

    bool SampleTransformTrack(const SeqTrack& track, float t, SeqPose& out) {
        const auto& K = track.Keys;
        if (K.empty()) return false;
        auto pose = [](const SeqKey& k) {
            SeqPose p;
            p.Position = k.Position;
            p.Rotation = glm::quat(glm::radians(k.Rotation));
            p.Scale = k.Scale;
            p.Fov = k.Fov;
            return p;
        };
        if (t <= K.front().Time || K.size() == 1) { out = pose(K.front()); return true; }
        if (t >= K.back().Time) { out = pose(K.back()); return true; }
        size_t i = 0;
        while (i + 1 < K.size() && K[i + 1].Time <= t) i++;
        const SeqKey& a = K[i];
        const SeqKey& b = K[i + 1];
        const float d = std::max(b.Time - a.Time, 1e-6f);
        const float u = std::clamp((t - a.Time) / d, 0.0f, 1.0f);
        // each value goes on with its own ease (the key's, unless it has one of its own)
        const float s = a.Curve(SeqValue::Position, u);
        const float sr = a.Curve(SeqValue::Rotation, u), ss = a.Curve(SeqValue::Scale, u), sf = a.Curve(SeqValue::Fov, u);

        if (track.Spline && K.size() > 2 && a.EaseOf(SeqValue::Position) != SeqEase::Step) {
            // Hermite with Catmull-Rom tangents that follow the keys' times (one-sided at the ends)
            auto tangent = [&](size_t k) -> glm::vec3 {
                if (k == 0) return (K[1].Position - K[0].Position) / std::max(K[1].Time - K[0].Time, 1e-6f);
                if (k + 1 == K.size()) return (K[k].Position - K[k - 1].Position) / std::max(K[k].Time - K[k - 1].Time, 1e-6f);
                return (K[k + 1].Position - K[k - 1].Position) / std::max(K[k + 1].Time - K[k - 1].Time, 1e-6f);
            };
            const glm::vec3 m0 = tangent(i) * d, m1 = tangent(i + 1) * d;
            const float s2 = s * s, s3 = s2 * s;
            out.Position = (2 * s3 - 3 * s2 + 1) * a.Position + (s3 - 2 * s2 + s) * m0 + (-2 * s3 + 3 * s2) * b.Position + (s3 - s2) * m1;
        }
        else out.Position = glm::mix(a.Position, b.Position, s);

        glm::quat qa = glm::quat(glm::radians(a.Rotation)), qb = glm::quat(glm::radians(b.Rotation));
        if (glm::dot(qa, qb) < 0.0f) qb = -qb;
        out.Rotation = glm::normalize(glm::slerp(qa, qb, sr));
        out.Scale = glm::mix(a.Scale, b.Scale, ss);
        out.Fov = (a.Fov > 0.0f && b.Fov > 0.0f) ? glm::mix(a.Fov, b.Fov, sf) : a.Fov;
        return true;
    }

    // ---------------------------------------------------------------- recording
    void SequenceRecorder::Start(Scene& scene, std::vector<Target> targets, float rate) {
        m_Targets = std::move(targets);
        m_Rate = std::clamp(rate, 1.0f, 240.0f);
        m_Time = 0.0f;
        m_SinceSample = 0.0f;
        m_Samples.assign(m_Targets.size(), {});
        m_Active = true;
        Take(scene);
    }

    void SequenceRecorder::Take(Scene& scene) {
        auto& reg = scene.Registry();
        for (size_t i = 0; i < m_Targets.size(); i++) {
            const entt::entity e = m_Targets[i].Entity;
            if (!reg.valid(e) || !reg.all_of<TransformComponent>(e)) continue;   // gone: what it did so far stays
            const auto& t = reg.get<TransformComponent>(e);
            const auto* cam = reg.try_get<CameraComponent>(e);
            m_Samples[i].push_back({ m_Time, t.Position, glm::quat(t.Rotation), t.Scale, cam ? cam->FOV : 0.0f });
        }
    }

    void SequenceRecorder::Sample(Scene& scene, float dt) {
        if (!m_Active || dt <= 0.0f) return;
        m_Time += dt;
        m_SinceSample += dt;
        if (m_SinceSample + 1e-5f >= 1.0f / m_Rate) {   // at most one sample a frame: frames slower than the rate give one each
            m_SinceSample = std::fmod(m_SinceSample, 1.0f / m_Rate);
            Take(scene);
        }
    }

    std::vector<SeqTrack> SequenceRecorder::Finish(float posTol, float angTol) {
        std::vector<SeqTrack> tracks;
        if (!m_Active) return tracks;
        m_Active = false;
        posTol = std::max(posTol, 1e-5f);
        angTol = std::max(angTol, 1e-3f);
        for (size_t i = 0; i < m_Targets.size(); i++) {
            const auto& S = m_Samples[i];
            if (S.empty()) continue;
            // how far sample m is from the straight line between samples a and b, in tolerances (> 1: needs a key)
            auto error = [&](size_t a, size_t b, size_t m) {
                const float u = (S[m].Time - S[a].Time) / std::max(S[b].Time - S[a].Time, 1e-6f);
                glm::quat qa = S[a].Rotation, qb = S[b].Rotation;
                if (glm::dot(qa, qb) < 0.0f) qb = -qb;
                const glm::quat q = glm::normalize(glm::slerp(qa, qb, u));
                const float angle = glm::degrees(2.0f * std::acos(std::min(std::fabs(glm::dot(q, S[m].Rotation)), 1.0f)));
                float e = glm::length(glm::mix(S[a].Position, S[b].Position, u) - S[m].Position) / posTol;
                e = std::max(e, angle / angTol);
                e = std::max(e, glm::length(glm::mix(S[a].Scale, S[b].Scale, u) - S[m].Scale) / posTol);
                e = std::max(e, std::fabs(glm::mix(S[a].Fov, S[b].Fov, u) - S[m].Fov) / angTol);
                return e;
            };
            std::vector<char> keep(S.size(), 0);
            keep.front() = keep.back() = 1;
            std::vector<std::pair<size_t, size_t>> stack{ { 0, S.size() - 1 } };
            while (!stack.empty()) {
                auto [a, b] = stack.back();
                stack.pop_back();
                if (b <= a + 1) continue;
                size_t worst = a;
                float most = 1.0f;
                for (size_t m = a + 1; m < b; m++) { const float e = error(a, b, m); if (e > most) { most = e; worst = m; } }
                if (worst == a) continue;
                keep[worst] = 1;
                stack.push_back({ a, worst });
                stack.push_back({ worst, b });
            }
            SeqTrack tr;
            tr.Kind = SeqTrackKind::Transform;
            tr.Target = m_Targets[i].Name;
            tr.Spline = false;
            for (size_t m = 0; m < S.size(); m++) {
                if (!keep[m]) continue;
                SeqKey k;
                k.Time = S[m].Time;
                k.Ease = SeqEase::Linear;
                k.Position = S[m].Position;
                k.Rotation = glm::degrees(Scene::EulerFromQuat(S[m].Rotation));
                k.Scale = S[m].Scale;
                k.Fov = S[m].Fov;
                tr.Keys.push_back(k);
            }
            tracks.push_back(std::move(tr));
        }
        m_Samples.clear();
        return tracks;
    }

    SeqResolve SeqResolveByName(Scene& scene, const std::unordered_map<std::string, entt::entity>* bindings) {
        return [&scene, bindings](const std::string& name) -> entt::entity {
            if (name.empty()) return entt::null;
            if (bindings) {
                auto it = bindings->find(name);
                if (it != bindings->end()) return scene.Registry().valid(it->second) ? it->second : entt::null;
            }
            for (auto [e, tag] : scene.Registry().view<TagComponent>().each())
                if (tag.Tag == name) return e;
            return entt::null;
        };
    }

    entt::entity PrimaryCamera(Scene& scene) {
        entt::entity chosen = entt::null;
        for (auto [e, c] : scene.Registry().view<CameraComponent>().each()) {
            if (chosen == entt::null) chosen = e;
            if (c.Primary) return e;
        }
        return chosen;
    }

    void MakePrimaryCamera(Scene& scene, entt::entity cam) {
        auto& reg = scene.Registry();
        if (!reg.valid(cam) || !reg.all_of<CameraComponent>(cam)) return;
        const bool already = PrimaryCamera(scene) == cam && reg.get<CameraComponent>(cam).Primary;
        for (auto [e, c] : reg.view<CameraComponent>().each()) c.Primary = e == cam;
        if (!already) scene.CameraCuts++;
    }

    entt::entity ApplySequenceState(const Sequence& s, float t, Scene& scene, const SeqResolve& resolve, bool animations,
        const SeqLoad* load, int depth) {
        entt::entity cam = entt::null;
        for (const auto& track : s.Tracks) {
            if (track.Muted || track.Keys.empty()) continue;
            switch (track.Kind) {
            case SeqTrackKind::Transform: {
                const entt::entity e = resolve(track.Target);
                SeqPose p;
                if (e != entt::null && SampleTransformTrack(track, t, p)) ApplyPose(scene, e, p);
                break;
            }
            case SeqTrackKind::Camera: {
                const int k = KeyAtOrBefore(track, t);
                const entt::entity c = resolve(track.Keys[k < 0 ? 0 : k].Text);
                if (c != entt::null) cam = c;
                break;
            }
            case SeqTrackKind::Visibility: {
                const entt::entity e = resolve(track.Target);
                const int k = KeyAtOrBefore(track, t);
                if (e != entt::null) SetHidden(scene, e, !track.Keys[k < 0 ? 0 : k].Flag);
                break;
            }
            case SeqTrackKind::Animation: {
                if (!animations) break;
                const entt::entity e = resolve(track.Target);
                const int k = KeyAtOrBefore(track, t);
                if (e != entt::null && k >= 0) ApplyAnimationKey(scene, e, track.Keys[k]);
                break;
            }
            case SeqTrackKind::Sub: {                       // the sub-sequence playing at t, in its own state
                const int k = KeyAtOrBefore(track, t);
                if (k < 0 || !load || !*load || depth + 1 >= kSeqMaxDepth || track.Keys[k].Text.empty()) break;
                auto sub = (*load)(track.Keys[k].Text);
                if (!sub) break;
                // its camera cut wins over earlier tracks' (a sub-sequence made primary inside: counted once, here)
                const SeqResolve inner = SeqSubResolve(resolve, track.Keys[k].Data);

                const entt::entity c = ApplySequenceState(*sub, SeqSubTime(track.Keys[k], t, sub->Length), scene, inner, animations, load, depth + 1);
                if (c != entt::null) cam = c;
                break;
            }
            default: break;
            }
        }
        if (cam != entt::null && depth == 0) MakePrimaryCamera(scene, cam);
        return cam;
    }

    void SequenceTargets(const Sequence& s, const SeqLoad* load, std::vector<std::string>& out, int depth) {
        for (const auto& track : s.Tracks) {
            if (SeqTrackHasTarget(track.Kind) && !track.Target.empty()) out.push_back(track.Target);
            if (track.Kind != SeqTrackKind::Sub || !load || !*load || depth + 1 >= kSeqMaxDepth) continue;
            for (const auto& k : track.Keys) {
                auto sub = k.Text.empty() ? nullptr : (*load)(k.Text);
                if (!sub) continue;
                std::vector<std::string> inner;
                SequenceTargets(*sub, load, inner, depth + 1);
                for (auto& n : inner) {
                    auto it = k.Data.is_object() ? k.Data.find(n) : k.Data.end();
                    out.push_back(k.Data.is_object() && it != k.Data.end() && it->is_string() ? it->get<std::string>() : n);
                }
            }
        }
    }

    // ---- player

    SequencePlayer::Play_* SequencePlayer::Find(int id) {
        for (auto& p : m_Plays) if (p.Id == id) return &p;
        return nullptr;
    }
    const SequencePlayer::Play_* SequencePlayer::Find(int id) const {
        for (const auto& p : m_Plays) if (p.Id == id) return &p;
        return nullptr;
    }

    int SequencePlayer::Play(std::shared_ptr<const Sequence> seq, const std::string& name, Scene& scene, const Options& opts) {
        if (!seq) return 0;
        Play_ p;
        p.Id = m_NextId++;
        p.Name = name;
        p.Seq = std::move(seq);
        p.Opts = opts;
        p.Opts.Speed = std::max(p.Opts.Speed, 0.0f);
        p.Time = std::clamp(opts.Start, 0.0f, p.Seq->Length);
        p.CameraBefore = PrimaryCamera(scene);
        m_Plays.push_back(std::move(p));
        return m_Plays.back().Id;
    }

    void SequencePlayer::Finish(Play_& p, Scene& scene) {
        if (p.Opts.RestoreCamera && p.CameraChanged && scene.Registry().valid(p.CameraBefore))
            MakePrimaryCamera(scene, p.CameraBefore);
    }

    bool SequencePlayer::Stop(int id, Scene& scene) {
        for (size_t i = 0; i < m_Plays.size(); i++)
            if (m_Plays[i].Id == id) {
                Finish(m_Plays[i], scene);
                m_Plays.erase(m_Plays.begin() + i);
                return true;
            }
        return false;
    }

    int SequencePlayer::StopNamed(const std::string& name, Scene& scene) {
        std::vector<int> ids;
        for (const auto& p : m_Plays) if (p.Name == name) ids.push_back(p.Id);
        for (int id : ids) Stop(id, scene);
        return (int)ids.size();
    }

    void SequencePlayer::StopAll(Scene& scene) {
        while (!m_Plays.empty()) Stop(m_Plays.back().Id, scene);
    }

    bool SequencePlayer::Seek(int id, float t, Scene& scene) {
        Play_* p = Find(id);
        if (!p) return false;
        p->Time = std::clamp(t, 0.0f, p->Seq->Length);
        p->Fresh = false;
        if (ApplySequenceState(*p->Seq, p->Time, scene, SeqResolveByName(scene, &p->Opts.Bindings), true, &m_Load) != entt::null)
            p->CameraChanged = true;
        return true;
    }

    bool SequencePlayer::SetPaused(int id, bool paused) {
        Play_* p = Find(id);
        if (p) p->Paused = paused;
        return p != nullptr;
    }

    bool SequencePlayer::SetSpeed(int id, float speed) {
        Play_* p = Find(id);
        if (p) p->Opts.Speed = std::max(speed, 0.0f);
        return p != nullptr;
    }

    void SequencePlayer::Advance(Play_& p, Scene& scene, float from, float to, bool inclusiveFrom, const SequenceHooks& hooks) {
        m_Load = hooks.Load;
        const auto seq = p.Seq;                            // kept alive: hooks may stop the play
        const std::string name = p.Name;
        bool camera = false;
        AdvanceSeq(*seq, name, SeqResolveByName(scene, &p.Opts.Bindings), scene, from, to, inclusiveFrom, hooks, camera, 0);
        if (camera) p.CameraChanged = true;
    }

    void SequencePlayer::AdvanceSeq(const Sequence& seq, const std::string& name, const SeqResolve& resolve, Scene& scene,
        float from, float to, bool inclusiveFrom, const SequenceHooks& hooks, bool& cameraChanged, int depth) {
        // Every discrete key crossed, in time order (ties: track order)
        struct Hit { float T; const SeqTrack* Track; const SeqKey* Key; };
        std::vector<Hit> hits;
        for (const auto& track : seq.Tracks) {
            if (track.Muted || track.Kind == SeqTrackKind::Transform || track.Kind == SeqTrackKind::Sub) continue;
            for (const auto& k : track.Keys) {
                const bool after = inclusiveFrom ? k.Time >= from - 1e-5f : k.Time > from;
                if (after && k.Time <= to + 1e-6f) hits.push_back({ k.Time, &track, &k });
            }
        }
        std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.T < b.T; });
        for (const Hit& h : hits) {
            const SeqKey& k = *h.Key;
            switch (h.Track->Kind) {
            case SeqTrackKind::Camera: {
                const entt::entity c = resolve(k.Text);
                if (c != entt::null) { MakePrimaryCamera(scene, c); cameraChanged = true; }
                else ENGINE_WARN("Sequence {}: no camera named \"{}\"", name, k.Text);
                break;
            }
            case SeqTrackKind::Visibility: {
                const entt::entity e = resolve(h.Track->Target);
                if (e != entt::null) SetHidden(scene, e, !k.Flag);
                break;
            }
            case SeqTrackKind::Animation: {
                const entt::entity e = resolve(h.Track->Target);
                if (e != entt::null) ApplyAnimationKey(scene, e, k);
                break;
            }
            case SeqTrackKind::Audio:
                if (hooks.Sound && !k.Text.empty()) hooks.Sound(k, k.At.empty() ? entt::null : resolve(k.At));
                break;
            case SeqTrackKind::Event:
                if (hooks.Event && !k.Text.empty()) hooks.Event(name, k);
                break;
            default: break;
            }
        }
        // Sub-sequences: each key plays its sequence until the next key; the part of (from, to] it covers, mapped into it
        if (depth + 1 < kSeqMaxDepth && hooks.Load)
            for (const auto& track : seq.Tracks) {
                if (track.Muted || track.Kind != SeqTrackKind::Sub) continue;
                const auto& K = track.Keys;
                for (size_t i = 0; i < K.size(); i++) {
                    const float start = K[i].Time;
                    const float end = i + 1 < K.size() ? K[i + 1].Time : std::numeric_limits<float>::infinity();
                    if (start > to + 1e-6f || end <= from + 1e-6f) continue;        // not begun yet / over before this step
                    const bool entered = inclusiveFrom ? start >= from - 1e-5f : start > from;   // begins in this step
                    const float lo = entered ? start : from, hi = std::min(to, end - 1e-5f);
                    if (hi < lo - 1e-6f) continue;
                    auto sub = K[i].Text.empty() ? nullptr : hooks.Load(K[i].Text);
                    if (!sub) continue;
                    const SeqResolve inner = SeqSubResolve(resolve, K[i].Data);
                    const float L = sub->Length, speed = std::max(K[i].Value, 0.0f);
                    float a = K[i].Start + (lo - start) * speed, b = K[i].Start + (hi - start) * speed;
                    bool incl = entered;
                    if (K[i].Flag && L > 1e-4f) {           // looping: wrap round the end as often as it passes it
                        const float wraps = std::floor(a / L);
                        a -= wraps * L; b -= wraps * L;
                        int guard = 0;
                        while (b > L && guard++ < 64) {
                            AdvanceSeq(*sub, name, inner, scene, a, L, incl, hooks, cameraChanged, depth + 1);
                            a = 0.0f; b -= L; incl = true;
                        }
                    }
                    else { a = std::min(a, L); b = std::min(b, L); }
                    AdvanceSeq(*sub, name, inner, scene, a, b, incl, hooks, cameraChanged, depth + 1);
                }
            }
        // Transforms where the play has got to
        for (const auto& track : seq.Tracks) {
            if (track.Muted || track.Kind != SeqTrackKind::Transform) continue;
            const entt::entity e = resolve(track.Target);
            SeqPose pose;
            if (e != entt::null && SampleTransformTrack(track, to, pose)) ApplyPose(scene, e, pose);
        }
    }

    void SequencePlayer::Update(Scene& scene, float dt, const SequenceHooks& hooks, std::vector<Ended>& ended) {
        m_Load = hooks.Load;
        // Plays may be started or stopped by the hooks (events reach scripts later, but be safe): work on ids
        std::vector<int> ids;
        for (const auto& p : m_Plays) ids.push_back(p.Id);
        for (int id : ids) {
            Play_* p = Find(id);
            if (!p || p->Paused) continue;
            const float L = p->Seq->Length;
            const bool fresh = p->Fresh;
            p->Fresh = false;
            const float from = p->Time;
            float to = fresh ? from : from + dt * p->Opts.Speed;    // the first update shows the start
            if (to < L) {
                Advance(*p, scene, from, to, fresh, hooks);
                if ((p = Find(id))) p->Time = to;
                continue;
            }
            if (p->Opts.Loop && L > 0.0f) {
                Advance(*p, scene, from, L, fresh, hooks);
                if (!(p = Find(id))) continue;
                while (to >= L) to -= L;
                Advance(*p, scene, 0.0f, to, true, hooks);
                if ((p = Find(id))) p->Time = to;
                continue;
            }
            Advance(*p, scene, from, L, fresh, hooks);
            if (!(p = Find(id))) continue;
            p->Time = L;
            Finish(*p, scene);
            ended.push_back({ p->Id, p->Name, false });
            m_Plays.erase(std::remove_if(m_Plays.begin(), m_Plays.end(), [id](const Play_& q) { return q.Id == id; }), m_Plays.end());
        }
    }

    bool SequencePlayer::IsPlaying(int id) const { return Find(id) != nullptr; }
    bool SequencePlayer::IsPlayingNamed(const std::string& name) const {
        for (const auto& p : m_Plays) if (p.Name == name) return true;
        return false;
    }
    float SequencePlayer::Time(int id) const { const Play_* p = Find(id); return p ? p->Time : -1.0f; }
    float SequencePlayer::TimeNamed(const std::string& name) const {
        for (const auto& p : m_Plays) if (p.Name == name) return p.Time;
        return -1.0f;
    }
    float SequencePlayer::Length(int id) const { const Play_* p = Find(id); return p ? p->Seq->Length : -1.0f; }
    bool SequencePlayer::Paused(int id) const { const Play_* p = Find(id); return p && p->Paused; }
    std::vector<int> SequencePlayer::Ids() const {
        std::vector<int> out;
        for (const auto& p : m_Plays) out.push_back(p.Id);
        return out;
    }
    const std::string* SequencePlayer::NameOf(int id) const { const Play_* p = Find(id); return p ? &p->Name : nullptr; }

} // namespace Engine
