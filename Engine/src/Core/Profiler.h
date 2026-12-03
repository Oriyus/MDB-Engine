#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace Engine {

    // CPU section timer. Scopes (PROFILE_SCOPE) are timed while the profiler is on: with the environment variable
    // MDB_PROFILE=1 (always on; every 300 frames the log gets the average milliseconds per frame of each scope, nested
    // scopes indented under the one they ran inside, plus the whole frame and the GPU stages), or switched on at run
    // time with SetEnabled (the editor's Profiler window, Lua profiler.enabled) for the live figures below. Off, a scope
    // costs one branch. It times the CPU only: GL calls are counted as long as they take to submit (a GPU-bound frame
    // shows up as time in "Swap" or whichever call waits).
    //
    // Threads: a scope on any thread is also an event on that thread's row of the timeline (SetThreadName names the row;
    // the thread named "Main" is the frame's, and only its scopes make the tree of live figures). The last
    // TimelineFrames frames are kept: each row's events that ended in the frame, plus the ones still open at its end.
    // Memory: every C++ allocation (operator new / delete, replaced in Profiler.cpp) is counted, always: live bytes, the
    // peak, allocations and bytes per frame, and per scope (allocations made while it was open, its children's too).
    // C allocations (malloc in C libraries, Lua's allocator, GL drivers) are not seen.
    class Profiler {
    public:
        static bool Enabled();                 // MDB_PROFILE=1, or switched on
        static void SetEnabled(bool on);       // no effect while MDB_PROFILE=1 (always on)
        static bool FromEnvironment();         // MDB_PROFILE=1
        static void Begin(const char* name);   // name: a string literal (kept by pointer)
        static void End();
        static void EndFrame();                // the Application calls it once per frame
        // GPU time of a stage (GpuTimer), averaged per frame and printed as "gpu:" lines in the same report
        static void AddGpu(const char* name, double seconds);
        // This thread's row in the timeline ("Main": the thread that runs frames). A name a living thread already has
        // gets a number (Parallel, Parallel 2...); a finished thread's row is taken by the next one of its name.
        static void SetThreadName(const char* name);

        // Live figures (kept while enabled; cleared when switched on). Averages are exponential over about 60 frames;
        // Max is the most in the last History frames.
        struct Scope {
            const char* Name;
            int Parent, Depth;                 // index into the list (-1 = top level), nesting
            float LastMs, AvgMs, MaxMs, Calls; // Calls: per frame, averaged
            float LastAllocs = 0.0f, AvgAllocs = 0.0f;   // C++ allocations while open, per frame (children's included)
        };
        struct GpuStage { const char* Name; float LastMs, AvgMs; };
        static constexpr int History = 240;
        static std::vector<Scope> Scopes();    // in first-seen order (parents before their children)
        static std::vector<GpuStage> GpuStages();
        // The whole frame's milliseconds over the last History frames, oldest first (fewer at first)
        static std::vector<float> FrameTimes();
        static float FrameAvgMs();
        static uint64_t Frames();              // frames measured since it was switched on
        static void Reset();                   // forget the live figures (not the scopes' names)
        static std::string Report();           // the live figures as text (the Profiler window's Copy, Lua profiler.report)

        // Spike capture: while a threshold is set, a frame slower than it keeps a copy of its own scope times (the live
        // figures only show a spike as the Max). Threshold in ms; kAutoSpikes = twice the average frame and at least
        // 8 ms over it; 0 = off. MDB_PROFILE_SPIKES=auto|<ms> sets it at start (and switches the profiler on) and logs
        // every spike. The newest MaxSpikes are kept, plus the slowest since the last ClearSpikes.
        static constexpr float kAutoSpikes = -1.0f;
        static constexpr int MaxSpikes = 8;
        struct SpikeScope { const char* Name; int Parent, Depth; float Ms; int Calls; int Allocs = 0; };   // Parent: index in Scopes
        struct Spike {
            uint64_t Frame = 0;                // Frames() when it happened
            float Ms = 0.0f, AvgMs = 0.0f;     // the frame, and the average then
            double Seconds = 0.0;              // since the program started
            std::vector<SpikeScope> Scopes;    // that frame's scopes that ran (parents before children)
        };
        static void SetSpikeThreshold(float ms);
        static float SpikeThreshold();         // as set (kAutoSpikes, 0 or ms)
        static float SpikeLimit();             // the frame time that counts as a spike now (0 = off or still settling)
        static std::vector<Spike> Spikes();    // oldest first
        static bool WorstSpike(Spike& out);    // false if none yet
        static uint64_t SpikeCount();          // spikes since the last ClearSpikes (also those no longer kept)
        static void ClearSpikes();
        static std::string SpikeReport(const Spike& s, int maxLines = 0);   // the frame, then its scopes, biggest first

        // ---- the timeline (kept while enabled)
        struct TimelineEvent {
            const char* Name;
            float Start, Ms;                   // Start: ms after the frame began (< 0: it began in an earlier frame)
            int Depth;                         // nesting on its thread
            int Allocs;                        // C++ allocations while it was open
            bool Open;                         // still running when the frame ended (Ms so far)
        };
        struct TimelineRow {
            std::string Thread;
            bool Main = false;
            float BusyMs = 0.0f;               // time inside top-level events within the frame
            std::vector<TimelineEvent> Events; // by start time
        };
        struct Timeline {
            uint64_t Frame = 0;                // Frames() when it was kept
            float Ms = 0.0f;                   // the frame
            double Seconds = 0.0;              // when it began, since the program started
            std::vector<TimelineRow> Rows;     // Main first, then the other threads that did something
        };
        static constexpr int TimelineFrames = 120;
        static int TimelineCount();            // frames kept
        static bool GetTimeline(int back, Timeline& out);   // back 0 = the last frame
        static bool SpikeTimeline(const Spike& s, Timeline& out);   // that spike's frame (false if no longer kept)
        struct ThreadInfo {
            std::string Name;
            bool Main = false, Alive = true;
            float BusyMs = 0.0f, AvgBusyMs = 0.0f;   // last frame, average
            float Events = 0.0f;               // a frame, averaged
        };
        static std::vector<ThreadInfo> Threads();   // every thread that has timed something

        // ---- memory (counted always)
        struct Memory {
            int64_t Live = 0, Peak = 0;        // bytes held by C++ allocations now, the most so far
            uint64_t Allocs = 0, Frees = 0;    // since the program started
            uint64_t Bytes = 0;                // allocated since the program started
            int FrameAllocs = 0, FrameFrees = 0;       // the last frame
            int64_t FrameBytes = 0;
            float AvgAllocs = 0.0f, AvgBytes = 0.0f;   // a frame, averaged over about 60
        };
        static Memory GetMemory();
        static std::vector<float> AllocHistory();     // allocations per frame over the last History frames, oldest first
        static uint64_t ThreadAllocs();               // this thread's allocations so far (a test can bracket some code)
    };

    // Desktop NVIDIA: the GPU's memory in use (by every program) / dedicated (KB) from the driver (NVX_gpu_memory_info);
    // false otherwise (the web, other drivers). Asked at most twice a second.
    bool QueryGpuMemory(int64_t& usedKB, int64_t& totalKB);

    struct ProfileScope {
        bool On;
        explicit ProfileScope(const char* name) : On(Profiler::Enabled()) { if (On) Profiler::Begin(name); }
        ~ProfileScope() { if (On) Profiler::End(); }
        ProfileScope(const ProfileScope&) = delete;
        ProfileScope& operator=(const ProfileScope&) = delete;
    };

} // namespace Engine

#define ENGINE_PROFILE_CAT2(a, b) a##b
#define ENGINE_PROFILE_CAT(a, b) ENGINE_PROFILE_CAT2(a, b)
#define PROFILE_SCOPE(name) ::Engine::ProfileScope ENGINE_PROFILE_CAT(profileScope_, __LINE__)(name)
