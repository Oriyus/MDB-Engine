#pragma once
#include <imgui.h>

namespace Engine {

    // The Game's profiler overlay (F3, or MDB_PROFILER_OVERLAY=1): drawn straight into a draw list in the top-right
    // corner of `size` (no ImGui window: it takes no input), from the Profiler's live figures. The frame graph of the
    // last 240 frames (spikes red), the average / worst frame, the biggest CPU scopes, the GPU stages, and the latest
    // spike's own breakdown (spike capture: Profiler::SetSpikeThreshold). `scale` multiplies the sizes (window DPI).
    void DrawProfilerOverlay(ImDrawList* dl, const ImVec2& size, float scale = 1.0f);

} // namespace Engine
