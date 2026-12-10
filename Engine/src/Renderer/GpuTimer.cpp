#include "Renderer/GpuTimer.h"
#include "Core/Profiler.h"
#include "Core/Log.h"

#include <glad/glad.h>
#include <algorithm>

namespace Engine {

    namespace { bool g_TimestampsWork = true; }
    bool GpuTimer::Supported() { return g_TimestampsWork; }

    GpuTimer::GpuTimer() {}

    GpuTimer::~GpuTimer() {
        if (!m_Ready) return;
        for (auto& f : m_Frames) glDeleteQueries(kMarks, f.Queries);
    }

    void GpuTimer::BeginFrame() {
        if (!Profiler::Enabled() || !g_TimestampsWork) return;
        if (!m_Ready) {
            GLint bits = 0;
#ifdef GL_QUERY_COUNTER_BITS
            glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
#endif
            if (bits == 0) {
                g_TimestampsWork = false;
                ENGINE_INFO("GPU timers: this driver has no timestamp queries (no GPU stage times)");
                return;
            }
            for (auto& f : m_Frames) glGenQueries(kMarks, f.Queries);
            m_Ready = true;
        }
        m_Current = (m_Current + 1) % kFrames;
        Frame& f = m_Frames[m_Current];
        // This slot was written kFrames ago: its results are long done, read them before reusing the queries
        if (f.Pending) {
            GLint available = 0;
            glGetQueryObjectiv(f.Queries[f.Count - 1], GL_QUERY_RESULT_AVAILABLE, &available);
            if (available) {
                GLuint64 prev = 0;
                glGetQueryObjectui64v(f.Queries[0], GL_QUERY_RESULT, &prev);
                const GLuint64 first = prev;
                for (int i = 1; i < f.Count; i++) {
                    GLuint64 t = 0;
                    glGetQueryObjectui64v(f.Queries[i], GL_QUERY_RESULT, &t);
                    Profiler::AddGpu(f.Names[i], (double)(t - prev) * 1e-9);
                    prev = t;
                }
                Profiler::AddGpu("GPU frame (all stages)", (double)(prev - first) * 1e-9);
                if (prev == first && ++m_ZeroFrames == 3) {     // every stage 0 ns, frames in a row: the driver doesn't really time
                    g_TimestampsWork = false;
                    ENGINE_INFO("GPU timers: this driver's timestamps don't advance (no GPU stage times)");
                }
                if (prev != first) m_ZeroFrames = 0;
            }
            f.Pending = false;
        }
        f.Count = 0;
        Mark("start");
    }

    void GpuTimer::Mark(const char* stage) {
        if (!m_Ready || m_Current < 0) return;
        Frame& f = m_Frames[m_Current];
        if (f.Count >= kMarks) return;
        glQueryCounter(f.Queries[f.Count], GL_TIMESTAMP);
        f.Names[f.Count] = stage;
        f.Count++;
        f.Pending = f.Count > 1;
    }

} // namespace Engine

#include <chrono>
#include <cstring>
#include <string>

namespace Engine {

    bool QueryGpuMemory(int64_t& usedKB, int64_t& totalKB) {
#ifdef __EMSCRIPTEN__
        (void)usedKB; (void)totalKB;
        return false;
#else
        static int kind = -1;                      // 0 none, 1 NVX_gpu_memory_info (NVIDIA)
        static int64_t used = 0, total = 0;
        static std::chrono::steady_clock::time_point last{};
        if (kind < 0) {
            kind = 0;
            GLint n = 0;
            glGetIntegerv(GL_NUM_EXTENSIONS, &n);
            for (GLint i = 0; i < n; i++) {
                const char* e = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
                if (!e) continue;
                if (!std::strcmp(e, "GL_NVX_gpu_memory_info")) { kind = 1; break; }
            }
        }
        if (kind == 0) return false;
        const auto now = std::chrono::steady_clock::now();
        if (now - last > std::chrono::milliseconds(500) || total == 0) {
            last = now;
            GLint dedicated = 0, available = 0;
            glGetIntegerv(0x9047 /* GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX */, &dedicated);
            glGetIntegerv(0x9049 /* GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX */, &available);
            total = dedicated;
            used = std::max<int64_t>(0, (int64_t)dedicated - available);
        }
        usedKB = used;
        totalKB = total;
        return true;
#endif
    }

} // namespace Engine
