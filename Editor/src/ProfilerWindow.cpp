#include "ProfilerWindow.h"
#include "Renderer/RenderStats.h"
#include "Renderer/Texture.h"

#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <functional>

using namespace Engine;

namespace {
    // A bar inside a table cell: share of the frame (0..1)
    void ShareBar(float share, ImU32 color) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = ImGui::GetTextLineHeight();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 255, 255, 18));
        dl->AddRectFilled(p, ImVec2(p.x + w * std::clamp(share, 0.0f, 1.0f), p.y + h), color);
        ImGui::Dummy(ImVec2(w, h));
    }
}

void ProfilerWindow::Draw(bool* open) {
    ImGui::SetNextWindowSize(ImVec2(720, 640), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Profiler###Profiler", open)) {
        ImGui::End();
        return;
    }
    if (!m_WasOpen) {                                       // opening it starts recording
        Profiler::SetEnabled(true);
        m_WasOpen = true;
        static bool asked = false;                          // test hook MDB_PROFILER_TAB=timeline|memory (once)
        if (const char* t = std::getenv("MDB_PROFILER_TAB"); t && !asked) {
            asked = true;
            m_GoTimeline = std::string(t) == "timeline";
            m_GoMemory = std::string(t) == "memory";
        }
    }

    bool rec = Profiler::Enabled();
    ImGui::BeginDisabled(Profiler::FromEnvironment());
    if (ImGui::Checkbox("Record", &rec)) Profiler::SetEnabled(rec);
    ImGui::EndDisabled();
    if (Profiler::FromEnvironment()) ImGui::SetItemTooltip("MDB_PROFILE=1: always on (the log gets a report every 300 frames)");
    ImGui::SameLine();
    ImGui::Checkbox("Freeze", &m_Freeze);
    ImGui::SameLine();
    ImGui::Checkbox("Hide idle", &m_HideIdle);
    ImGui::SetItemTooltip("Leave out scopes that took no time lately");
    ImGui::SameLine();
    if (ImGui::Button("Reset")) Profiler::Reset();
    ImGui::SameLine();
    if (ImGui::Button("Copy")) ImGui::SetClipboardText(Profiler::Report().c_str());
    ImGui::SetItemTooltip("A text report of what is shown, for a bug report or a comparison");

    if (!m_Freeze) {
        m_Scopes = Profiler::Scopes();
        m_Gpu = Profiler::GpuStages();
        m_Frames = Profiler::FrameTimes();
        m_FrameAvg = Profiler::FrameAvgMs();
    }
    ImGui::SameLine();
    if (m_FrameAvg > 0.0f) ImGui::Text("  %.2f ms a frame (%.0f FPS)", m_FrameAvg, 1000.0f / m_FrameAvg);
    else ImGui::TextDisabled("  not recording");

    DrawGraph(m_Frames);
    if (ImGui::BeginTabBar("##proftabs")) {
        if (ImGui::BeginTabItem("CPU")) { DrawScopes(m_Scopes, m_FrameAvg); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("GPU")) { DrawGpu(m_Gpu); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Timeline", nullptr, m_GoTimeline ? ImGuiTabItemFlags_SetSelected : 0)) { DrawTimeline(); ImGui::EndTabItem(); }
        m_GoTimeline = false;
        if (ImGui::BeginTabItem("Memory", nullptr, m_GoMemory ? ImGuiTabItemFlags_SetSelected : 0)) { DrawMemory(); ImGui::EndTabItem(); }
        m_GoMemory = false;
        if (ImGui::BeginTabItem("Frame")) { DrawCounts(); ImGui::EndTabItem(); }
        char spikesTab[48];
        std::snprintf(spikesTab, sizeof(spikesTab), "Spikes (%llu)###spikes", (unsigned long long)Profiler::SpikeCount());
        if (ImGui::BeginTabItem(spikesTab)) { DrawSpikes(); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

// Spike capture (Profiler::SetSpikeThreshold): a frame slower than the limit keeps its own scope times
void ProfilerWindow::DrawSpikes() {
    float setting = Profiler::SpikeThreshold();
    int mode = setting == 0.0f ? 0 : setting < 0.0f ? 1 : 2;
    ImGui::SetNextItemWidth(120);
    if (ImGui::Combo("Capture", &mode, "Off\0Auto\0Over\0")) {
        Profiler::SetSpikeThreshold(mode == 0 ? 0.0f : mode == 1 ? Profiler::kAutoSpikes : std::max(m_SpikeMs, 1.0f));
        setting = Profiler::SpikeThreshold();
    }
    ImGui::SetItemTooltip("Auto: twice the average frame, and at least 8 ms over it");
    if (mode == 2) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120);
        m_SpikeMs = setting > 0.0f ? setting : m_SpikeMs;
        if (ImGui::DragFloat("ms", &m_SpikeMs, 0.1f, 1.0f, 1000.0f, "%.1f ms")) Profiler::SetSpikeThreshold(std::max(m_SpikeMs, 1.0f));
    }
    ImGui::SameLine();
    const float limit = Profiler::SpikeLimit();
    if (mode == 0) ImGui::TextDisabled("  off");
    else if (limit <= 0.0f) ImGui::TextDisabled("  settling (the average needs 60 frames)");
    else ImGui::Text("  frames over %.1f ms: %llu", limit, (unsigned long long)Profiler::SpikeCount());
    ImGui::SameLine();
    if (ImGui::Button("Clear")) { Profiler::ClearSpikes(); m_SpikeSel = -1; }

    std::vector<Profiler::Spike> list = Profiler::Spikes();
    Profiler::Spike worst;
    const bool hasWorst = Profiler::WorstSpike(worst);
    if (list.empty()) { ImGui::TextDisabled("No spikes yet."); return; }
    // the newest first, then the slowest since Clear; -1 = the newest
    ImGui::BeginChild("##spikelist", ImVec2(220, 0), ImGuiChildFlags_Border);
    const Profiler::Spike* shown = nullptr;
    if (hasWorst) {
        char label[64];
        std::snprintf(label, sizeof(label), "Slowest: %.1f ms (#%llu)", worst.Ms, (unsigned long long)worst.Frame);
        if (ImGui::Selectable(label, m_SpikeSel == -2)) m_SpikeSel = -2;
        if (m_SpikeSel == -2) shown = &worst;
        ImGui::Separator();
    }
    for (int i = (int)list.size() - 1; i >= 0; i--) {
        char label[64];
        std::snprintf(label, sizeof(label), "%.1f ms  frame %llu  (%.0f s)##%d", list[(size_t)i].Ms, (unsigned long long)list[(size_t)i].Frame,
                      list[(size_t)i].Seconds, i);
        const bool sel = m_SpikeSel == i || (m_SpikeSel == -1 && i == (int)list.size() - 1);
        if (ImGui::Selectable(label, sel)) m_SpikeSel = i;
        if (sel) shown = &list[(size_t)i];
    }
    if (!shown || (m_SpikeSel >= (int)list.size())) shown = &list.back();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##spike", ImVec2(0, 0), ImGuiChildFlags_Border);
    ImGui::Text("Frame %llu: %.2f ms (the average was %.2f)", (unsigned long long)shown->Frame, shown->Ms, shown->AvgMs);
    if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(Profiler::SpikeReport(*shown).c_str());
    ImGui::SameLine();
    {
        Profiler::Timeline tl;
        const bool has = Profiler::SpikeTimeline(*shown, tl);
        ImGui::BeginDisabled(!has);
        if (ImGui::SmallButton("Show timeline") && has) { m_Timeline = tl; m_TimelinePinned = true; m_GoTimeline = true; m_TlZoom = 0.0f; }
        ImGui::EndDisabled();
        if (!has) ImGui::SetItemTooltip("Its timeline is no longer kept");
    }
    if (ImGui::BeginTable("##spikescopes", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Scope", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("share", ImGuiTableColumnFlags_WidthFixed, 110);
        ImGui::TableHeadersRow();
        const auto& sc = shown->Scopes;
        std::vector<std::vector<int>> kids(sc.size() + 1);
        for (int i = 0; i < (int)sc.size(); i++) kids[sc[(size_t)i].Parent < 0 ? sc.size() : (size_t)sc[(size_t)i].Parent].push_back(i);
        for (auto& kk : kids) std::stable_sort(kk.begin(), kk.end(), [&](int a, int b) { return sc[(size_t)a].Ms > sc[(size_t)b].Ms; });
        std::function<void(size_t)> rows = [&](size_t parent) {
            for (int i : kids[parent]) {
                const auto& s = sc[(size_t)i];
                if (s.Ms < 0.001f) continue;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const bool leaf = kids[(size_t)i].empty();
                const bool openNode = ImGui::TreeNodeEx((void*)(intptr_t)(i + 1), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanFullWidth |
                    (leaf ? ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen : 0), "%s", s.Name);
                ImGui::TableNextColumn();
                ImGui::Text("%.3f", s.Ms);
                ImGui::TableNextColumn();
                ShareBar(shown->Ms > 0.0f ? s.Ms / shown->Ms : 0.0f, IM_COL32(230, 110, 80, 200));
                if (openNode && !leaf) { rows((size_t)i); ImGui::TreePop(); }
            }
        };
        rows(sc.size());
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

void ProfilerWindow::DrawGraph(const std::vector<float>& frames) {
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = std::clamp(ImGui::GetContentRegionAvail().y * 0.22f, 36.0f, 90.0f);   // leave room for the table
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(20, 22, 26, 255));
    float top = 33.4f;
    for (float f : frames) top = std::max(top, f * 1.1f);
    auto yOf = [&](float ms) { return p.y + h - h * std::min(ms / top, 1.0f); };
    for (float line : { 16.7f, 33.3f }) {
        if (line > top) continue;
        dl->AddLine(ImVec2(p.x, yOf(line)), ImVec2(p.x + w, yOf(line)), IM_COL32(255, 255, 255, 40));
        char t[16];
        std::snprintf(t, sizeof(t), "%.1f ms", line);
        dl->AddText(ImVec2(p.x + 4, yOf(line) + 1), IM_COL32(255, 255, 255, 90), t);
    }
    const int n = (int)frames.size();
    const float bw = w / (float)Profiler::History;
    for (int i = 0; i < n; i++) {
        const float x = p.x + w - (n - i) * bw;
        const float ms = frames[(size_t)i];
        const ImU32 c = ms > 33.3f ? IM_COL32(230, 90, 80, 255) : ms > 16.7f ? IM_COL32(230, 190, 80, 255) : IM_COL32(110, 200, 120, 255);
        dl->AddRectFilled(ImVec2(x, yOf(ms)), ImVec2(x + std::max(bw - 1.0f, 1.0f), p.y + h), c);
    }
    ImGui::InvisibleButton("##framegraph", ImVec2(w, h));
    if (ImGui::IsItemHovered() && n > 0) {
        const int i = n - 1 - (int)((p.x + w - ImGui::GetIO().MousePos.x) / bw);
        if (i >= 0 && i < n) {
            const int back = n - 1 - i;
            ImGui::SetTooltip("%.2f ms (%d frames ago)%s", frames[(size_t)i], back, back < Profiler::TimelineCount() ? "\nclick: its timeline" : "");
            if (ImGui::IsItemClicked() && back < Profiler::TimelineCount() && Profiler::GetTimeline(back, m_Timeline)) {
                m_TimelinePinned = true;
                m_GoTimeline = true;
                m_TlZoom = 0.0f;
                m_Freeze = true;                   // the graph stays as it was, so the frame picked stays in view
            }
        }
    }
    if (m_TimelinePinned && !m_Timeline.Rows.empty()) {   // the frame picked, marked on the graph
        const int back = (int)(Profiler::Frames() - 1 - m_Timeline.Frame);
        if (back >= 0 && back < n) {
            const float x = p.x + w - (back + 1) * bw;
            dl->AddRect(ImVec2(x - 1, p.y), ImVec2(x + std::max(bw, 2.0f) + 1, p.y + h), IM_COL32(255, 255, 255, 220));
        }
    }
}

void ProfilerWindow::DrawScopes(const std::vector<Profiler::Scope>& scopes, float frameMs) {
    if (scopes.empty()) { ImGui::TextDisabled("No scopes measured yet (record, then let a few frames run)"); return; }
    if (!ImGui::BeginTable("##scopes", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
                           ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Scope", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Avg ms", ImGuiTableColumnFlags_WidthFixed, 64);
    ImGui::TableSetupColumn("Max ms", ImGuiTableColumnFlags_WidthFixed, 64);
    ImGui::TableSetupColumn("Last ms", ImGuiTableColumnFlags_WidthFixed, 64);
    ImGui::TableSetupColumn("Calls", ImGuiTableColumnFlags_WidthFixed, 50);
    ImGui::TableSetupColumn("Allocs", ImGuiTableColumnFlags_WidthFixed, 56);
    ImGui::TableSetupColumn("Share", ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableHeadersRow();
    std::vector<std::vector<int>> children(scopes.size() + 1);   // last = the top level
    for (int i = 0; i < (int)scopes.size(); i++) {
        if (m_HideIdle && scopes[(size_t)i].MaxMs < 0.0005f && scopes[(size_t)i].AvgMs < 0.0005f) continue;
        children[scopes[(size_t)i].Parent < 0 ? scopes.size() : (size_t)scopes[(size_t)i].Parent].push_back(i);
    }
    for (auto& c : children)   // biggest first
        std::stable_sort(c.begin(), c.end(), [&](int a, int b) { return scopes[(size_t)a].AvgMs > scopes[(size_t)b].AvgMs; });
    std::function<void(int)> row = [&](int i) {
        const auto& s = scopes[(size_t)i];
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const bool leaf = children[(size_t)i].empty();
        const bool openNode = ImGui::TreeNodeEx((void*)(intptr_t)i, (leaf ? ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen : 0) |
                                                ImGuiTreeNodeFlags_SpanFullWidth | (s.Depth < 2 ? ImGuiTreeNodeFlags_DefaultOpen : 0), "%s", s.Name);
        ImGui::TableNextColumn(); ImGui::Text("%.3f", s.AvgMs);
        ImGui::TableNextColumn(); ImGui::Text("%.3f", s.MaxMs);
        ImGui::TableNextColumn(); ImGui::Text("%.3f", s.LastMs);
        ImGui::TableNextColumn(); ImGui::Text("%.1f", s.Calls);
        ImGui::TableNextColumn();
        if (s.AvgAllocs >= 0.05f) ImGui::Text("%.0f", s.AvgAllocs); else ImGui::TextDisabled("-");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("C++ allocations a frame while this scope was open (its children's included)");
        ImGui::TableNextColumn(); ShareBar(frameMs > 0.0f ? s.AvgMs / frameMs : 0.0f, IM_COL32(90, 150, 230, 200));
        if (openNode && !leaf) {
            for (int c : children[(size_t)i]) row(c);
            ImGui::TreePop();
        }
    };
    for (int i : children.back()) row(i);
    ImGui::EndTable();
}

namespace {
    ImU32 NameColor(const char* name) {                // a steady colour per scope name
        uint32_t h = 2166136261u;
        for (const char* c = name; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
        const float hue = (h % 360) / 360.0f;
        float r, g, b;
        ImGui::ColorConvertHSVtoRGB(hue, 0.45f, 0.78f, r, g, b);
        return IM_COL32((int)(r * 255), (int)(g * 255), (int)(b * 255), 255);
    }
    std::string Bytes(double b) {
        char t[32];
        if (std::fabs(b) >= 1024.0 * 1024.0) std::snprintf(t, sizeof(t), "%.1f MB", b / (1024.0 * 1024.0));
        else if (std::fabs(b) >= 1024.0) std::snprintf(t, sizeof(t), "%.1f KB", b / 1024.0);
        else std::snprintf(t, sizeof(t), "%.0f B", b);
        return t;
    }
}

void ProfilerWindow::DrawTimeline() {
    if (!m_TimelinePinned && !m_Freeze) Profiler::GetTimeline(0, m_Timeline);
    const Profiler::Timeline& tl = m_Timeline;
    if (tl.Rows.empty()) { ImGui::TextDisabled("No frame kept yet (record, then let a few frames run)"); return; }
    ImGui::Text("Frame %llu: %.2f ms", (unsigned long long)tl.Frame, tl.Ms);
    ImGui::SameLine();
    if (m_TimelinePinned) { if (ImGui::SmallButton("Latest")) { m_TimelinePinned = false; m_Freeze = false; m_TlZoom = 0.0f; } }
    else ImGui::TextDisabled("(the last frame; click the graph for another)");
    ImGui::SameLine();
    if (ImGui::SmallButton("Fit")) m_TlZoom = 0.0f;
    // the busy time of each thread
    ImGui::SameLine();
    std::string busy;
    for (const auto& r : tl.Rows) { char t[96]; std::snprintf(t, sizeof(t), "  %s %.1f", r.Thread.c_str(), r.BusyMs); busy += t; }
    ImGui::TextDisabled("busy ms:%s", busy.c_str());

    constexpr float kLabelW = 120.0f, kBarH = 17.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float W = ImGui::GetContentRegionAvail().x, viewW = std::max(W - kLabelW, 50.0f);
    // the span shown: from the earliest start (an event begun before the frame) to the frame's end
    float lo = 0.0f, hi = std::max(tl.Ms, 0.01f);
    for (const auto& r : tl.Rows) for (const auto& e : r.Events) lo = std::min(lo, std::max(e.Start, -tl.Ms));
    if (m_TlZoom <= 0.0f) { m_TlZoom = viewW / (hi - lo); m_TlPan = lo; }
    float totalH = 22.0f;
    std::vector<int> depth(tl.Rows.size(), 0);
    for (size_t i = 0; i < tl.Rows.size(); i++) {
        for (const auto& e : tl.Rows[i].Events) depth[i] = std::max(depth[i], e.Depth);
        totalH += (depth[i] + 1) * kBarH + 6.0f;
    }
    ImGui::InvisibleButton("##timeline", ImVec2(W, std::max(totalH, ImGui::GetContentRegionAvail().y)));
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    auto xOf = [&](float ms) { return p0.x + kLabelW + (ms - m_TlPan) * m_TlZoom; };
    if (hovered && ImGui::GetIO().MouseWheel != 0.0f) {      // zoom about the pointer
        const float at = m_TlPan + (mouse.x - p0.x - kLabelW) / m_TlZoom;
        m_TlZoom = std::clamp(m_TlZoom * (ImGui::GetIO().MouseWheel > 0 ? 1.25f : 0.8f), 1.0f, 200000.0f);
        m_TlPan = at - (mouse.x - p0.x - kLabelW) / m_TlZoom;
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) m_TlPan -= ImGui::GetIO().MouseDelta.x / m_TlZoom;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float x0 = p0.x + kLabelW, x1 = p0.x + W;
    dl->PushClipRect(ImVec2(p0.x, p0.y), ImVec2(x1, p0.y + totalH), true);
    // ruler: ticks about 80 px apart
    float step = 0.001f;
    while (step * m_TlZoom < 80.0f) step *= (std::fmod(std::log10(step) + 100.0f, 1.0f) < 0.15f ? 2.0f : 2.5f);
    for (float t = std::floor(m_TlPan / step) * step; xOf(t) < x1; t += step) {
        if (xOf(t) < x0) continue;
        dl->AddLine(ImVec2(xOf(t), p0.y + 14), ImVec2(xOf(t), p0.y + totalH), IM_COL32(255, 255, 255, 18));
        char lab[24];
        std::snprintf(lab, sizeof(lab), "%g ms", std::round(t * 1000.0f) / 1000.0f);
        dl->AddText(ImVec2(xOf(t) + 2, p0.y), IM_COL32(170, 170, 170, 255), lab);
    }
    // the frame's start and end
    for (float t : { 0.0f, tl.Ms })
        if (xOf(t) >= x0 && xOf(t) <= x1) dl->AddLine(ImVec2(xOf(t), p0.y + 14), ImVec2(xOf(t), p0.y + totalH), IM_COL32(255, 90, 80, 160), 1.5f);
    float y = p0.y + 22.0f;
    const Profiler::TimelineEvent* tip = nullptr;
    const Profiler::TimelineRow* tipRow = nullptr;
    for (size_t i = 0; i < tl.Rows.size(); i++) {
        const auto& r = tl.Rows[i];
        const float rowH = (depth[i] + 1) * kBarH;
        dl->AddRectFilled(ImVec2(p0.x, y - 2), ImVec2(x1, y + rowH + 2), i % 2 ? IM_COL32(255, 255, 255, 8) : IM_COL32(0, 0, 0, 30));
        dl->AddText(ImVec2(p0.x + 4, y + 1), r.Main ? IM_COL32(255, 255, 255, 255) : IM_COL32(200, 200, 200, 255), r.Thread.c_str());
        dl->PushClipRect(ImVec2(x0, y - 2), ImVec2(x1, y + rowH + 2), true);
        for (const auto& e : r.Events) {
            const float a = xOf(e.Start), b = std::max(xOf(e.Start + e.Ms), a + 1.0f);
            if (b < x0 || a > x1) continue;
            const float top = y + e.Depth * kBarH;
            const ImU32 c = NameColor(e.Name);
            dl->AddRectFilled(ImVec2(a, top), ImVec2(b, top + kBarH - 2), c, 2.0f);
            if (e.Open) dl->AddRect(ImVec2(a, top), ImVec2(b, top + kBarH - 2), IM_COL32(255, 255, 255, 200), 2.0f);
            if (b - a > 30.0f) {
                dl->PushClipRect(ImVec2(std::max(a, x0), top), ImVec2(std::min(b, x1), top + kBarH), true);
                dl->AddText(ImVec2(std::max(a, x0) + 3, top + 1), IM_COL32(15, 15, 20, 255), e.Name);
                dl->PopClipRect();
            }
            if (hovered && mouse.x >= a && mouse.x <= b && mouse.y >= top && mouse.y < top + kBarH) { tip = &e; tipRow = &r; }
        }
        dl->PopClipRect();
        y += rowH + 6.0f;
    }
    dl->PopClipRect();
    if (tip)
        ImGui::SetTooltip("%s\n%.3f ms%s, from %.3f ms\n%s, depth %d%s", tip->Name, tip->Ms, tip->Open ? " so far (still running)" : "",
                          tip->Start, tipRow->Thread.c_str(), tip->Depth,
                          tip->Allocs > 0 ? ("\n" + std::to_string(tip->Allocs) + " C++ allocations").c_str() : "");
}

void ProfilerWindow::DrawMemory() {
    const Profiler::Memory m = Profiler::GetMemory();
    if (ImGui::BeginTable("##mem", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        auto line = [](const char* name, const std::string& v) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(name);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(v.c_str());
        };
        char t[64];
        line("C++ heap in use", Bytes((double)m.Live));
        line("  the most so far", Bytes((double)m.Peak));
        std::snprintf(t, sizeof(t), "%d (average %.0f)", m.FrameAllocs, m.AvgAllocs);
        line("Allocations last frame", t);
        std::snprintf(t, sizeof(t), "%d", m.FrameFrees);
        line("Frees last frame", t);
        line("Bytes allocated last frame", Bytes((double)m.FrameBytes) + " (average " + Bytes(m.AvgBytes) + ")");
        std::snprintf(t, sizeof(t), "%llu", (unsigned long long)m.Allocs);
        line("Allocations since start", t);
        int64_t used = 0, total = 0;
        if (QueryGpuMemory(used, total)) line("GPU memory in use (every program)", Bytes(used * 1024.0) + " of " + Bytes(total * 1024.0));
        line("Textures on the GPU", Bytes((double)Texture2D::GpuBytes()));
        ImGui::EndTable();
    }
    // allocations a frame
    const auto hist = Profiler::AllocHistory();
    const float w = ImGui::GetContentRegionAvail().x, h = 60.0f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(20, 22, 26, 255));
    float top = 10.0f;
    for (float f : hist) top = std::max(top, f * 1.1f);
    const float bw = w / (float)Profiler::History;
    for (size_t i = 0; i < hist.size(); i++) {
        const float x = p.x + w - (hist.size() - i) * bw;
        dl->AddRectFilled(ImVec2(x, p.y + h - h * std::min(hist[i] / top, 1.0f)), ImVec2(x + std::max(bw - 1.0f, 1.0f), p.y + h), IM_COL32(120, 170, 230, 255));
    }
    char lab[48];
    std::snprintf(lab, sizeof(lab), "allocations a frame (top %.0f)", top);
    dl->AddText(ImVec2(p.x + 4, p.y + 2), IM_COL32(255, 255, 255, 120), lab);
    ImGui::Dummy(ImVec2(w, h));
    // the scopes that allocate most
    std::vector<Profiler::Scope> sc = m_Scopes;
    sc.erase(std::remove_if(sc.begin(), sc.end(), [](const Profiler::Scope& s) { return s.AvgAllocs < 0.5f; }), sc.end());
    std::stable_sort(sc.begin(), sc.end(), [](const Profiler::Scope& a, const Profiler::Scope& b) { return a.AvgAllocs > b.AvgAllocs; });
    if (sc.empty()) { ImGui::TextDisabled("No scope allocates (or not recording)"); return; }
    if (ImGui::BeginTable("##memscopes", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Scope (its children included)", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Allocs a frame", ImGuiTableColumnFlags_WidthFixed, 100);
        ImGui::TableSetupColumn("Last", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableHeadersRow();
        for (const auto& s : sc) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (s.Parent >= 0 && s.Parent < (int)m_Scopes.size()) ImGui::Text("%s  (in %s)", s.Name, m_Scopes[(size_t)s.Parent].Name);
            else ImGui::TextUnformatted(s.Name);
            ImGui::TableNextColumn(); ImGui::Text("%.1f", s.AvgAllocs);
            ImGui::TableNextColumn(); ImGui::Text("%.0f", s.LastAllocs);
        }
        ImGui::EndTable();
    }
}

void ProfilerWindow::DrawGpu(const std::vector<Profiler::GpuStage>& stages) {
#ifdef __EMSCRIPTEN__
    ImGui::TextDisabled("The web build has no GPU timer queries");
    return;
#endif
    if (stages.empty()) { ImGui::TextDisabled("No GPU stages yet (they arrive a few frames after recording starts)"); return; }
    float total = 0.0f;
    for (const auto& g : stages) if (std::string(g.Name).rfind("GPU frame", 0) == 0) total = g.AvgMs;
    if (!ImGui::BeginTable("##gpu", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit)) return;
    ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Avg ms", ImGuiTableColumnFlags_WidthFixed, 64);
    ImGui::TableSetupColumn("Last ms", ImGuiTableColumnFlags_WidthFixed, 64);
    ImGui::TableSetupColumn("Share", ImGuiTableColumnFlags_WidthFixed, 140);
    ImGui::TableHeadersRow();
    for (const auto& g : stages) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); ImGui::TextUnformatted(g.Name);
        ImGui::TableNextColumn(); ImGui::Text("%.3f", g.AvgMs);
        ImGui::TableNextColumn(); ImGui::Text("%.3f", g.LastMs);
        ImGui::TableNextColumn(); ShareBar(total > 0.0f ? g.AvgMs / total : 0.0f, IM_COL32(200, 130, 230, 200));
    }
    ImGui::EndTable();
    ImGui::TextDisabled("Each stage is the GPU time from the mark before it to its own (timestamps, read three frames later).");
}

void ProfilerWindow::DrawCounts() {
    const auto& c = RenderStats::LastFrame;
    if (!ImGui::BeginTable("##counts", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) return;
    auto line = [](const char* name, const char* fmt, double v) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); ImGui::TextUnformatted(name);
        ImGui::TableNextColumn(); ImGui::Text(fmt, v);
    };
    line("Draw calls", "%.0f", c.DrawCalls);
    line("Triangles", "%.0f", c.Triangles);
    line("Instances", "%.0f", c.Instances);
    line("Culled parts", "%.0f", c.Culled);
    line("Lights seen / total", "%.0f", c.LightsVisible);
    line("Lights total", "%.0f", c.Lights);
    line("Shadow atlas lights", "%.0f", c.AtlasLights);
    line("Sun cascades drawn", "%.0f", c.SunCascadesDrawn);
    line("Grass clumps", "%.0f", c.Foliage);
    line("Particles", "%.0f", c.Particles);
    line("Decals", "%.0f", c.Decals);
    line("Occlusion culled", "%.0f", c.OcclusionCulled);
    line("GPU scene parts", "%.0f", c.GpuSceneParts);
    line("  drawn by the lit pass", "%.0f", c.GpuSceneDrawn);
    line("Textures on the GPU (MB)", "%.1f", Texture2D::GpuBytes() / (1024.0 * 1024.0));
    line("  of it compressed (MB)", "%.1f", Texture2D::CompressedBytes() / (1024.0 * 1024.0));
    ImGui::EndTable();
}

void ProfilerWindow::Closed() {
    if (!m_WasOpen) return;
    m_WasOpen = false;
    Profiler::SetEnabled(false);
}
