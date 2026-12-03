#pragma once
#include "Core/Profiler.h"
#include <string>
#include <vector>

// The Profiler window (Window > Profiler): the engine's PROFILE_SCOPE timings live. Record switches the profiler on
// (Profiler::SetEnabled; always on with MDB_PROFILE=1); a graph of the last 240 frame times (16.7 / 33.3 ms lines),
// the CPU scopes as a tree (average, most in the window, last frame, calls per frame, share of the frame), the GPU
// time of each render stage (GL timestamp queries, three frames late; desktop only) and the frame's render counts and
// texture memory. Freeze holds what is shown; Copy puts Profiler::Report on the clipboard. Opening it starts
// recording, closing it stops it.
class ProfilerWindow {
public:
    void Draw(bool* open);
    void Closed();                             // called while the window is not shown: stops recording once it closes

private:
    void DrawGraph(const std::vector<float>& frames);
    void DrawScopes(const std::vector<Engine::Profiler::Scope>& scopes, float frameMs);
    void DrawGpu(const std::vector<Engine::Profiler::GpuStage>& stages);
    void DrawCounts();
    void DrawSpikes();
    float m_SpikeMs = 33.3f;                   // the "Over" setting
    int m_SpikeSel = -1;                       // the spike shown: -1 the newest, -2 the slowest, else its index

    bool m_Freeze = false, m_HideIdle = true, m_WasOpen = false;
    std::vector<Engine::Profiler::Scope> m_Scopes;     // what is shown (kept while frozen)
    std::vector<Engine::Profiler::GpuStage> m_Gpu;
    std::vector<float> m_Frames;
    float m_FrameAvg = 0.0f;
};
