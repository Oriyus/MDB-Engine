#include "Animation/AnimGraph.h"
#include "Scene/Components.h"
#include "Scene/EntityJson.h"     // glm <-> json
#include "Core/Log.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>

using json = nlohmann::json;

namespace Engine {

    // ---------------------------------------------------------------- graph lookups
    const AnimState* AnimGraphLayer::Find(int id) const {
        for (const AnimState& s : States) if (s.Id == id) return &s;
        return nullptr;
    }
    AnimState* AnimGraphLayer::Find(int id) {
        for (AnimState& s : States) if (s.Id == id) return &s;
        return nullptr;
    }
    int AnimGraphLayer::NewId() const {
        int id = 1;
        for (const AnimState& s : States) id = std::max(id, s.Id + 1);
        return id;
    }
    const AnimParam* AnimGraph::FindParam(const std::string& name) const {
        for (const AnimParam& p : Params) if (p.Name == name) return &p;
        return nullptr;
    }

    // ---------------------------------------------------------------- JSON
    namespace {
        const char* TypeName(AnimParamType t) {
            return t == AnimParamType::Int ? "int" : t == AnimParamType::Bool ? "bool" : t == AnimParamType::Trigger ? "trigger" : "float";
        }
        AnimParamType TypeFrom(const std::string& s) {
            return s == "int" ? AnimParamType::Int : s == "bool" ? AnimParamType::Bool : s == "trigger" ? AnimParamType::Trigger : AnimParamType::Float;
        }
        const char* OpName(AnimCondOp o) {
            switch (o) {
            case AnimCondOp::Less: return "<";
            case AnimCondOp::Equal: return "==";
            case AnimCondOp::NotEqual: return "!=";
            case AnimCondOp::IsTrue: return "true";
            case AnimCondOp::IsFalse: return "false";
            default: return ">";
            }
        }
        AnimCondOp OpFrom(const std::string& s) {
            return s == "<" ? AnimCondOp::Less : s == "==" ? AnimCondOp::Equal : s == "!=" ? AnimCondOp::NotEqual
                 : s == "true" ? AnimCondOp::IsTrue : s == "false" ? AnimCondOp::IsFalse : AnimCondOp::Greater;
        }

        // A blend's parameters and points, on a state or a nested blend space: { kind, param, paramY, mode, points }.
        // A nested point is { "blend": { ...the same... }, threshold / at, speed, offset } instead of { "clip" }.
        void BlendToJson(AnimStateKind kind, const std::string& px, const std::string& py, AnimBlend2DMode mode,
                         const std::vector<AnimBlendPoint>& points, json& js) {
            const bool twoD = kind == AnimStateKind::Blend2D;
            js["param"] = px;
            if (twoD) {
                js["paramY"] = py;
                js["mode"] = mode == AnimBlend2DMode::Cartesian ? "cartesian" : "directional";
            }
            json pts = json::array();
            for (const AnimBlendPoint& p : points) {
                json jp;
                if (p.IsNested()) {
                    const AnimBlendSpace& b = p.Nested.front();
                    json jb = { { "kind", b.Kind == AnimStateKind::Blend2D ? "blend2d" : "blend1d" } };
                    BlendToJson(b.Kind, b.BlendParam, b.BlendParamY, b.Mode, b.Points, jb);
                    jp["blend"] = jb;
                }
                else jp["clip"] = p.Clip;
                if (twoD) jp["at"] = p.Position; else jp["threshold"] = p.Threshold;
                jp["speed"] = p.Speed;
                if (p.Offset != 0.0f) jp["offset"] = p.Offset;
                pts.push_back(jp);
            }
            js["points"] = pts;
        }
        std::vector<AnimBlendPoint> PointsFromJson(const json& js, int depth) {
            std::vector<AnimBlendPoint> out;
            for (const json& jp : js.value("points", json::array())) {
                AnimBlendPoint p;
                p.Clip = jp.value("clip", std::string());
                p.Threshold = jp.value("threshold", 0.0f);
                p.Speed = jp.value("speed", 1.0f);
                if (jp.contains("at")) p.Position = jp["at"].get<glm::vec2>();
                p.Offset = jp.value("offset", 0.0f);
                if (auto jb = jp.find("blend"); jb != jp.end() && jb->is_object() && depth < 32) {
                    AnimBlendSpace b;
                    b.Kind = jb->value("kind", std::string("blend1d")) == "blend2d" ? AnimStateKind::Blend2D : AnimStateKind::Blend1D;
                    b.BlendParam = jb->value("param", std::string());
                    b.BlendParamY = jb->value("paramY", std::string());
                    b.Mode = jb->value("mode", std::string("directional")) == "cartesian" ? AnimBlend2DMode::Cartesian : AnimBlend2DMode::Directional;
                    b.Points = PointsFromJson(*jb, depth + 1);
                    p.Nested.push_back(std::move(b));
                }
                out.push_back(std::move(p));
            }
            return out;
        }
    }

    namespace {
        // A state machine's own part (a layer's, or a Machine state's "machine"): entry, node positions, states and
        // transitions. A transition to Exit is "to": "exit".
        void MachineToJson(const AnimGraphLayer& L, json& jl) {
            jl["entry"] = L.Entry;
            jl["entryPos"] = L.EntryPos;
            jl["anyPos"] = L.AnyPos;
            json states = json::array();
            for (const AnimState& s : L.States) {
                const char* kind = s.Kind == AnimStateKind::Blend1D ? "blend1d" : s.Kind == AnimStateKind::Blend2D ? "blend2d"
                                 : s.Kind == AnimStateKind::Machine ? "machine" : "clip";
                json js = { { "id", s.Id },{ "name", s.Name },{ "kind", kind },
                            { "speed", s.Speed },{ "speedParam", s.SpeedParam },{ "loop", s.Loop },{ "pos", s.Pos } };
                if (s.Kind == AnimStateKind::Clip) js["clip"] = s.Clip;
                else if (s.IsShared()) js["machineFile"] = s.MachineFile;   // (Sub is a resolved copy)
                else if (s.Kind == AnimStateKind::Machine) {
                    json jm = json::object();
                    if (!s.Sub.empty()) { MachineToJson(s.Sub.front(), jm); jm["exitPos"] = s.Sub.front().ExitPos; }
                    js["machine"] = jm;
                }
                else BlendToJson(s.Kind, s.BlendParam, s.BlendParamY, s.Mode, s.Points, js);
                states.push_back(js);
            }
            jl["states"] = states;
            json transitions = json::array();
            for (const AnimTransition& t : L.Transitions) {
                json jt = { { "to", t.To == AnimTransition::Exit ? json("exit") : json(t.To) },{ "duration", t.Duration } };
                jt["from"] = t.From == AnimTransition::AnyState ? json("any") : json(t.From);
                jt["exitTime"] = t.HasExitTime ? json(t.ExitTime) : json(nullptr);
                json conds = json::array();
                for (const AnimCondition& c : t.Conditions) conds.push_back({ { "param", c.Param },{ "op", OpName(c.Op) },{ "value", c.Value } });
                jt["conditions"] = conds;
                transitions.push_back(jt);
            }
            jl["transitions"] = transitions;
        }

        void MachineFromJson(const json& jl, AnimGraphLayer& L, int depth) {
            L.Entry = jl.value("entry", 0);
            if (jl.contains("entryPos")) L.EntryPos = jl["entryPos"].get<glm::vec2>();
            if (jl.contains("anyPos")) L.AnyPos = jl["anyPos"].get<glm::vec2>();
            if (jl.contains("exitPos")) L.ExitPos = jl["exitPos"].get<glm::vec2>();
            for (const json& js : jl.value("states", json::array())) {
                AnimState s;
                s.Id = js.value("id", 0);
                s.Name = js.value("name", s.Name);
                const std::string kind = js.value("kind", std::string("clip"));
                s.Kind = kind == "blend1d" ? AnimStateKind::Blend1D : kind == "blend2d" ? AnimStateKind::Blend2D
                       : kind == "machine" ? AnimStateKind::Machine : AnimStateKind::Clip;
                s.Clip = js.value("clip", std::string());
                s.BlendParam = js.value("param", std::string());
                s.BlendParamY = js.value("paramY", std::string());
                s.Mode = js.value("mode", std::string("directional")) == "cartesian" ? AnimBlend2DMode::Cartesian : AnimBlend2DMode::Directional;
                s.Points = PointsFromJson(js, 0);
                s.Speed = js.value("speed", 1.0f);
                s.SpeedParam = js.value("speedParam", std::string());
                s.Loop = js.value("loop", true);
                if (js.contains("pos")) s.Pos = js["pos"].get<glm::vec2>();
                s.MachineFile = js.value("machineFile", std::string());
                if (s.Kind == AnimStateKind::Machine && s.MachineFile.empty()) {
                    s.Sub.emplace_back();
                    if (auto jm = js.find("machine"); jm != js.end() && jm->is_object() && depth < 32) MachineFromJson(*jm, s.Sub.back(), depth + 1);
                }
                L.States.push_back(std::move(s));
            }
            for (const json& jt : jl.value("transitions", json::array())) {
                AnimTransition t;
                const json& from = jt.contains("from") ? jt["from"] : json("any");
                t.From = from.is_number() ? from.get<int>() : AnimTransition::AnyState;
                const json& to = jt.contains("to") ? jt["to"] : json(0);
                t.To = to.is_number() ? to.get<int>() : to == "exit" ? AnimTransition::Exit : 0;
                t.Duration = jt.value("duration", 0.25f);
                if (jt.contains("exitTime") && jt["exitTime"].is_number()) { t.HasExitTime = true; t.ExitTime = jt["exitTime"].get<float>(); }
                for (const json& jc : jt.value("conditions", json::array()))
                    t.Conditions.push_back({ jc.value("param", std::string()), OpFrom(jc.value("op", std::string(">"))), jc.value("value", 0.0f) });
                L.Transitions.push_back(t);
            }
        }
    }

    json AnimGraph::ToJson() const {
        json j = { { "version", 1 } };
        if (SubGraph) j["subGraph"] = true;
        json params = json::array();
        for (const AnimParam& p : Params) params.push_back({ { "name", p.Name },{ "type", TypeName(p.Type) },{ "default", p.Default } });
        j["params"] = params;
        json layers = json::array();
        for (const AnimGraphLayer& L : Layers) {
            json jl = { { "name", L.Name },{ "mask", L.Mask },{ "weight", L.Weight },{ "weightParam", L.WeightParam },
                        { "additive", L.Additive } };
            MachineToJson(L, jl);
            layers.push_back(jl);
        }
        j["layers"] = layers;
        return j;
    }

    AnimGraph AnimGraph::FromJson(const json& j) {
        AnimGraph g;
        g.SubGraph = j.value("subGraph", false);
        for (const json& jp : j.value("params", json::array())) {
            AnimParam p;
            p.Name = jp.value("name", std::string());
            p.Type = TypeFrom(jp.value("type", std::string("float")));
            p.Default = jp.value("default", 0.0f);
            g.Params.push_back(p);
        }
        for (const json& jl : j.value("layers", json::array())) {
            AnimGraphLayer L;
            L.Name = jl.value("name", L.Name);
            L.Mask = jl.value("mask", std::string());
            L.Weight = jl.value("weight", 1.0f);
            L.WeightParam = jl.value("weightParam", std::string());
            L.Additive = jl.value("additive", false);
            MachineFromJson(jl, L, 0);
            g.Layers.push_back(std::move(L));
        }
        return g;
    }

    std::shared_ptr<AnimGraph> AnimGraph::Load(const std::string& path, std::string* error) {
        std::ifstream f(std::filesystem::u8path(path));
        if (!f) { if (error) *error = "can't open the file"; return nullptr; }
        try {
            json j;
            f >> j;
            return std::make_shared<AnimGraph>(FromJson(j));
        }
        catch (const std::exception& e) {
            if (error) *error = e.what();
            return nullptr;
        }
    }

    bool AnimGraph::Save(const std::string& path) const {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(path).parent_path(), ec);
        std::ofstream f(std::filesystem::u8path(path), std::ios::trunc);
        if (!f) { ENGINE_ERROR("AnimGraph: can't write {}", path); return false; }
        f << ToJson().dump(2);
        return (bool)f;
    }

    std::vector<std::string> AnimGraph::Issues(const std::vector<std::string>* clips) const {
        std::vector<std::string> out;
        auto clipOk = [&](const std::string& c) { return !clips || std::find(clips->begin(), clips->end(), c) != clips->end(); };
        auto paramOk = [&](const std::string& n) { return n.empty() || FindParam(n) != nullptr; };
        std::set<std::string> names;
        for (const AnimParam& p : Params) {
            if (p.Name.empty()) out.push_back("A parameter has no name");
            else if (!names.insert(p.Name).second) out.push_back("Two parameters are called \"" + p.Name + "\"");
        }
        // A blend space on a state or nested at a point (`where` names it: "Layer: State: " plus "point 2: " per level)
        std::function<void(AnimStateKind, const std::string&, const std::string&, AnimBlend2DMode,
                           const std::vector<AnimBlendPoint>&, const std::string&, int)> checkBlend;
        checkBlend = [&](AnimStateKind kind, const std::string& px, const std::string& py, AnimBlend2DMode mode,
                         const std::vector<AnimBlendPoint>& points, const std::string& where, int depth) {
            if (px.empty()) out.push_back(where + "no blend parameter");
            else if (!paramOk(px)) out.push_back(where + "no parameter \"" + px + "\"");
            if (kind == AnimStateKind::Blend2D) {
                if (py.empty()) out.push_back(where + "no Y parameter");
                else if (!paramOk(py)) out.push_back(where + "no parameter \"" + py + "\"");
                else if (py == px) out.push_back(where + "X and Y are the same parameter");
                for (size_t a = 0; a < points.size(); a++)
                    for (size_t b = a + 1; b < points.size(); b++)
                        if (glm::length(points[a].Position - points[b].Position) < 1e-4f)
                            out.push_back(where + "two clips at the same point (they share its weight)");
                // Directional measures headings, which wrap half a turn away from each point: with no point
                // within half a turn either way, the weights jump across that line
                if (mode == AnimBlend2DMode::Directional) {
                    std::vector<float> headings;
                    for (const AnimBlendPoint& p : points)
                        if (glm::length(p.Position) > 1e-4f) headings.push_back(std::atan2(p.Position.y, p.Position.x));
                    std::sort(headings.begin(), headings.end());
                    float gap = headings.empty() ? 0.0f : headings.front() + 6.2831853f - headings.back();
                    for (size_t k = 1; k < headings.size(); k++) gap = std::max(gap, headings[k] - headings[k - 1]);
                    if (headings.size() >= 1 && gap > 3.1416f + 0.01f)
                        out.push_back(where + "the directions leave a gap over half a turn: the blend jumps across it "
                                              "(add clips that way, or use Cartesian)");
                }
            }
            if (points.size() < 2) out.push_back(where + "a blend needs two clips or more");
            for (size_t i = 0; i < points.size(); i++) {
                const AnimBlendPoint& p = points[i];
                if (p.IsNested()) {
                    const std::string sub = where + "point " + std::to_string(i + 1) + ": ";
                    if (depth + 1 > kMaxBlendDepth) { out.push_back(sub + "blends nested deeper than " + std::to_string(kMaxBlendDepth) + " play nothing"); continue; }
                    const AnimBlendSpace& b = p.Nested.front();
                    checkBlend(b.Kind, b.BlendParam, b.BlendParamY, b.Mode, b.Points, sub, depth + 1);
                }
                else if (!p.Clip.empty() && !clipOk(p.Clip)) out.push_back(where + "the model has no clip \"" + p.Clip + "\"");
            }
        };
        // A state machine: a layer's (depth 0) or a Machine state's inside ("Layer: Combat: " as `at`)
        std::function<void(const AnimGraphLayer&, const std::string&, int)> checkMachine;
        checkMachine = [&](const AnimGraphLayer& L, const std::string& at, int depth) {
            if (L.States.empty()) { out.push_back(at + "no states"); return; }
            if (!L.Find(L.Entry)) out.push_back(at + "the entry state is missing");
            for (const AnimState& s : L.States) {
                const std::string where = at + s.Name + ": ";
                if (s.Kind == AnimStateKind::Clip) {
                    if (s.Clip.empty()) out.push_back(where + "no clip");
                    else if (!clipOk(s.Clip)) out.push_back(where + "the model has no clip \"" + s.Clip + "\"");
                }
                else if (s.IsShared() && s.Sub.empty()) {}      // a file of its own (checked there; this graph unresolved)
                else if (s.Kind == AnimStateKind::Machine) {
                    if (depth + 1 > kMaxMachineDepth) out.push_back(where + "machines nested deeper than " + std::to_string(kMaxMachineDepth) + " play the rest pose");
                    else if (s.Sub.empty()) out.push_back(where + "no states");
                    else {
                        checkMachine(s.Sub.front(), where, depth + 1);
                        const AnimGraphLayer& M = s.Sub.front();
                        const bool exits = std::any_of(M.Transitions.begin(), M.Transitions.end(), [](const AnimTransition& t) { return t.To == AnimTransition::Exit; });
                        for (const AnimTransition& t : L.Transitions)
                            if (t.From == s.Id && t.HasExitTime && !exits)
                                out.push_back(where + "a transition out waits for the machine to exit, but nothing inside goes to Exit");
                    }
                }
                else checkBlend(s.Kind, s.BlendParam, s.BlendParamY, s.Mode, s.Points, where, 0);
                if (!paramOk(s.SpeedParam)) out.push_back(where + "no parameter \"" + s.SpeedParam + "\" (speed)");
            }
            // Reachable from the entry, or from Any State
            std::set<int> seen;
            std::vector<int> todo = { L.Entry };
            for (const AnimTransition& t : L.Transitions) if (t.From == AnimTransition::AnyState) todo.push_back(t.To);
            while (!todo.empty()) {
                const int s = todo.back(); todo.pop_back();
                if (!seen.insert(s).second) continue;
                for (const AnimTransition& t : L.Transitions) if (t.From == s) todo.push_back(t.To);
            }
            for (const AnimState& s : L.States)
                if (!seen.count(s.Id)) out.push_back(at + s.Name + " can't be reached");
            for (const AnimTransition& t : L.Transitions) {
                const AnimState* from = L.Find(t.From);
                const AnimState* to = L.Find(t.To);
                const bool exit = t.To == AnimTransition::Exit;
                const std::string name = at + (t.From == AnimTransition::AnyState ? std::string("Any State") : from ? from->Name : std::string("?")) +
                                         " -> " + (exit ? std::string("Exit") : to ? to->Name : std::string("?")) + ": ";
                if ((!to && !exit) || (t.From != AnimTransition::AnyState && !from)) { out.push_back(name + "links a missing state"); continue; }
                if (exit && depth == 0 && !SubGraph) { out.push_back(name + "Exit is only inside a machine state"); continue; }
                if (t.Conditions.empty() && !t.HasExitTime) out.push_back(name + "no conditions and no exit time: never taken");
                if (t.Conditions.empty() && t.From == AnimTransition::AnyState) out.push_back(name + "from Any State without conditions");
                for (const AnimCondition& c : t.Conditions)
                    if (!FindParam(c.Param)) out.push_back(name + "no parameter \"" + c.Param + "\"");
            }
        };
        if (Layers.empty()) out.push_back("The graph has no layers");
        if (SubGraph && Layers.size() > 1) out.push_back("A shared machine: only its first layer is used inside other graphs");
        for (const AnimGraphLayer& L : Layers) {
            if (!paramOk(L.WeightParam)) out.push_back(L.Name + ": no parameter \"" + L.WeightParam + "\" (weight)");
            checkMachine(L, L.Name + ": ", 0);
        }
        return out;
    }

    // ---------------------------------------------------------------- shared machines
    void ResolveAnimGraph(AnimGraph& g, const std::function<std::shared_ptr<const AnimGraph>(const std::string&)>& load,
                          std::vector<std::string>* problems) {
        g.Uses.clear();
        auto use = [&](const std::string& f) { if (std::find(g.Uses.begin(), g.Uses.end(), f) == g.Uses.end()) g.Uses.push_back(f); };
        std::function<void(AnimGraphLayer&, int)> walk = [&](AnimGraphLayer& L, int depth) {
            for (AnimState& s : L.States) {
                if (s.Kind != AnimStateKind::Machine) continue;
                if (s.IsShared()) {
                    s.Sub.clear();
                    use(s.MachineFile);
                    const std::shared_ptr<const AnimGraph> src = load ? load(s.MachineFile) : nullptr;
                    if (!src || src->Layers.empty()) {
                        if (problems) problems->push_back(s.Name + ": can't use the machine file \"" + s.MachineFile + "\"");
                        continue;
                    }
                    s.Sub.push_back(src->Layers.front());             // resolved already (by `load`)
                    for (const std::string& f : src->Uses) use(f);
                    for (const AnimParam& p : src->Params)               // its parameters, unless the graph has them
                        if (!g.FindParam(p.Name)) g.Params.push_back(p);
                }
                else if (!s.Sub.empty() && depth < 32) walk(s.Sub.front(), depth + 1);
            }
        };
        for (AnimGraphLayer& L : g.Layers) walk(L, 0);
    }

    // ---------------------------------------------------------------- clip time (shared with Scene.cpp)
    float AdvanceClip(AnimatorComponent& an, const Model& model, int clip, const std::string& clipName,
        float time, float step, bool loop) {
        const float d = model.AnimationDuration(clip);
        if (d <= 0.0f) return 0.0f;
        if (step == 0.0f) return loop ? time : std::clamp(time, 0.0f, d);

        // Fire every event of this clip with a time in the half-open range (a, b]
        auto fire = [&](float a, float b) {
            for (const auto& ev : an.Events)
                if (ev.Clip == clipName && ev.Time > a && ev.Time <= b) an.Fired.emplace_back(ev.Name, clipName);
        };
        const float raw = time + step;
        if (!loop) {
            const float t = std::clamp(raw, 0.0f, d);
            if (step > 0.0f) {
                fire(time, t);
                if (time < d && t >= d) an.Fired.emplace_back("end", clipName);
            }
            else {
                fire(t - 1e-6f, time - 1e-6f);   // backwards: crossing from above
                if (time > 0.0f && t <= 0.0f) an.Fired.emplace_back("end", clipName);
            }
            return t;
        }
        // Looping: walk the range one lap at a time (a big step can cross several laps)
        float t = raw;
        if (step > 0.0f) {
            float from = time;
            int guard = 0;
            while (t > d && guard++ < 8) { fire(from, d); from = -1e-6f; t -= d; }   // -1e-6: an event at 0 fires on wrap
            fire(from, t);
        }
        else {
            float to = time;
            int guard = 0;
            while (t < 0.0f && guard++ < 8) { fire(-1e-6f, to - 1e-6f); to = d + 1e-6f; t += d; }
            fire(t - 1e-6f, to - 1e-6f);
        }
        t = std::fmod(t, d);
        return t < 0.0f ? t + d : t;
    }

    // ---------------------------------------------------------------- blend weights
    void AnimBlend2DWeights(const std::vector<glm::vec2>& pts, glm::vec2 at, AnimBlend2DMode mode, std::vector<float>& out) {
        const size_t n = pts.size();
        out.assign(n, 0.0f);
        if (n == 0) return;
        if (n == 1) { out[0] = 1.0f; return; }
        constexpr float kEps = 1e-5f;
        constexpr float kAngleScale = 2.0f;   // how much a heading difference counts against a speed difference
        const bool polar = mode == AnimBlend2DMode::Directional;
        auto signedAngle = [](glm::vec2 a, glm::vec2 b) { return std::atan2(a.x * b.y - a.y * b.x, glm::dot(a, b)); };
        const float m = glm::length(at);
        float sum = 0.0f;
        for (size_t i = 0; i < n; i++) {
            float h = 1.0f;
            const glm::vec2 pi = pts[i];
            for (size_t j = 0; j < n; j++) {
                if (j == i) continue;
                const glm::vec2 pj = pts[j];
                glm::vec2 vij, vix;
                if (!polar) { vij = pj - pi; vix = at - pi; }
                else {
                    // Polar: (speed difference relative to the pair's mean speed, heading difference x kAngleScale).
                    // A pair with a point at the origin (idle) has no heading: speed only.
                    const float mi = glm::length(pi), mj = glm::length(pj), mean = 0.5f * (mi + mj);
                    if (mean < kEps) continue;                       // both at the origin
                    vij = { (mj - mi) / mean, 0.0f };
                    vix = { (m - mi) / mean, 0.0f };
                    if (mi > kEps && mj > kEps) {
                        const float aix = m > kEps ? signedAngle(pi, at) : 0.0f;
                        float aij = signedAngle(pi, pj);
                        // Opposite points (forward and back) are half a turn apart either way: go round on the
                        // query's side, or a side query would weigh forward vs back differently from back vs forward
                        if (std::abs(aij) > 3.14059f) aij = std::copysign(3.14159265f, aix);
                        vij.y = aij * kAngleScale;
                        vix.y = aix * kAngleScale;
                    }
                }
                const float len2 = glm::dot(vij, vij);
                if (len2 < kEps * kEps) continue;                    // the same spot: no band between them
                h = std::min(h, 1.0f - glm::dot(vix, vij) / len2);
                if (h <= 0.0f) break;
            }
            out[i] = std::max(h, 0.0f);
            sum += out[i];
        }
        if (sum > kEps) { for (float& w : out) w /= sum; return; }
        // Nothing has weight (can't happen with sane points, but never blend to nothing): the nearest point
        size_t best = 0;
        for (size_t i = 1; i < n; i++)
            if (glm::length(pts[i] - at) < glm::length(pts[best] - at)) best = i;
        std::fill(out.begin(), out.end(), 0.0f);
        out[best] = 1.0f;
    }

    // ---------------------------------------------------------------- runtime
    namespace {
        struct ClipSample {
            int Clip = -1;
            const std::string* Name = nullptr;
            float Weight = 0.0f, Duration = 0.0f, Speed = 1.0f;
            float Offset = 0.0f;                    // cycle offset (0 unless the state loops)
        };

        // The clip's own phase at the state's phase: shifted by its cycle offset, wrapped
        float ClipPhase(float phase, const ClipSample& c) {
            if (c.Offset == 0.0f) return phase;
            const float p = phase + c.Offset;
            return p - std::floor(p);
        }
        float ParamValue(const AnimatorComponent& an, const AnimGraph& g, const std::string& name, float fallback) {
            if (name.empty()) return fallback;
            if (auto it = an.Params.find(name); it != an.Params.end()) return it->second;
            const AnimParam* p = g.FindParam(name);
            return p ? p->Default : fallback;
        }

        // The weight of each point of a blend space (a state's or a nested one) with the parameters now
        void PointWeights(AnimStateKind kind, const std::string& px, const std::string& py, AnimBlend2DMode mode,
                          const std::vector<AnimBlendPoint>& points, const AnimGraph& g, const AnimatorComponent& an,
                          std::vector<float>& out) {
            out.assign(kind == AnimStateKind::Clip ? 0 : points.size(), 0.0f);
            if (out.empty()) return;
            if (kind == AnimStateKind::Blend2D) {
                static thread_local std::vector<glm::vec2> at;
                at.clear();
                for (const AnimBlendPoint& p : points) at.push_back(p.Position);
                const glm::vec2 v(ParamValue(an, g, px, 0.0f), ParamValue(an, g, py, 0.0f));
                AnimBlend2DWeights(at, v, mode, out);
                return;
            }
            // 1D: the two points around the value (one past either end)
            static thread_local std::vector<size_t> order;
            order.resize(points.size());
            for (size_t i = 0; i < order.size(); i++) order[i] = i;
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return points[a].Threshold < points[b].Threshold; });
            const float v = ParamValue(an, g, px, 0.0f);
            if (v <= points[order.front()].Threshold) { out[order.front()] = 1.0f; return; }
            if (v >= points[order.back()].Threshold) { out[order.back()] = 1.0f; return; }
            for (size_t k = 0; k + 1 < order.size(); k++) {
                const float a = points[order[k]].Threshold, b = points[order[k + 1]].Threshold;
                if (v < a || v > b) continue;
                const float t = b - a > 1e-6f ? (v - a) / (b - a) : 0.0f;
                out[order[k]] = 1.0f - t;
                out[order[k + 1]] = t;
                return;
            }
        }

        // Adds the clips of a blend space at `weight` of the state (nested ones multiplied out): each point's weight
        // x `weight`, its speed x `speed`, its offset + `offset`. Points with next to no weight aren't sampled (a 2D
        // blend touches most of its points a little); the rest are renormalised. In point order, so the leading
        // clip is stable when two weigh the same.
        void AddBlendClips(AnimStateKind kind, const std::string& px, const std::string& py, AnimBlend2DMode mode,
                           const std::vector<AnimBlendPoint>& points, const AnimGraph& g, const AnimatorComponent& an,
                           float weight, float speed, float offset, int depth,
                           const std::function<void(const std::string&, float, float, float)>& add) {
            static thread_local std::vector<float> levels[kMaxBlendDepth + 1];   // one per level: recursion below
            std::vector<float>& w = levels[depth];
            PointWeights(kind, px, py, mode, points, g, an, w);
            float sum = 0.0f;
            for (float x : w) if (x >= 1e-3f) sum += x;
            if (sum <= 0.0f) return;
            for (size_t i = 0; i < points.size() && i < w.size(); i++) {
                if (w[i] < 1e-3f) continue;
                const AnimBlendPoint& p = points[i];
                const float pw = weight * w[i] / sum;
                if (!p.IsNested()) { add(p.Clip, pw, speed * p.Speed, offset + p.Offset); continue; }
                if (depth + 1 > kMaxBlendDepth) continue;                           // too deep (Issues): nothing
                const AnimBlendSpace& b = p.Nested.front();
                AddBlendClips(b.Kind, b.BlendParam, b.BlendParamY, b.Mode, b.Points, g, an, pw, speed * p.Speed,
                              offset + p.Offset, depth + 1, add);
            }
        }

        // The clips a state plays now and their weights: one for a clip state, the two around the parameter's value
        // for a 1D blend (one past either end), and so on down a blend tree. Copies of one clip at the same speed and
        // offset (from different branches) are merged, so it is sampled once and its events fire once.
        void StateClips(const AnimState& s, const AnimGraph& g, const AnimatorComponent& an, const Model& m,
                        std::vector<ClipSample>& out) {
            out.clear();
            auto add = [&](const std::string& clip, float w, float speed, float offset) {
                ClipSample c;
                c.Clip = m.FindAnimation(clip);
                c.Name = &clip;
                c.Weight = w;
                c.Duration = m.AnimationDuration(c.Clip);
                c.Speed = speed;
                c.Offset = s.Loop ? offset - std::floor(offset) : 0.0f;
                for (ClipSample& o : out)
                    if (o.Clip == c.Clip && o.Speed == c.Speed && o.Offset == c.Offset) { o.Weight += w; return; }
                out.push_back(c);
            };
            if (s.Kind == AnimStateKind::Clip) { add(s.Clip, 1.0f, 1.0f, 0.0f); return; }
            AddBlendClips(s.Kind, s.BlendParam, s.BlendParamY, s.Mode, s.Points, g, an, 1.0f, 1.0f, 0.0f, 0, add);
        }

        // Seconds for one pass through the state at speed 1: the clips' lengths (at their own speeds) by weight
        float CycleLength(const std::vector<ClipSample>& clips) {
            float len = 0.0f;
            for (const ClipSample& c : clips)
                if (c.Duration > 0.0f) len += c.Weight * c.Duration / std::max(std::abs(c.Speed), 1e-3f);
            return len;
        }

        size_t Dominant(const std::vector<ClipSample>& clips) {
            size_t best = 0;
            for (size_t i = 1; i < clips.size(); i++) if (clips[i].Weight > clips[best].Weight) best = i;
            return best;
        }

        // pose = the clips at `phase`, blended by weight (a missing clip is the rest pose)
        void SampleState(const std::vector<ClipSample>& clips, const Model& m, float phase,
                         std::vector<Model::NodePose>& pose, std::vector<Model::NodePose>& tmp) {
            if (clips.empty()) { m.SamplePose(-1, 0.0f, pose); return; }
            m.SamplePose(clips[0].Clip, ClipPhase(phase, clips[0]) * clips[0].Duration, pose);
            float acc = clips[0].Weight;
            for (size_t k = 1; k < clips.size(); k++) {
                const float w = clips[k].Weight;
                if (w <= 0.0f) continue;
                m.SamplePose(clips[k].Clip, ClipPhase(phase, clips[k]) * clips[k].Duration, tmp);
                const float t = w / std::max(acc + w, 1e-6f);
                for (size_t i = 0; i < pose.size() && i < tmp.size(); i++) {
                    pose[i].T = glm::mix(pose[i].T, tmp[i].T, t);
                    pose[i].R = glm::slerp(pose[i].R, tmp[i].R, t);
                    pose[i].S = glm::mix(pose[i].S, tmp[i].S, t);
                }
                acc += w;
            }
        }

        void Blend(std::vector<Model::NodePose>& a, const std::vector<Model::NodePose>& b, float t, const std::vector<uint8_t>* mask) {
            for (size_t i = 0; i < a.size() && i < b.size(); i++) {
                if (mask && !(*mask)[i]) continue;
                a[i].T = glm::mix(a[i].T, b[i].T, t);
                a[i].R = glm::slerp(a[i].R, b[i].R, t);
                a[i].S = glm::mix(a[i].S, b[i].S, t);
            }
        }

        bool Holds(const AnimCondition& c, const AnimatorComponent& an, const AnimGraph& g) {
            const AnimParam* p = g.FindParam(c.Param);
            if (!p) return false;
            const float v = ParamValue(an, g, c.Param, p->Default);
            switch (c.Op) {
            case AnimCondOp::Greater:  return v > c.Value;
            case AnimCondOp::Less:     return v < c.Value;
            case AnimCondOp::Equal:    return std::abs(v - c.Value) < 1e-4f;
            case AnimCondOp::NotEqual: return std::abs(v - c.Value) >= 1e-4f;
            case AnimCondOp::IsTrue:   return v > 0.5f;
            case AnimCondOp::IsFalse:  return v <= 0.5f;
            }
            return false;
        }

        void Enter(AnimatorComponent& an, AnimGraphLayerState& rt, const AnimState& to, float duration, int transition, bool instant) {
            // mid-fade: fade out from last frame's blend (both states it mixed), not just the state it was fading to
            const bool midFade = rt.Fade < 1.0f && (rt.From >= 0 || rt.FromHeld) && !rt.Last.empty();
            if (midFade) rt.Held.swap(rt.Last);
            rt.FromHeld = midFade;
            rt.Last.clear();
            rt.From = rt.State;
            rt.FromPhase = rt.Phase;
            rt.FromSub = std::move(rt.Sub);                 // a machine fading out keeps running (silently)
            rt.Sub.clear();                                 // a machine entered starts at its entry state
            rt.State = to.Id;
            rt.Phase = 0.0f;
            rt.StateTime = 0.0f;
            rt.FadeDuration = duration;
            rt.Transition = transition;
            rt.Fade = (instant || duration <= 0.0f || rt.From < 0) ? 1.0f : 0.0f;
            if (rt.Fade >= 1.0f) { rt.From = -1; rt.Transition = -1; rt.FromHeld = false; rt.FromSub.clear(); }
            an.Fired.emplace_back("enter", to.Name);
        }

        // A machine state just entered: its inside starts at its entry state now, down every level (so state_path and the
        // "enter" events are right in the same update, whatever the frame rate; the pose follows in the next one)
        void EnterEntries(AnimatorComponent& an, AnimGraphLayerState* r, const AnimState* s) {
            for (int d = 0; s && s->IsMachine() && !s->Sub.empty() && d < kMaxMachineDepth; d++) {
                const AnimGraphLayer& inner = s->Sub.front();
                if (inner.States.empty()) break;
                const AnimState* entry = inner.Find(inner.Entry);
                if (!entry) entry = &inner.States.front();
                r->Sub.assign(1, AnimGraphLayerState{});
                r = &r->Sub.front();
                Enter(an, *r, *entry, 0.0f, -1, true);
                s = entry;
            }
        }

        // Scratch poses per machine level (RunMachine recurses: each level writes only its own and its caller's)
        struct LevelScratch {
            std::vector<Model::NodePose> From, Tmp;
            std::vector<ClipSample> Clips, FromClips;
        };
        LevelScratch& ScratchAt(int depth) {
            static thread_local LevelScratch s[kMaxMachineDepth + 2];
            return s[std::clamp(depth, 0, kMaxMachineDepth + 1)];
        }

        // The innermost state playing in a machine (down through Machine states) and its level's runtime
        void Innermost(const AnimGraphLayer& L, const AnimGraphLayerState& rt, const AnimState*& state, const AnimGraphLayerState*& level) {
            const AnimGraphLayer* m = &L;
            const AnimGraphLayerState* r = &rt;
            const AnimState* s = m->Find(r->State);
            for (int d = 0; s && s->IsMachine() && !r->Sub.empty() && d < kMaxMachineDepth; d++) {
                m = &s->Sub.front();
                r = &r->Sub.front();
                s = m->Find(r->State);
            }
            state = s;
            level = r;
        }

        // One state machine (a layer's, or a Machine state's inside at `depth`) for dt seconds: advance its state and
        // the one fading out, write its pose into `out`, then take a transition. `speed` = the animator's x every
        // enclosing machine state's. live = false for a machine that is fading out: it keeps moving (phases,
        // fades) but fires no events and takes no transitions. base: the base layer's leading clip (root motion).
        void RunMachine(AnimatorComponent& an, const Model& model, const AnimGraph& g, const AnimGraphLayer& L,
                        AnimGraphLayerState& rt, float dt, float speed, int depth, bool live,
                        std::vector<Model::NodePose>& out, AnimGraphBase* base) {
            if (L.States.empty() || depth > kMaxMachineDepth) { model.SamplePose(-1, 0.0f, out); return; }
            LevelScratch& S = ScratchAt(depth);
            const bool advancing = an.Playing && dt != 0.0f;

            // Not started, or its state was deleted (a live edit): the entry state
            if (!L.Find(rt.State)) {
                const AnimState* entry = L.Find(L.Entry);
                if (!entry) entry = &L.States.front();
                rt.State = -1;
                Enter(an, rt, *entry, 0.0f, -1, true);
            }
            if (rt.From >= 0 && !L.Find(rt.From)) { rt.From = -1; rt.Fade = 1.0f; rt.Transition = -1; rt.FromSub.clear(); }
            const AnimState& state = *L.Find(rt.State);
            const float stateSpeed = speed * state.Speed * ParamValue(an, g, state.SpeedParam, 1.0f);

            // ---- the current state: advance, pose (sampled before any transition below: a new state starts next frame)
            bool wrapped = false;
            if (state.Kind == AnimStateKind::Machine) {
                if (rt.Sub.empty()) rt.Sub.resize(1);
                if (state.Sub.empty()) model.SamplePose(-1, 0.0f, out);
                else RunMachine(an, model, g, state.Sub.front(), rt.Sub.front(), dt, stateSpeed, depth + 1, live, out, base);
                rt.Phase = rt.Sub.front().Phase;              // its current state's (for scripts and the editor)
            }
            else {
                StateClips(state, g, an, model, S.Clips);
                if (!S.Clips.empty()) {
                    const float cycle = CycleLength(S.Clips);
                    const ClipSample& dom = S.Clips[Dominant(S.Clips)];
                    const float step = advancing ? dt * stateSpeed : 0.0f;
                    const float phaseStep = cycle > 0.0f ? step / cycle : 0.0f;
                    const float prevPhase = rt.Phase;
                    if (!live) {                                 // fading out inside a machine: no events
                        float ph = rt.Phase + phaseStep;
                        if (state.Loop) { ph = std::fmod(ph, 1.0f); if (ph < 0.0f) ph += 1.0f; }
                        else ph = std::clamp(ph, 0.0f, 1.0f);
                        rt.Phase = ph;
                    }
                    else if (dom.Duration > 0.0f) {
                        // The leading clip runs the phase: its events fire, a one-shot ends ("end")
                        const float prevSec = ClipPhase(rt.Phase, dom) * dom.Duration;
                        const float domStep = phaseStep * dom.Duration;
                        const float sec = AdvanceClip(an, model, dom.Clip, *dom.Name, prevSec, domStep, state.Loop);
                        rt.Phase = std::clamp(sec / dom.Duration, 0.0f, 1.0f);
                        if (dom.Offset != 0.0f) { rt.Phase -= dom.Offset; if (rt.Phase < 0.0f) rt.Phase += 1.0f; }
                        if (base) *base = { dom.Clip, prevSec, sec, domStep, state.Loop };
                    }
                    wrapped = state.Loop && phaseStep > 0.0f && rt.Phase < prevPhase;
                }
                SampleState(S.Clips, model, rt.Phase, out, S.Tmp);
            }
            if (advancing) rt.StateTime += std::abs(dt);

            // ---- the state fading out
            const bool held = rt.FromHeld && rt.Held.size() == out.size();
            const AnimState* from = rt.From >= 0 ? L.Find(rt.From) : nullptr;
            bool sampledFrom = false;
            auto advanceFade = [&] { rt.Fade = dt == 0.0f ? 1.0f : std::min(1.0f, rt.Fade + std::abs(dt) / std::max(rt.FadeDuration, 1e-4f)); };
            if (held && rt.Fade < 1.0f) advanceFade();
            else if (from && rt.Fade < 1.0f) {
                const float fromSpeed = speed * from->Speed * ParamValue(an, g, from->SpeedParam, 1.0f);
                if (from->Kind == AnimStateKind::Machine) {
                    if (rt.FromSub.empty()) rt.FromSub.resize(1);
                    if (from->Sub.empty()) model.SamplePose(-1, 0.0f, S.From);
                    else RunMachine(an, model, g, from->Sub.front(), rt.FromSub.front(), dt, fromSpeed, depth + 1, false, S.From, nullptr);
                    rt.FromPhase = rt.FromSub.front().Phase;
                }
                else {
                    StateClips(*from, g, an, model, S.FromClips);
                    const float fcycle = CycleLength(S.FromClips);
                    const float fstep = advancing ? dt * fromSpeed : 0.0f;
                    float ph = rt.FromPhase + (fcycle > 0.0f ? fstep / fcycle : 0.0f);
                    if (from->Loop) { ph = std::fmod(ph, 1.0f); if (ph < 0.0f) ph += 1.0f; }
                    else ph = std::clamp(ph, 0.0f, 1.0f);
                    rt.FromPhase = ph;
                    SampleState(S.FromClips, model, rt.FromPhase, S.From, S.Tmp);
                }
                sampledFrom = true;
                advanceFade();
            }
            else rt.Fade = 1.0f;
            if ((held || sampledFrom) && rt.Fade < 1.0f) {
                if (held) {
                    S.From.resize(rt.Held.size());
                    for (size_t i = 0; i < rt.Held.size(); i++) S.From[i] = { rt.Held[i].T, rt.Held[i].R, rt.Held[i].S };
                }
                Blend(S.From, out, rt.Fade, nullptr);
                out.swap(S.From);
            }
            if (rt.Fade >= 1.0f) { rt.From = -1; rt.Transition = -1; rt.FromHeld = false; rt.Held.clear(); rt.Last.clear(); rt.FromSub.clear(); }
            else {                                                  // kept for a state entered mid-fade (Enter)
                rt.Last.resize(out.size());
                for (size_t i = 0; i < out.size(); i++) rt.Last[i] = { out[i].T, out[i].R, out[i].S };
            }
            if (!live) return;

            // ---- transitions: Any State first, then the current state's, in list order. While fading, only Any State.
            // A transition out of a Machine state with an exit time waits for the machine to have gone to Exit.
            const bool fading = rt.Fade < 1.0f;
            const bool machineDone = state.Kind == AnimStateKind::Machine && !rt.Sub.empty() && rt.Sub.front().Exited;
            for (int pass = 0; pass < 2; pass++) {
                bool taken = false;
                for (size_t ti = 0; ti < L.Transitions.size(); ti++) {
                    const AnimTransition& t = L.Transitions[ti];
                    const bool any = t.From == AnimTransition::AnyState;
                    if ((pass == 0) != any) continue;
                    if (!any && (fading || t.From != rt.State)) continue;
                    const bool exit = t.To == AnimTransition::Exit;
                    if (exit && (depth == 0 || rt.Exited)) continue;
                    if (any && t.To == rt.State) continue;
                    const AnimState* to = exit ? nullptr : L.Find(t.To);
                    if (!to && !exit) continue;
                    if (t.Conditions.empty() && !t.HasExitTime) continue;          // never taken (see Issues)
                    if (t.HasExitTime) {
                        if (state.Kind == AnimStateKind::Machine) { if (!machineDone) continue; }
                        else {
                            const float ex = std::clamp(t.ExitTime, 0.0f, 1.0f);
                            if (!(rt.Phase >= ex || (wrapped && ex >= 0.999f))) continue;
                        }
                    }
                    bool ok = true;
                    for (const AnimCondition& c : t.Conditions) if (!Holds(c, an, g)) { ok = false; break; }
                    if (!ok) continue;
                    for (const AnimCondition& c : t.Conditions)                    // triggers are used up
                        if (const AnimParam* p = g.FindParam(c.Param); p && p->Type == AnimParamType::Trigger) an.Params[c.Param] = 0.0f;
                    if (exit) { rt.Exited = true; an.Fired.emplace_back("exit", state.Name); }
                    else {
                        Enter(an, rt, *to, t.Duration, (int)ti, dt == 0.0f);
                        EnterEntries(an, &rt, to);
                    }
                    taken = true;
                    break;
                }
                if (taken) break;
            }
        }
    }

    void AnimStateWeights(const AnimState& s, const AnimGraph& g, const AnimatorComponent& an, std::vector<float>& out) {
        PointWeights(s.Kind, s.BlendParam, s.BlendParamY, s.Mode, s.Points, g, an, out);
    }
    void AnimBlendSpaceWeights(const AnimBlendSpace& b, const AnimGraph& g, const AnimatorComponent& an, std::vector<float>& out) {
        PointWeights(b.Kind, b.BlendParam, b.BlendParamY, b.Mode, b.Points, g, an, out);
    }
    void AnimStateClipWeights(const AnimState& s, const AnimGraph& g, const AnimatorComponent& an,
                              std::vector<std::pair<std::string, float>>& out) {
        out.clear();
        auto add = [&](const std::string& clip, float w, float, float) {
            for (auto& [name, x] : out) if (name == clip) { x += w; return; }
            out.emplace_back(clip, w);
        };
        if (s.Kind == AnimStateKind::Clip) { out.emplace_back(s.Clip, 1.0f); return; }
        AddBlendClips(s.Kind, s.BlendParam, s.BlendParamY, s.Mode, s.Points, g, an, 1.0f, 1.0f, 0.0f, 0, add);
    }

    void EvaluateAnimGraph(AnimatorComponent& an, const Model& model, float dt, std::vector<Model::NodePose>& pose,
                           AnimGraphBase& base) {
        static thread_local std::vector<Model::NodePose> layerPose, ref, tmp;
        static thread_local std::vector<uint8_t> mask;
        static thread_local std::vector<ClipSample> clips;
        const AnimGraph& g = *an.GraphData;
        base = AnimGraphBase{};

        for (const AnimParam& p : g.Params)                     // parameters the graph gained
            if (!an.Params.count(p.Name)) an.Params[p.Name] = p.Default;
        if (an.GraphLayers.size() != g.Layers.size()) an.GraphLayers.resize(g.Layers.size());

        model.SamplePose(-1, 0.0f, pose);                       // a graph without layers: the rest pose

        for (size_t li = 0; li < g.Layers.size(); li++) {
            const AnimGraphLayer& L = g.Layers[li];
            AnimGraphLayerState& rt = an.GraphLayers[li];
            if (L.States.empty()) continue;
            RunMachine(an, model, g, L, rt, dt, an.Speed, 0, true, layerPose, li == 0 ? &base : nullptr);

            // ---- into the result
            if (li == 0) { pose.swap(layerPose); continue; }
            const float w = std::clamp(L.Weight * (L.WeightParam.empty() ? 1.0f : std::clamp(ParamValue(an, g, L.WeightParam, 1.0f), 0.0f, 1.0f)), 0.0f, 1.0f);
            if (w <= 0.0f) continue;
            int root = -1;
            if (!L.Mask.empty() && (root = model.FindNode(L.Mask)) < 0) continue;   // an unknown bone masks nothing
            model.SubtreeMask(root, mask);
            if (!L.Additive) { Blend(pose, layerPose, w, &mask); continue; }
            // Additive: the change from the (innermost) state's first frame (the same blend), scaled by the weight
            const AnimState* inner = nullptr;
            const AnimGraphLayerState* level = nullptr;
            Innermost(L, rt, inner, level);
            if (inner && inner->Kind != AnimStateKind::Machine) StateClips(*inner, g, an, model, clips); else clips.clear();
            SampleState(clips, model, 0.0f, ref, tmp);
            const glm::quat identity(1.0f, 0.0f, 0.0f, 0.0f);
            for (size_t i = 0; i < pose.size() && i < layerPose.size(); i++) {
                if (!mask[i]) continue;
                pose[i].T += (layerPose[i].T - ref[i].T) * w;
                pose[i].R = glm::normalize(pose[i].R * glm::slerp(identity, glm::inverse(ref[i].R) * layerPose[i].R, w));
                pose[i].S *= glm::mix(glm::vec3(1.0f), layerPose[i].S / glm::max(ref[i].S, glm::vec3(1e-6f)), w);
            }
        }
    }

    std::string AnimGraphStateName(const AnimatorComponent& an, size_t layer) {
        if (!an.GraphData || layer >= an.GraphData->Layers.size() || layer >= an.GraphLayers.size()) return "";
        const AnimState* s = an.GraphData->Layers[layer].Find(an.GraphLayers[layer].State);
        return s ? s->Name : "";
    }

    std::string AnimGraphStatePath(const AnimatorComponent& an, size_t layer) {
        if (!an.GraphData || layer >= an.GraphData->Layers.size() || layer >= an.GraphLayers.size()) return "";
        std::string path;
        const AnimGraphLayer* m = &an.GraphData->Layers[layer];
        const AnimGraphLayerState* r = &an.GraphLayers[layer];
        for (int d = 0; d <= kMaxMachineDepth; d++) {
            const AnimState* s = m->Find(r->State);
            if (!s) break;
            if (!path.empty()) path += "/";
            path += s->Name;
            if (!s->IsMachine() || r->Sub.empty()) break;
            m = &s->Sub.front();
            r = &r->Sub.front();
        }
        return path;
    }

    bool AnimGraphInnermost(const AnimatorComponent& an, size_t layer, const AnimState*& state, const AnimGraphLayerState*& rt) {
        state = nullptr;
        rt = nullptr;
        if (!an.GraphData || layer >= an.GraphData->Layers.size() || layer >= an.GraphLayers.size()) return false;
        Innermost(an.GraphData->Layers[layer], an.GraphLayers[layer], state, rt);
        return state != nullptr;
    }

    bool AnimGraphPlayState(AnimatorComponent& an, size_t layer, const std::string& name, float blend) {
        if (!an.GraphData || layer >= an.GraphData->Layers.size()) return false;
        if (an.GraphLayers.size() != an.GraphData->Layers.size()) an.GraphLayers.resize(an.GraphData->Layers.size());
        std::vector<std::string> parts;
        for (size_t at = 0; at <= name.size();) {
            const size_t slash = std::min(name.find('/', at), name.size());
            parts.push_back(name.substr(at, slash - at));
            at = slash + 1;
        }
        // Find every state first, so a wrong path changes nothing
        std::vector<const AnimState*> states;
        const AnimGraphLayer* m = &an.GraphData->Layers[layer];
        for (size_t k = 0; k < parts.size(); k++) {
            const AnimState* found = nullptr;
            for (const AnimState& s : m->States) if (s.Name == parts[k]) { found = &s; break; }
            if (!found || (k + 1 < parts.size() && !found->IsMachine())) return false;
            states.push_back(found);
            if (found->IsMachine()) m = &found->Sub.front();
        }
        AnimGraphLayerState* r = &an.GraphLayers[layer];
        for (size_t k = 0; k < states.size(); k++) {
            const bool last = k + 1 == states.size();
            if (last || r->State != states[k]->Id) Enter(an, *r, *states[k], blend, -1, r->State < 0);
            if (last) break;
            if (r->Sub.empty()) r->Sub.resize(1);
            r = &r->Sub.front();
        }
        EnterEntries(an, r, states.back());                // a machine played: its inside starts at its entry state now
        return true;
    }

} // namespace Engine
