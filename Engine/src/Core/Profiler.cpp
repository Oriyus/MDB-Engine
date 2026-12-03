#include "Core/Profiler.h"
#include "Core/Log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#ifdef _WIN32
#include <malloc.h>
#else
#include <malloc.h>
#endif

// ---------------------------------------------------------------- C++ allocation counting
// The replaceable global operator new / delete: malloc / free plus counters (relaxed atomics; a thread-local count for
// per-scope figures). Sizes come from the heap itself (_msize, malloc_usable_size), so delete needs no header.
namespace {
    std::atomic<int64_t> g_Live{ 0 }, g_Peak{ 0 };
    std::atomic<uint64_t> g_Allocs{ 0 }, g_Frees{ 0 }, g_Bytes{ 0 };
    thread_local uint64_t t_Allocs = 0;
    // MDB_COUNT_ALLOCS=0: no counting (for comparing its cost). Constant-initialised (-1 = not read yet), so allocations
    // made by other files' static constructors, before any dynamic initialisation here, see it too
    std::atomic<int> g_CountState{ -1 };
    inline bool CountOn() {
        int s = g_CountState.load(std::memory_order_relaxed);
        if (s < 0) {
            const char* v = std::getenv("MDB_COUNT_ALLOCS");
            s = (v && v[0] == '0') ? 0 : 1;
            g_CountState.store(s, std::memory_order_relaxed);
        }
        return s != 0;
    }

    inline size_t BlockSize(void* p) {
#ifdef _WIN32
        return _msize(p);
#else
        return malloc_usable_size(p);
#endif
    }
    inline size_t AlignedSize(void* p, size_t align) {
#ifdef _WIN32
        return _aligned_msize(p, align, 0);
#else
        (void)align;
        return malloc_usable_size(p);
#endif
    }
    inline void Counted(size_t n) {
        if (!CountOn()) return;
        t_Allocs++;
        g_Allocs.fetch_add(1, std::memory_order_relaxed);
        g_Bytes.fetch_add(n, std::memory_order_relaxed);
        const int64_t live = g_Live.fetch_add((int64_t)n, std::memory_order_relaxed) + (int64_t)n;
        int64_t peak = g_Peak.load(std::memory_order_relaxed);
        while (live > peak && !g_Peak.compare_exchange_weak(peak, live, std::memory_order_relaxed)) {}
    }
    inline void Uncounted(size_t n) {
        if (!CountOn()) return;
        g_Frees.fetch_add(1, std::memory_order_relaxed);
        g_Live.fetch_sub((int64_t)n, std::memory_order_relaxed);
    }
    void* AllocPlain(size_t n, bool nothrow) {
        if (n == 0) n = 1;
        for (;;) {
            if (void* p = std::malloc(n)) { if (CountOn()) Counted(BlockSize(p)); return p; }
            std::new_handler h = std::get_new_handler();
            if (!h) { if (nothrow) return nullptr; throw std::bad_alloc(); }
            h();
        }
    }
    void* AllocAligned(size_t n, size_t align, bool nothrow) {
        if (n == 0) n = 1;
        for (;;) {
#ifdef _WIN32
            void* p = _aligned_malloc(n, align);
#else
            void* p = memalign(align, n);
#endif
            if (p) { if (CountOn()) Counted(AlignedSize(p, align)); return p; }
            std::new_handler h = std::get_new_handler();
            if (!h) { if (nothrow) return nullptr; throw std::bad_alloc(); }
            h();
        }
    }
    void FreePlain(void* p) noexcept {
        if (!p) return;
        if (CountOn()) Uncounted(BlockSize(p));
        std::free(p);
    }
    void FreeAligned(void* p, size_t align) noexcept {
        if (!p) return;
        if (CountOn()) Uncounted(AlignedSize(p, align));
#ifdef _WIN32
        _aligned_free(p);
#else
        std::free(p);
#endif
    }
}

void* operator new(std::size_t n) { return AllocPlain(n, false); }
void* operator new[](std::size_t n) { return AllocPlain(n, false); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { return AllocPlain(n, true); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { return AllocPlain(n, true); }
void operator delete(void* p) noexcept { FreePlain(p); }
void operator delete[](void* p) noexcept { FreePlain(p); }
void operator delete(void* p, std::size_t) noexcept { FreePlain(p); }
void operator delete[](void* p, std::size_t) noexcept { FreePlain(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { FreePlain(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { FreePlain(p); }
void* operator new(std::size_t n, std::align_val_t a) { return AllocAligned(n, (size_t)a, false); }
void* operator new[](std::size_t n, std::align_val_t a) { return AllocAligned(n, (size_t)a, false); }
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return AllocAligned(n, (size_t)a, true); }
void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return AllocAligned(n, (size_t)a, true); }
void operator delete(void* p, std::align_val_t a) noexcept { FreeAligned(p, (size_t)a); }
void operator delete[](void* p, std::align_val_t a) noexcept { FreeAligned(p, (size_t)a); }
void operator delete(void* p, std::size_t, std::align_val_t a) noexcept { FreeAligned(p, (size_t)a); }
void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept { FreeAligned(p, (size_t)a); }
void operator delete(void* p, std::align_val_t a, const std::nothrow_t&) noexcept { FreeAligned(p, (size_t)a); }
void operator delete[](void* p, std::align_val_t a, const std::nothrow_t&) noexcept { FreeAligned(p, (size_t)a); }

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
            uint64_t TotalAllocs = 0;   // over the report window
            double Frame = 0.0;         // seconds this frame
            int FrameCalls = 0;
            uint64_t FrameAllocs = 0;
            float LastMs = 0.0f, AvgMs = 0.0f, AvgCalls = 0.0f, LastAllocs = 0.0f, AvgAllocs = 0.0f;
            std::array<float, Profiler::History> Hist{};   // ms per frame, ring at State::Head
        };
        struct State {
            std::vector<Node> Nodes;
            struct Open { int Node; Clock::time_point Start; uint64_t Allocs; };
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
            // timeline
            std::vector<Profiler::Timeline> Timelines;   // ring of TimelineFrames, TimelineHead = the next slot
            int TimelineHead = 0;
            std::vector<std::pair<uint64_t, Profiler::Timeline>> SpikeTimelines;   // by spike frame (MaxSpikes + the worst)
            // memory
            uint64_t MemAllocs = 0, MemFrees = 0, MemBytes = 0;   // the counters at the last frame end
            int FrameAllocs = 0, FrameFrees = 0;
            int64_t FrameBytes = 0;
            float AvgAllocs = 0.0f, AvgBytes = 0.0f;
            bool MemFirst = true;
            std::array<float, Profiler::History> AllocHist{};
            int AllocHead = 0, AllocFilled = 0;
        };
        State& S() { static State s; return s; }
        std::atomic<bool> g_Switched{ false };      // SetEnabled(true): read by every scope

        // ---- threads: a row each in the timeline
        const Clock::time_point& Epoch() { static const Clock::time_point t = Clock::now(); return t; }
        inline double Now(Clock::time_point t) { return std::chrono::duration<double>(t - Epoch()).count(); }
        struct Track {
            std::string Name;
            bool Main = false, Alive = true;
            std::mutex M;                                       // guards Done (the owner adds, the main thread takes)
            struct Ev { const char* Name; double Start, End; int Depth; int Allocs; };
            std::vector<Ev> Done;                               // finished since the last frame end
            struct OpenEv { const char* Name; double Start; uint64_t Allocs; };
            std::vector<OpenEv> Open;                           // the owner only (a copy is taken under M at frame end)
            float LastBusy = 0.0f, AvgBusy = 0.0f, AvgEvents = 0.0f;
            bool Seen = false;
        };
        std::mutex g_TracksM;
        std::vector<std::unique_ptr<Track>>& Tracks() { static std::vector<std::unique_ptr<Track>> t; return t; }
        int g_Unnamed = 0;
        struct TrackOwner {
            Track* T = nullptr;
            ~TrackOwner() {
                if (!T) return;
                std::lock_guard<std::mutex> lock(g_TracksM);
                std::lock_guard<std::mutex> lock2(T->M);
                T->Alive = false;
                T->Open.clear();
            }
        };
        thread_local TrackOwner t_Me;

        // The track named `name` no living thread has (a finished one of that name, else a new one); called with g_TracksM
        Track* TakeTrack(const std::string& name) {
            auto& tracks = Tracks();
            for (int n = 1; n < 1000; n++) {
                const std::string want = n == 1 ? name : name + " " + std::to_string(n);
                Track* free = nullptr;
                bool taken = false;
                for (auto& t : tracks)
                    if (t->Name == want) { if (t->Alive) taken = true; else free = t.get(); }
                if (taken) continue;
                if (free) { std::lock_guard<std::mutex> l(free->M); free->Alive = true; free->Done.clear(); free->Open.clear(); return free; }
                tracks.push_back(std::make_unique<Track>());
                tracks.back()->Name = want;
                return tracks.back().get();
            }
            return nullptr;
        }
        Track& MyTrack() {
            if (!t_Me.T) {
                std::lock_guard<std::mutex> lock(g_TracksM);
                t_Me.T = TakeTrack("Thread " + std::to_string(++g_Unnamed));
            }
            return *t_Me.T;
        }
        inline bool OnMain() { return t_Me.T && t_Me.T->Main; }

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
                ENGINE_INFO("profile: {}{:<{}} {:8.3f} ms {:7.1f} calls {:7.1f} allocs", std::string(n.Depth * 2, ' '), n.Name,
                    34 - n.Depth * 2, n.Total * 1000.0 / frames, n.Calls / frames, n.TotalAllocs / frames);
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

    bool Profiler::Enabled() { return g_Switched.load(std::memory_order_relaxed) || FromEnvironment(); }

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
        if (!on && !FromEnvironment()) {                                // scopes open now end unmeasured
            S().Stack.clear();
            if (t_Me.T) { std::lock_guard<std::mutex> l(t_Me.T->M); t_Me.T->Open.clear(); }
        }
    }

    void Profiler::Reset() {
        auto& s = S();
        for (auto& n : s.Nodes) { n.Frame = 0.0; n.FrameCalls = 0; n.FrameAllocs = 0; n.LastMs = n.AvgMs = n.AvgCalls = n.LastAllocs = n.AvgAllocs = 0.0f; n.Hist.fill(0.0f); }
        s.Timelines.clear();
        s.TimelineHead = 0;
        {
            std::lock_guard<std::mutex> lock(g_TracksM);
            for (auto& t : Tracks()) { std::lock_guard<std::mutex> l(t->M); t->Done.clear(); t->LastBusy = t->AvgBusy = t->AvgEvents = 0.0f; }
        }
        for (auto& g : s.Gpus) { g.LastMs = g.AvgMs = 0.0f; g.Fresh = false; }
        s.FrameHist.fill(0.0f);
        s.Head = s.Filled = 0;
        s.FrameAvg = 0.0f;
        s.Measured = 0;
        s.SkipFrame = true;
    }

    void Profiler::SetThreadName(const char* name) {
        if (!name || !*name) return;
        std::lock_guard<std::mutex> lock(g_TracksM);
        const bool main = std::string(name) == "Main";
        if (t_Me.T) {                                   // renamed: give the old row up
            if (t_Me.T->Name == name) { t_Me.T->Main = main; return; }
            std::lock_guard<std::mutex> l(t_Me.T->M);
            t_Me.T->Alive = false;
            t_Me.T->Open.clear();
        }
        t_Me.T = TakeTrack(name);
        if (t_Me.T) t_Me.T->Main = main;
    }

    void Profiler::Begin(const char* name) {
        const Clock::time_point now = Clock::now();
        Track& tr = MyTrack();
        {
            std::lock_guard<std::mutex> lock(tr.M);
            if (tr.Open.size() < 256) tr.Open.push_back({ name, Now(now), t_Allocs });
        }
        if (!tr.Main) return;                           // only the frame's thread makes the tree
        auto& s = S();
        const int node = FindOrAdd(name, s.Stack.empty() ? -1 : s.Stack.back().Node);
        s.Stack.push_back({ node, now, t_Allocs });
    }

    void Profiler::End() {
        const Clock::time_point now = Clock::now();
        Track& tr = MyTrack();
        {
            std::lock_guard<std::mutex> lock(tr.M);
            if (tr.Open.empty()) goto tree;
            const auto o = tr.Open.back();
            tr.Open.pop_back();
            if (tr.Done.size() < 200000)
                tr.Done.push_back({ o.Name, o.Start, Now(now), (int)tr.Open.size(), (int)(t_Allocs - o.Allocs) });
        }
    tree:
        if (!tr.Main) return;
        auto& s = S();
        if (s.Stack.empty()) return;
        const auto open = s.Stack.back();
        s.Stack.pop_back();
        Node& n = s.Nodes[open.Node];
        const double t = std::chrono::duration<double>(now - open.Start).count();
        n.Total += t;
        n.Calls++;
        n.Frame += t;
        n.FrameCalls++;
        n.FrameAllocs += t_Allocs - open.Allocs;
        n.TotalAllocs += t_Allocs - open.Allocs;
    }

    uint64_t Profiler::ThreadAllocs() { return t_Allocs; }

    Profiler::Memory Profiler::GetMemory() {
        const auto& s = S();
        Memory m;
        m.Live = g_Live.load(std::memory_order_relaxed);
        m.Peak = g_Peak.load(std::memory_order_relaxed);
        m.Allocs = g_Allocs.load(std::memory_order_relaxed);
        m.Frees = g_Frees.load(std::memory_order_relaxed);
        m.Bytes = g_Bytes.load(std::memory_order_relaxed);
        m.FrameAllocs = s.FrameAllocs;
        m.FrameFrees = s.FrameFrees;
        m.FrameBytes = s.FrameBytes;
        m.AvgAllocs = s.AvgAllocs;
        m.AvgBytes = s.AvgBytes;
        return m;
    }

    std::vector<float> Profiler::AllocHistory() {
        const auto& s = S();
        std::vector<float> out((size_t)s.AllocFilled);
        for (int i = 0; i < s.AllocFilled; i++) out[(size_t)i] = s.AllocHist[(s.AllocHead - s.AllocFilled + i + History) % History];
        return out;
    }

    int Profiler::TimelineCount() { return (int)S().Timelines.size(); }
    bool Profiler::GetTimeline(int back, Timeline& out) {
        const auto& s = S();
        const int n = (int)s.Timelines.size();
        if (back < 0 || back >= n) return false;
        out = s.Timelines[(size_t)((s.TimelineHead - 1 - back + 2 * TimelineFrames) % n)];
        return true;
    }
    bool Profiler::SpikeTimeline(const Spike& sp, Timeline& out) {
        for (const auto& [frame, tl] : S().SpikeTimelines) if (frame == sp.Frame) { out = tl; return true; }
        return false;
    }

    std::vector<Profiler::ThreadInfo> Profiler::Threads() {
        std::lock_guard<std::mutex> lock(g_TracksM);
        std::vector<ThreadInfo> out;
        for (const auto& t : Tracks()) {
            if (!t->Seen) continue;
            out.push_back({ t->Name, t->Main, t->Alive, t->LastBusy, t->AvgBusy, t->AvgEvents });
        }
        std::stable_sort(out.begin(), out.end(), [](const ThreadInfo& a, const ThreadInfo& b) { return a.Main > b.Main; });
        return out;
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
        const Clock::time_point frameBegan = s.FrameStart;
        const float frameMs = std::chrono::duration<float, std::milli>(now - s.FrameStart).count();
        s.FrameStart = now;
        if (!t_Me.T || !t_Me.T->Main) {               // the thread that runs frames is "Main", named or not
            bool any = false;
            { std::lock_guard<std::mutex> lock(g_TracksM); for (auto& t : Tracks()) any = any || (t->Main && t->Alive); }
            if (!any) SetThreadName("Main");
        }
        // memory: this frame's share of the counters (always)
        {
            const uint64_t a = g_Allocs.load(std::memory_order_relaxed), f = g_Frees.load(std::memory_order_relaxed),
                           b = g_Bytes.load(std::memory_order_relaxed);
            s.FrameAllocs = (int)(a - s.MemAllocs);
            s.FrameFrees = (int)(f - s.MemFrees);
            s.FrameBytes = (int64_t)(b - s.MemBytes);
            s.MemAllocs = a; s.MemFrees = f; s.MemBytes = b;
            if (s.MemFirst) { s.MemFirst = false; s.FrameAllocs = s.FrameFrees = 0; s.FrameBytes = 0; }
            else {
                s.AvgAllocs += ((float)s.FrameAllocs - s.AvgAllocs) * kAvg;
                s.AvgBytes += ((float)s.FrameBytes - s.AvgBytes) * kAvg;
                s.AllocHist[(size_t)s.AllocHead] = (float)s.FrameAllocs;
                s.AllocHead = (s.AllocHead + 1) % History;
                s.AllocFilled = std::min(s.AllocFilled + 1, History);
            }
        }
        SpikesFromEnvironment();                   // MDB_PROFILE_SPIKES, before anything is measured
        if (!Enabled()) return;
        // the timeline: every thread's events that ended this frame, and the ones still open
        Timeline tl;
        tl.Frame = s.Measured;
        tl.Ms = frameMs;
        const double t0 = Now(frameBegan), t1 = Now(now);
        tl.Seconds = t0;
        {
            std::lock_guard<std::mutex> lock(g_TracksM);
            for (auto& tp : Tracks()) {
                Track& t = *tp;
                std::vector<Track::Ev> done;
                std::vector<Track::OpenEv> open;
                {
                    std::lock_guard<std::mutex> l(t.M);
                    done.swap(t.Done);
                    if (t.Alive) open = t.Open;
                }
                if (done.empty() && open.empty() && !t.Main) {
                    t.LastBusy = 0.0f;
                    t.AvgBusy += (0.0f - t.AvgBusy) * kAvg;
                    t.AvgEvents += (0.0f - t.AvgEvents) * kAvg;
                    continue;
                }
                TimelineRow row;
                row.Thread = t.Name;
                row.Main = t.Main;
                double busy = 0.0;
                for (const auto& e : done) {
                    row.Events.push_back({ e.Name, (float)((e.Start - t0) * 1000.0), (float)((e.End - e.Start) * 1000.0), e.Depth, e.Allocs, false });
                    if (e.Depth == 0) busy += std::max(0.0, std::min(e.End, t1) - std::max(e.Start, t0));
                }
                for (size_t d = 0; d < open.size(); d++) {
                    const auto& o = open[d];
                    row.Events.push_back({ o.Name, (float)((o.Start - t0) * 1000.0), (float)((t1 - o.Start) * 1000.0), (int)d, (int)(t_Allocs - o.Allocs), true });
                    if (d == 0) busy += t1 - std::max(o.Start, t0);
                }
                if (&t != t_Me.T) for (auto& e : row.Events) if (e.Open) e.Allocs = 0;   // another thread's count isn't ours
                std::stable_sort(row.Events.begin(), row.Events.end(), [](const TimelineEvent& a, const TimelineEvent& b) {
                    return a.Start < b.Start || (a.Start == b.Start && a.Depth < b.Depth); });
                row.BusyMs = (float)(busy * 1000.0);
                t.Seen = true;
                t.LastBusy = row.BusyMs;
                t.AvgBusy += (row.BusyMs - t.AvgBusy) * kAvg;
                t.AvgEvents += ((float)row.Events.size() - t.AvgEvents) * kAvg;
                tl.Rows.push_back(std::move(row));
            }
        }
        std::stable_sort(tl.Rows.begin(), tl.Rows.end(), [](const TimelineRow& a, const TimelineRow& b) { return a.Main > b.Main; });
        // the live figures: this frame into each scope's ring and average
        if (s.SkipFrame) {
            s.SkipFrame = false;
            for (auto& n : s.Nodes) { n.Frame = 0.0; n.FrameCalls = 0; n.FrameAllocs = 0; }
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
                    sp.Scopes.push_back({ n.Name, parent, n.Depth, (float)(n.Frame * 1000.0), n.FrameCalls, (int)n.FrameAllocs });
                }
                // its timeline too: the newest spikes' and the worst's are kept
                s.SpikeTimelines.push_back({ sp.Frame, tl });
                const uint64_t worstFrame = (s.SpikeCount == 0 || sp.Ms > s.Worst.Ms) ? sp.Frame : s.Worst.Frame;
                while ((int)s.SpikeTimelines.size() > MaxSpikes + 1) {
                    size_t drop = 0;
                    while (drop < s.SpikeTimelines.size() && s.SpikeTimelines[drop].first == worstFrame) drop++;
                    if (drop >= s.SpikeTimelines.size()) break;
                    s.SpikeTimelines.erase(s.SpikeTimelines.begin() + (long long)drop);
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
                n.LastAllocs = (float)n.FrameAllocs;
                n.AvgAllocs = first ? n.LastAllocs : n.AvgAllocs + (n.LastAllocs - n.AvgAllocs) * kAvg;
                n.Frame = 0.0;
                n.FrameCalls = 0;
                n.FrameAllocs = 0;
            }
            if ((int)s.Timelines.size() < TimelineFrames) s.Timelines.push_back(std::move(tl));
            else s.Timelines[(size_t)s.TimelineHead] = std::move(tl);
            s.TimelineHead = (s.TimelineHead + 1) % TimelineFrames;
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
        {
            const Memory m = GetMemory();
            ENGINE_INFO("profile: heap: {:.1f} MB in use (most {:.1f} MB), {:.0f} allocations a frame ({:.1f} KB)", m.Live / 1048576.0,
                m.Peak / 1048576.0, m.AvgAllocs, m.AvgBytes / 1024.0);
            for (const auto& th : Threads())
                if (!th.Main && th.AvgBusyMs >= 0.01f) ENGINE_INFO("profile: thread: {:<26} {:8.3f} ms busy a frame", th.Name, th.AvgBusyMs);
        }
        for (auto& g : s.Gpus) { g.Total = 0.0; g.Samples = 0; }
        for (auto& n : s.Nodes) { n.Total = 0.0; n.Calls = 0; n.TotalAllocs = 0; }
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
            out.push_back({ n.Name, n.Parent, n.Depth, n.LastMs, n.AvgMs, mx, n.AvgCalls, n.LastAllocs, n.AvgAllocs });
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
        const Memory m = GetMemory();
        std::snprintf(buf, sizeof(buf), "heap: %.1f MB in use (most %.1f MB), %.0f allocations a frame\n", m.Live / 1048576.0, m.Peak / 1048576.0, m.AvgAllocs);
        out += buf;
        for (const auto& th : Threads()) {
            if (th.Main || th.AvgBusyMs < 0.01f) continue;
            std::snprintf(buf, sizeof(buf), "thread: %-28s avg %8.3f busy\n", th.Name.c_str(), th.AvgBusyMs);
            out += buf;
        }
        return out;
    }

    float Profiler::FrameAvgMs() { return S().FrameAvg; }
    uint64_t Profiler::Frames() { return S().Measured; }

} // namespace Engine
