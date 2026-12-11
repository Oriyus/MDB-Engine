#pragma once
// Small ImGui helpers shared by the editor's windows
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>

// The width left on this line as if the window always had its vertical scrollbar. For sizes that set a height from
// the width (a square plot, a preview): sized from the plain width, a panel whose content is about as tall as the
// panel flickers every frame (the scrollbar comes and takes width -> the content gets shorter -> the scrollbar goes
// -> the content gets taller -> ...).
inline float StableAvailWidth() {
    const ImGuiWindow* w = ImGui::GetCurrentWindow();
    float avail = ImGui::GetContentRegionAvail().x;
    if (!w->ScrollbarY && !(w->Flags & ImGuiWindowFlags_NoScrollbar)) avail -= ImGui::GetStyle().ScrollbarSize;
    return std::max(avail, 1.0f);
}
