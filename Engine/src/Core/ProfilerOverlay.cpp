#include "Core/ProfilerOverlay.h"
#include "Core/Profiler.h"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <string>
#include <vector>

namespace Engine {

    void DrawProfilerOverlay(ImDrawList* dl, const ImVec2& size, float scale) {
        if (!dl) return;
        ImFont* font = ImGui::GetFont();
        const float fs = 15.0f * scale;
        const float line = fs * 1.25f;
        const float w = 360.0f * scale, pad = 8.0f * scale;
        const float x0 = size.x - w - 10.0f * scale;
        float y = 10.0f * scale + pad;

        // the text first, so the panel behind it can be sized: a name and up to two right-aligned numbers per line
        struct Line { std::string A, B, C; ImU32 Color; float Indent = 0.0f; };
        std::vector<Line> lines;
        char b1[64], b2[64];
        const ImU32 white = IM_COL32(235, 235, 240, 255), dim = IM_COL32(150, 156, 168, 255), warm = IM_COL32(255, 200, 120, 255),
                    red = IM_COL32(255, 110, 90, 255);
        auto ms = [](char* buf, float v) { std::snprintf(buf, 64, "%.2f", v); return std::string(buf); };
        const std::vector<float> frames = Profiler::FrameTimes();
        float worst = 0.0f;
        for (float f : frames) worst = std::max(worst, f);
        const float avg = Profiler::FrameAvgMs();
        std::snprintf(b1, sizeof(b1), "Frame %.2f ms (%.0f FPS)", avg, avg > 0.0f ? 1000.0f / avg : 0.0f);
        std::snprintf(b2, sizeof(b2), "worst %.1f", worst);
        lines.push_back({ b1, "", b2, white });

        // the biggest scopes: top-level ones by average, each followed by its own biggest children (at most 4), 11 lines
        const auto scopes = Profiler::Scopes();
        auto biggest = [&](int parent) {
            std::vector<int> v;
            for (int i = 0; i < (int)scopes.size(); i++) if (scopes[(size_t)i].Parent == parent && scopes[(size_t)i].AvgMs >= 0.01f) v.push_back(i);
            std::stable_sort(v.begin(), v.end(), [&](int a, int b) { return scopes[(size_t)a].AvgMs > scopes[(size_t)b].AvgMs; });
            return v;
        };
        std::vector<int> order;
        for (int top : biggest(-1)) {
            if (order.size() >= 11) break;
            order.push_back(top);
            auto kids = biggest(top);
            for (size_t k = 0; k < kids.size() && k < 4 && order.size() < 11; k++) order.push_back(kids[k]);
        }
        lines.push_back({ "CPU", "avg", "max", dim });
        for (int i : order) {
            const auto& s = scopes[(size_t)i];
            lines.push_back({ s.Name, ms(b1, s.AvgMs), ms(b2, s.MaxMs), white, s.Depth * 12.0f * scale });
        }
        auto gpu = Profiler::GpuStages();
        if (!gpu.empty()) {
            std::stable_sort(gpu.begin(), gpu.end(), [](const auto& a, const auto& b) { return a.AvgMs > b.AvgMs; });
            lines.push_back({ "GPU", "avg", "last", dim });
            for (size_t i = 0; i < gpu.size() && i < 6; i++) lines.push_back({ gpu[i].Name, ms(b1, gpu[i].AvgMs), ms(b2, gpu[i].LastMs), white });
        }
        // other threads that were busy lately, and the C++ heap
        for (const auto& th : Profiler::Threads()) {
            if (th.Main || th.AvgBusyMs < 0.05f) continue;
            std::snprintf(b1, sizeof(b1), "Thread %s", th.Name.c_str());
            lines.push_back({ b1, ms(b2, th.AvgBusyMs), "", dim });
        }
        {
            const Profiler::Memory m = Profiler::GetMemory();
            std::snprintf(b1, sizeof(b1), "Heap %.1f MB", m.Live / (1024.0 * 1024.0));
            std::snprintf(b2, sizeof(b2), "%.0f allocs/frame", m.AvgAllocs);
            lines.push_back({ b1, "", b2, dim });
        }
        const float limit = Profiler::SpikeLimit();
        const auto spikes = Profiler::Spikes();
        if (Profiler::SpikeThreshold() != 0.0f) {
            if (limit > 0.0f) {
                std::snprintf(b1, sizeof(b1), "Spikes over %.1f ms", limit);
                lines.push_back({ b1, "", std::to_string(Profiler::SpikeCount()), warm });
            }
            else lines.push_back({ "Spikes: settling...", "", "", warm });
            if (!spikes.empty()) {
                const Profiler::Spike& sp = spikes.back();
                std::snprintf(b1, sizeof(b1), "Last: frame %llu", (unsigned long long)sp.Frame);
                std::snprintf(b2, sizeof(b2), "%.1f ms", sp.Ms);
                lines.push_back({ b1, "", b2, red });
                // its biggest scopes, any depth (the leaves say most)
                std::vector<int> big;
                for (int i = 0; i < (int)sp.Scopes.size(); i++) big.push_back(i);
                std::stable_sort(big.begin(), big.end(), [&](int a, int b) { return sp.Scopes[(size_t)a].Ms > sp.Scopes[(size_t)b].Ms; });
                if (big.size() > 6) big.resize(6);
                for (int i : big) {
                    const auto& s = sp.Scopes[(size_t)i];
                    std::string name = s.Name;
                    if (s.Parent >= 0) name = std::string(sp.Scopes[(size_t)s.Parent].Name) + " > " + name;
                    lines.push_back({ name, "", ms(b2, s.Ms), white, 12.0f * scale });
                }
            }
        }
        lines.push_back({ "F3 hides this", "", "", dim });

        const float graphH = 48.0f * scale;
        const float h = pad * 2.0f + graphH + 6.0f * scale + line * (float)lines.size();
        dl->AddRectFilled(ImVec2(x0, 10.0f * scale), ImVec2(x0 + w, 10.0f * scale + h), IM_COL32(12, 14, 20, 205), 6.0f * scale);

        // the frame graph: one bar a frame, scaled to 33 ms (or the worst), lines at 16.7 / 33.3 ms and the spike limit
        const float gx = x0 + pad, gw = w - pad * 2.0f;
        const float top = std::max(33.4f, worst * 1.05f);
        dl->AddRectFilled(ImVec2(gx, y), ImVec2(gx + gw, y + graphH), IM_COL32(30, 33, 42, 220));
        const int n = (int)frames.size();
        const float bw = gw / (float)Profiler::History;
        for (int i = 0; i < n; i++) {
            const float f = frames[(size_t)i];
            const float bx = gx + gw - (float)(n - i) * bw;
            const float bh = std::min(1.0f, f / top) * graphH;
            const ImU32 c = limit > 0.0f && f > limit ? red : f > 33.3f ? IM_COL32(230, 90, 70, 255)
                          : f > 16.7f ? IM_COL32(230, 200, 80, 255) : IM_COL32(90, 200, 110, 255);
            dl->AddRectFilled(ImVec2(bx, y + graphH - bh), ImVec2(bx + std::max(bw, 1.0f), y + graphH), c);
        }
        auto mark = [&](float v, ImU32 c) {
            if (v <= 0.0f || v >= top) return;
            const float ly = y + graphH - v / top * graphH;
            dl->AddLine(ImVec2(gx, ly), ImVec2(gx + gw, ly), c);
        };
        mark(16.7f, IM_COL32(255, 255, 255, 60));
        mark(33.3f, IM_COL32(255, 255, 255, 60));
        mark(limit, IM_COL32(255, 110, 90, 150));
        y += graphH + 6.0f * scale;

        const float colC = gx + gw, colB = gx + gw - 64.0f * scale;
        for (const auto& l : lines) {
            const float nameRight = (l.B.empty() ? colC - 56.0f * scale : colB - 52.0f * scale);
            dl->PushClipRect(ImVec2(gx, y), ImVec2(std::max(nameRight, gx + 40.0f), y + line), true);
            dl->AddText(font, fs, ImVec2(gx + l.Indent, y), l.Color, l.A.c_str());
            dl->PopClipRect();
            if (!l.B.empty()) dl->AddText(font, fs, ImVec2(colB - font->CalcTextSizeA(fs, FLT_MAX, 0.0f, l.B.c_str()).x, y), l.Color, l.B.c_str());
            if (!l.C.empty()) dl->AddText(font, fs, ImVec2(colC - font->CalcTextSizeA(fs, FLT_MAX, 0.0f, l.C.c_str()).x, y), l.Color, l.C.c_str());
            y += line;
        }
    }

} // namespace Engine
