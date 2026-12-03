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

        // Live figures (kept while enabled; cleared when switched on). Averages are exponential over about 60 frames;
        // Max is the most in the last History frames.
        struct Scope {
            const char* Name;
            int Parent, Depth;                 // index into the list (-1 = top level), nesting
            float LastMs, AvgMs, MaxMs, Calls; // Calls: per frame, averaged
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
    };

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
