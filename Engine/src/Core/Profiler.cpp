#include "Core/Profiler.h"
#include "Core/Log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace Engine {

    namespace {
        using Clock = std::chrono::steady_clock;
        constexpr int kReportFrames = 300;
        constexpr float kAvg = 1.0f / 60.0f;      // weight of a new frame in the live averages

        struct Node {
            const char* Name;
            int Parent;                 // -1 = top level
            int Depth;
            double Total = 0.0;         // seconds over the report window (MDB_PROFILE log)
            long long Calls = 0;
            double Frame = 0.0;         // seconds this frame
            int FrameCalls = 0;
            float LastMs = 0.0f, AvgMs = 0.0f, AvgCalls = 0.0f;
            std::array<float, Profiler::History> Hist{};   // ms per frame, ring at State::Head
        };
        struct State {
            std::vector<Node> Nodes;
            struct Open { int Node; Clock::time_point Start; };
            std::vector<Open> Stack;
            int Frames = 0;
            Clock::time_point WindowStart = Clock::now();
            Clock::time_point FrameStart = Clock::now();
            struct Gpu { const char* Name; double Total = 0.0; long long Samples = 0; float LastMs = 0.0f, AvgMs = 0.0f; bool Fresh = false; };
            std::vector<Gpu> Gpus;                  // in first-seen order
            std::array<float, Profiler::History> FrameHist{};
            int Head = 0, Filled = 0;               // the ring: next slot, slots used
            float FrameAvg = 0.0f;
            uint64_t Measured = 0;
            bool SkipFrame = true;                  // the frame it was switched on in is partial
            float SpikeSetting = 0.0f;              // SetSpikeThreshold
            bool LogSpikes = false;                 // MDB_PROFILE_SPIKES
            std::vector<Profiler::Spike> Spikes;    // ring of MaxSpikes, SpikeHead = the next slot
            int SpikeHead = 0;
            uint64_t SpikeCount = 0;
            Profiler::Spike Worst;
            Clock::time_point Started = Clock::now();
        };
        State& S() { static State s; return s; }
        bool g_Switched = false;                    // SetEnabled(true): a plain global, read by every scope

        int FindOrAdd(const char* name, int parent) {
            auto& nodes = S().Nodes;
            for (int i = 0; i < (int)nodes.size(); i++)
                if (nodes[i].Parent == parent && nodes[i].Name == name) return i;
            nodes.push_back({ name, parent, parent < 0 ? 0 : nodes[parent].Depth + 1 });
            return (int)nodes.size() - 1;
        }

        void Print(int parent, double frames) {
            const auto& nodes = S().Nodes;
            for (int i = 0; i < (int)nodes.size(); i++) {
                const Node& n = nodes[i];
                if (n.Parent != parent || n.Calls == 0) continue;
                ENGINE_INFO("profile: {}{:<{}} {:8.3f} ms {:7.1f} calls", std::string(n.Depth * 2, ' '), n.Name,
                    34 - n.Depth * 2, n.Total * 1000.0 / frames, n.Calls / frames);
                Print(i, frames);
            }
        }
    }

    namespace {
        // MDB_PROFILE_SPIKES=auto|<ms>: spike capture from the start, logged
        struct SpikeEnv {
            SpikeEnv() {
                const char* v = std::getenv("MDB_PROFILE_SPIKES");
                if (!v || !*v) return;
                const std::string s(v);
                const float ms = s == "auto" ? Profiler::kAutoSpikes : (float)std::atof(v);
                if (ms == 0.0f) return;
                S().SpikeSetting = ms;
                S().LogSpikes = true;
                Profiler::SetEnabled(true);
            }
        };
        void SpikesFromEnvironment() { static SpikeEnv once; }
    }

    bool Profiler::FromEnvironment() {
        static const bool on = [] { const char* v = std::getenv("MDB_PROFILE"); return v && std::string(v) == "1"; }();
        return on;
    }

    bool Profiler::Enabled() { return g_Switched || FromEnvironment(); }

    void Profiler::SetSpikeThreshold(float ms) { S().SpikeSetting = ms < 0.0f ? kAutoSpikes : ms; }
    float Profiler::SpikeThreshold() { SpikesFromEnvironment(); return S().SpikeSetting; }
    float Profiler::SpikeLimit() {
        const auto& s = S();
        if (s.SpikeSetting == 0.0f) return 0.0f;
        if (s.SpikeSetting > 0.0f) return s.SpikeSetting;
        if (s.Measured < 60) return 0.0f;           // the average isn't steady yet
        return std::max(s.FrameAvg * 2.0f, s.FrameAvg + 8.0f);
    }
    std::vector<Profiler::Spike> Profiler::Spikes() {
        const auto& s = S();
        std::vector<Spike> out;
        const int n = (int)s.Spikes.size();
        for (int i = 0; i < n; i++) out.push_back(s.Spikes[(size_t)((s.SpikeHead - n + i + 2 * MaxSpikes) % n)]);
        return out;
    }
    bool Profiler::WorstSpike(Spike& out) { if (S().SpikeCount == 0) return false; out = S().Worst; return true; }
    uint64_t Profiler::SpikeCount() { return S().SpikeCount; }
    void Profiler::ClearSpikes() { auto& s = S(); s.Spikes.clear(); s.SpikeHead = 0; s.SpikeCount = 0; s.Worst = Spike(); }

    std::string Profiler::SpikeReport(const Spike& sp, int maxLines) {
        std::string out;
        char buf[256];
        std::snprintf(buf, sizeof(buf), "spike: frame %llu took %.2f ms (average %.2f) at %.1f s\n", (unsigned long long)sp.Frame,
                      sp.Ms, sp.AvgMs, sp.Seconds);
        out += buf;
        std::vector<std::vector<int>> kids(sp.Scopes.size() + 1);
        for (int i = 0; i < (int)sp.Scopes.size(); i++) {
            const int p = sp.Scopes[(size_t)i].Parent;
            kids[p < 0 ? sp.Scopes.size() : (size_t)p].push_back(i);
        }
        for (auto& k : kids) std::stable_sort(k.begin(), k.end(), [&](int a, int b) { return sp.Scopes[(size_t)a].Ms > sp.Scopes[(size_t)b].Ms; });
        int lines = 0;
        auto write = [&](auto&& self, size_t parent) -> void {
            for (int i : kids[parent]) {
                if (maxLines > 0 && lines >= maxLines) return;
                const SpikeScope& s = sp.Scopes[(size_t)i];
                if (s.Ms < 0.0005f) continue;
                std::snprintf(buf, sizeof(buf), "%*s%-*s %8.3f ms  x%d\n", s.Depth * 2, "", 36 - s.Depth * 2, s.Name, s.Ms, s.Calls);
                out += buf;
                lines++;
                self(self, (size_t)i);
            }
        };
        write(write, sp.Scopes.size());
        return out;
    }

    void Profiler::SetEnabled(bool on) {
        if (on == g_Switched) return;
        g_Switched = on;
        if (on && !FromEnvironment()) Reset();
        if (!on && !FromEnvironment()) S().Stack.clear();               // scopes open now end unmeasured
    }

    void Profiler::Reset() {
        auto& s = S();
        for (auto& n : s.Nodes) { n.Frame = 0.0; n.FrameCalls = 0; n.LastMs = n.AvgMs = n.AvgCalls = 0.0f; n.Hist.fill(0.0f); }
        for (auto& g : s.Gpus) { g.LastMs = g.AvgMs = 0.0f; g.Fresh = false; }
        s.FrameHist.fill(0.0f);
        s.Head = s.Filled = 0;
        s.FrameAvg = 0.0f;
        s.Measured = 0;
        s.SkipFrame = true;
    }

    void Profiler::Begin(const char* name) {
        auto& s = S();
        const int node = FindOrAdd(name, s.Stack.empty() ? -1 : s.Stack.back().Node);
        s.Stack.push_back({ node, Clock::now() });
    }

    void Profiler::End() {
        auto& s = S();
        if (s.Stack.empty()) return;
        const auto open = s.Stack.back();
        s.Stack.pop_back();
        Node& n = s.Nodes[open.Node];
        const double t = std::chrono::duration<double>(Clock::now() - open.Start).count();
        n.Total += t;
        n.Calls++;
        n.Frame += t;
        n.FrameCalls++;
    }

    void Profiler::AddGpu(const char* name, double seconds) {
        auto& gpus = S().Gpus;
        auto it = std::find_if(gpus.begin(), gpus.end(), [&](const State::Gpu& g) { return g.Name == name; });
        if (it == gpus.end()) { gpus.push_back({ name }); it = gpus.end() - 1; }
        it->Total += seconds;
        it->Samples++;
        const float ms = (float)(seconds * 1000.0);
        it->LastMs = ms;
        it->AvgMs = it->Fresh ? it->AvgMs + (ms - it->AvgMs) * kAvg : ms;
        it->Fresh = true;
    }

    void Profiler::EndFrame() {
        auto& s = S();
        const Clock::time_point now = Clock::now();
        const float frameMs = std::chrono::duration<float, std::milli>(now - s.FrameStart).count();
        s.FrameStart = now;
        SpikesFromEnvironment();                   // MDB_PROFILE_SPIKES, before anything is measured
        if (!Enabled()) return;
        // the live figures: this frame into each scope's ring and average
        if (s.SkipFrame) {
            s.SkipFrame = false;
            for (auto& n : s.Nodes) { n.Frame = 0.0; n.FrameCalls = 0; }
        }
        else {
            const bool first = s.Measured == 0;
            if (const float limit = SpikeLimit(); limit > 0.0f && frameMs > limit) {
                Spike sp;
                sp.Frame = s.Measured;
                sp.Ms = frameMs;
                sp.AvgMs = s.FrameAvg;
                sp.Seconds = std::chrono::duration<double>(now - s.Started).count();
                std::vector<int> index(s.Nodes.size(), -1);   // node -> its place in sp.Scopes
                for (int i = 0; i < (int)s.Nodes.size(); i++) {
                    const Node& n = s.Nodes[(size_t)i];
                    if (n.FrameCalls == 0) continue;
                    const int parent = n.Parent < 0 ? -1 : index[(size_t)n.Parent];
                    if (n.Parent >= 0 && parent < 0) continue;     // its parent didn't run (can't happen)
                    index[(size_t)i] = (int)sp.Scopes.size();
                    sp.Scopes.push_back({ n.Name, parent, n.Depth, (float)(n.Frame * 1000.0), n.FrameCalls });
                }
                if (s.SpikeCount == 0 || sp.Ms > s.Worst.Ms) s.Worst = sp;
                s.SpikeCount++;
                if ((int)s.Spikes.size() < MaxSpikes) s.Spikes.push_back(sp);
                else s.Spikes[(size_t)s.SpikeHead] = sp;
                s.SpikeHead = (s.SpikeHead + 1) % MaxSpikes;
                if (s.LogSpikes) {
                    const std::string text = SpikeReport(sp, 12);
                    size_t a = 0;
                    while (a < text.size()) {
                        const size_t b = text.find('\n', a);
                        ENGINE_WARN("profile: {}", text.substr(a, b == std::string::npos ? std::string::npos : b - a));
                        if (b == std::string::npos) break;
                        a = b + 1;
                    }
                }
            }
            for (auto& n : s.Nodes) {
                n.LastMs = (float)(n.Frame * 1000.0);
                n.AvgMs = first ? n.LastMs : n.AvgMs + (n.LastMs - n.AvgMs) * kAvg;
                n.AvgCalls = first ? (float)n.FrameCalls : n.AvgCalls + ((float)n.FrameCalls - n.AvgCalls) * kAvg;
                n.Hist[s.Head] = n.LastMs;
                n.Frame = 0.0;
                n.FrameCalls = 0;
            }
            s.FrameHist[s.Head] = frameMs;
            s.FrameAvg = first ? frameMs : s.FrameAvg + (frameMs - s.FrameAvg) * kAvg;
            s.Head = (s.Head + 1) % History;
            s.Filled = std::min(s.Filled + 1, History);
            s.Measured++;
        }
        // the log report (MDB_PROFILE=1 only)
        if (!FromEnvironment()) return;
        if (++s.Frames < kReportFrames) return;
        const double seconds = std::chrono::duration<double>(now - s.WindowStart).count();
        ENGINE_INFO("profile: ---- {} frames, {:.3f} ms a frame ({:.0f} FPS)", s.Frames, seconds * 1000.0 / s.Frames, s.Frames / seconds);
        Print(-1, s.Frames);
        for (auto& g : s.Gpus)
            if (g.Samples > 0) ENGINE_INFO("profile: gpu: {:<29} {:8.3f} ms", g.Name, g.Total * 1000.0 / (double)g.Samples);
        for (auto& g : s.Gpus) { g.Total = 0.0; g.Samples = 0; }
        for (auto& n : s.Nodes) { n.Total = 0.0; n.Calls = 0; }
        s.Frames = 0;
        s.WindowStart = now;
    }

    std::vector<Profiler::Scope> Profiler::Scopes() {
        const auto& s = S();
        std::vector<Scope> out;
        out.reserve(s.Nodes.size());
        for (const Node& n : s.Nodes) {
            float mx = 0.0f;
            for (int i = 0; i < s.Filled; i++) mx = std::max(mx, n.Hist[(s.Head - 1 - i + History) % History]);
            out.push_back({ n.Name, n.Parent, n.Depth, n.LastMs, n.AvgMs, mx, n.AvgCalls });
        }
        return out;
    }

    std::vector<Profiler::GpuStage> Profiler::GpuStages() {
        std::vector<GpuStage> out;
        for (const auto& g : S().Gpus) if (g.Fresh) out.push_back({ g.Name, g.LastMs, g.AvgMs });
        return out;
    }

    std::vector<float> Profiler::FrameTimes() {
        const auto& s = S();
        std::vector<float> out((size_t)s.Filled);
        for (int i = 0; i < s.Filled; i++) out[(size_t)i] = s.FrameHist[(s.Head - s.Filled + i + History) % History];
        return out;
    }

    std::string Profiler::Report() {
        std::string out;
        char buf[256];
        const float frame = FrameAvgMs();
        std::snprintf(buf, sizeof(buf), "%.3f ms a frame (%.0f FPS), %llu frames measured\n", frame, frame > 0 ? 1000.0f / frame : 0.0f,
                      (unsigned long long)Frames());
        out += buf;
        // children under their parents, biggest first (as the window shows them)
        const auto scopes = Scopes();
        std::vector<std::vector<int>> kids(scopes.size() + 1);
        for (int i = 0; i < (int)scopes.size(); i++) {
            const Scope& s = scopes[(size_t)i];
            if (s.MaxMs < 0.0005f && s.AvgMs < 0.0005f) continue;
            kids[s.Parent < 0 ? scopes.size() : (size_t)s.Parent].push_back(i);
        }
        for (auto& k : kids) std::stable_sort(k.begin(), k.end(), [&](int a, int b) { return scopes[(size_t)a].AvgMs > scopes[(size_t)b].AvgMs; });
        auto write = [&](auto&& self, size_t parent) -> void {
            for (int i : kids[parent]) {
                const Scope& s = scopes[(size_t)i];
                std::snprintf(buf, sizeof(buf), "%*s%-*s avg %8.3f  max %8.3f  calls %6.1f\n", s.Depth * 2, "", 36 - s.Depth * 2, s.Name,
                              s.AvgMs, s.MaxMs, s.Calls);
                out += buf;
                self(self, (size_t)i);
            }
        };
        write(write, scopes.size());
        for (const auto& g : GpuStages()) {
            std::snprintf(buf, sizeof(buf), "gpu: %-31s avg %8.3f\n", g.Name, g.AvgMs);
            out += buf;
        }
        return out;
    }

    float Profiler::FrameAvgMs() { return S().FrameAvg; }
    uint64_t Profiler::Frames() { return S().Measured; }

} // namespace Engine
