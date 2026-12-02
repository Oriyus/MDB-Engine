#include "Renderer/OcclusionCulling.h"
#include "Renderer/DrawList.h"
#include "Renderer/Renderable.h"
#include "Renderer/Shader.h"
#include "Core/Log.h"

#include <glad/glad.h>
#include <algorithm>
#include <cmath>

namespace Engine {

#ifdef __EMSCRIPTEN__
    // WebGL2 has neither compute shaders nor indirect draws
    OcclusionCulling::OcclusionCulling() = default;
    OcclusionCulling::~OcclusionCulling() = default;
    bool OcclusionCulling::Supported() { return false; }
    void OcclusionCulling::Reload() {}
    bool OcclusionCulling::Begin(DrawList&, const glm::mat4&, uint32_t, uint32_t) { return false; }
    void OcclusionCulling::Phase1(DrawList&, uint32_t) {}
    void OcclusionCulling::Phase2(DrawList&, uint32_t) {}
    void OcclusionCulling::End(DrawList&) {}
    void OcclusionCulling::BuildHiZ(uint32_t) {}
    void OcclusionCulling::Dispatch(int, const glm::mat4&, bool) {}
    void OcclusionCulling::ReadStats() {}
#else

    namespace {
        constexpr uint32_t kNoCmd = 0xFFFFFFFFu;
        constexpr int kHiZUnit = 31;             // a texture unit nothing else holds while these run

        // A buffer of at least `bytes`, made anew (orphaned) each frame like the draw list's
        void Fill(uint32_t buf, size_t& cap, const void* data, size_t bytes) {
            if (bytes > cap || cap == 0) cap = std::max<size_t>({ bytes, cap * 2, 256 });
            glNamedBufferData(buf, (GLsizeiptr)cap, nullptr, GL_DYNAMIC_DRAW);
            if (data && bytes) glNamedBufferSubData(buf, 0, (GLsizeiptr)bytes, data);
        }
    }

    OcclusionCulling::OcclusionCulling() {
        glCreateBuffers(1, &m_Entries);
        glCreateBuffers(1, &m_Flags);
        glCreateBuffers(1, &m_Commands);
        glCreateBuffers(3, m_Out);
        glCreateBuffers(1, &m_StatsBuf);
        glNamedBufferStorage(m_StatsBuf, 16, nullptr, 0);         // GPU memory: the shader's atomics (copied into the ring in End)
        glCreateBuffers(kRing, m_Ring);
        for (int i = 0; i < kRing; i++) {
            const GLbitfield f = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
            glNamedBufferStorage(m_Ring[i], 16, nullptr, f | GL_CLIENT_STORAGE_BIT);
            m_RingPtr[i] = glMapNamedBufferRange(m_Ring[i], 0, 16, f);
        }
    }

    OcclusionCulling::~OcclusionCulling() {
        for (int i = 0; i < kRing; i++) if (m_RingPtr[i]) glUnmapNamedBuffer(m_Ring[i]);
        glDeleteBuffers(kRing, m_Ring);
        glDeleteBuffers(1, &m_Entries);
        glDeleteBuffers(1, &m_Flags);
        glDeleteBuffers(1, &m_Commands);
        glDeleteBuffers(3, m_Out);
        glDeleteBuffers(1, &m_StatsBuf);
        if (m_HiZ) glDeleteTextures(1, &m_HiZ);
    }

    bool OcclusionCulling::Supported() { return true; }

    void OcclusionCulling::Reload() {
        if (m_HiZShader) m_HiZShader->Reload();
        if (m_CullShader) m_CullShader->Reload();
    }

    bool OcclusionCulling::Begin(DrawList& list, const glm::mat4& viewProj, uint32_t width, uint32_t height) {
        list.Cull = DrawList::GpuCull{};
        if (m_ShaderDir.empty() || list.Opaque.empty() || width == 0 || height == 0) return false;
        if (!m_CullShader) {
            m_HiZShader = Shader::CreateCompute(m_ShaderDir + "/hiz.comp");
            m_CullShader = Shader::CreateCompute(m_ShaderDir + "/occlusion_cull.comp");
        }
        if (!m_HiZShader->Valid() || !m_CullShader->Valid()) return false;
        if (m_Rest > 0) {                          // resting: next time it runs, phase 0 starts from nothing
            if (--m_Rest == 0) { m_RunFrames = 0; m_Low = 0; }
            m_HasHistory = false;
            return false;
        }
        ReadStats();
        // Judged once the counts are this run's own (they come kRing frames late)
        if (++m_RunFrames > kRing && m_Stats.Tested > 0) {
            m_Low = (float)m_Stats.Culled < kMinShare * (float)m_Stats.Tested ? m_Low + 1 : 0;
            if (m_Low >= kLowReads) { m_Rest = kRestFrames; m_HasHistory = false; return false; }
        }

        // The pyramid: at least half the screen at level 0, in powers of two so that each level is exactly half the one
        // before (GL sizes mips by rounding down: with 450 -> 225 -> 112 the screen's top row fell out of the coarser
        // levels and walls seen there were culled), down to 1 x 1; texels past the screen repeat its last pixel.
        // Made again when the screen's size changes
        auto pow2 = [](uint32_t v) { uint32_t p = 1; while (p < v) p <<= 1; return p; };
        const glm::uvec2 size(pow2((width + 1) / 2), pow2((height + 1) / 2));
        if (size != m_HiZSize) {
            if (m_HiZ) glDeleteTextures(1, &m_HiZ);
            m_HiZSize = size;
            m_HiZLevels = 1 + (int)std::floor(std::log2((float)std::max(size.x, size.y)));
            glCreateTextures(GL_TEXTURE_2D, 1, &m_HiZ);
            glTextureStorage2D(m_HiZ, m_HiZLevels, GL_R32F, (GLsizei)size.x, (GLsizei)size.y);
            glTextureParameteri(m_HiZ, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
            glTextureParameteri(m_HiZ, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            m_HasHistory = false;
        }
        m_Screen = glm::uvec2(width, height);

        // One entry per opaque index; a command per batch that is one indexed draw and may be culled
        m_EntryData.clear();
        m_CmdData.clear();
        list.Cull.Vaos.clear();
        list.Cull.Tris.clear();
        const size_t boxes = list.OpaqueBoxes.size() / 2;
        m_Tested = 0;
        for (DrawBatch& b : list.Opaque) {
            b.Cmd = -1;
            IndexedDraw d;
            const bool cullable = b.Geometry && !b.Bones && !b.Graph && b.Geometry->GetIndexedDraw(b.Part, d) && d.Count > 0;
            if (cullable) {
                b.Cmd = (int32_t)list.Cull.Vaos.size();
                list.Cull.Vaos.push_back(d.Vao);
                list.Cull.Tris.push_back(d.Count / 3);
                // DrawElementsIndirectCommand: count, instance count (the GPU's), first index, base vertex, base instance
                m_CmdData.insert(m_CmdData.end(), { d.Count, 0u, d.FirstIndex, 0u, 0u });
            }
            for (uint32_t i = 0; i < b.Count; i++) {
                const uint32_t local = b.First + i - list.OpaqueFirst;
                Entry e;
                e.Center = local < boxes ? list.OpaqueBoxes[size_t(local) * 2] : glm::vec4(0.0f);
                e.Extent = local < boxes ? list.OpaqueBoxes[size_t(local) * 2 + 1] : glm::vec4(-1.0f);
                e.Instance = list.Indices[b.First + i];
                e.Cmd = cullable ? (uint32_t)b.Cmd : kNoCmd;
                e.First = b.First;
                e.Slot = i;
                m_EntryData.push_back(e);
                if (cullable) m_Tested++;
            }
        }
        if (m_CmdData.empty()) { for (DrawBatch& b : list.Opaque) b.Cmd = -1; list.Cull = DrawList::GpuCull{}; return false; }
        m_Count = (uint32_t)m_EntryData.size();
        m_CmdCount = (uint32_t)list.Cull.Vaos.size();

        Fill(m_Entries, m_EntryCap, m_EntryData.data(), m_EntryData.size() * sizeof(Entry));
        Fill(m_Flags, m_FlagCap, nullptr, size_t(m_Count) * 4);
        std::vector<uint32_t> cmds;                // three sections: phase 0, phase 1, the lit pass
        cmds.reserve(m_CmdData.size() * 3);
        for (int s = 0; s < 3; s++) cmds.insert(cmds.end(), m_CmdData.begin(), m_CmdData.end());
        Fill(m_Commands, m_CmdCap, cmds.data(), cmds.size() * 4);
        // The compacted indices sit at the same places as the list's own (each batch from its First)
        size_t outCap = m_OutCap;
        for (int p = 0; p < 3; p++) { outCap = m_OutCap; Fill(m_Out[p], outCap, nullptr, list.Indices.size() * 4); }
        m_OutCap = outCap;
        const uint32_t zero = 0;
        glClearNamedBufferData(m_StatsBuf, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);

        m_ViewProj = viewProj;
        Dispatch(0, m_HasHistory ? m_PrevViewProj : viewProj, !m_HasHistory);
        list.Cull.Commands = m_Commands;
        list.Cull.CmdCount = m_CmdCount;
        list.Cull.Indices = m_Out[0];
        list.Cull.Section = 0;
        list.Cull.DrawPlain = true;
        return true;
    }

    void OcclusionCulling::BuildHiZ(uint32_t depthTex) {
        GLint program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        m_HiZShader->Bind();
        glm::uvec2 src = m_Screen;
        for (int l = 0; l < m_HiZLevels; l++) {
            const glm::uvec2 dst = l == 0 ? m_HiZSize : glm::max(src / 2u, glm::uvec2(1u));   // GL's own mip sizes
            m_HiZShader->SetInt("u_FromDepth", l == 0 ? 1 : 0);
            m_HiZShader->SetIVec4("u_Sizes", glm::ivec4((int)src.x, (int)src.y, (int)dst.x, (int)dst.y));
            if (l == 0) glBindTextureUnit(kHiZUnit, depthTex);
            else glBindImageTexture(0, m_HiZ, l - 1, GL_FALSE, 0, GL_READ_ONLY, GL_R32F);
            glBindImageTexture(1, m_HiZ, l, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
            glDispatchCompute((dst.x + 7) / 8, (dst.y + 7) / 8, 1);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
            src = dst;
        }
        glBindTextureUnit(kHiZUnit, 0);
        glUseProgram((GLuint)program);
    }

    void OcclusionCulling::Dispatch(int phase, const glm::mat4& viewProj, bool acceptAll) {
        GLint program = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        Shader& cs = *m_CullShader;
        cs.SetMat4("u_ViewProj", viewProj);
        cs.SetVec2("u_Screen", glm::vec2(m_Screen));
        cs.SetInt("u_Levels", m_HiZLevels);
        cs.SetInt("u_Phase", phase);
        cs.SetInt("u_AcceptAll", acceptAll ? 1 : 0);
        cs.SetInt("u_Count", (int)m_Count);
        cs.SetInt("u_CmdBase", (int)(phase * m_CmdCount));
        cs.Bind();
        glBindTextureUnit(kHiZUnit, acceptAll ? 0 : m_HiZ);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, m_Entries);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, m_Flags);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, m_Commands);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, m_Out[phase]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, m_StatsBuf);
        glDispatchCompute((m_Count + 63) / 64, 1, 1);
        // the draws read the commands and the indices next
        glMemoryBarrier(GL_COMMAND_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        glBindTextureUnit(kHiZUnit, 0);
        glUseProgram((GLuint)program);
    }

    void OcclusionCulling::Phase1(DrawList& list, uint32_t depthTex) {
        if (list.Cull.Section < 0) return;
        BuildHiZ(depthTex);
        Dispatch(1, m_ViewProj, false);
        list.Cull.Indices = m_Out[1];
        list.Cull.Section = 1;
        list.Cull.DrawPlain = false;              // the uncullable batches were drawn in phase 0
    }

    void OcclusionCulling::Phase2(DrawList& list, uint32_t depthTex) {
        if (list.Cull.Section < 0) return;
        BuildHiZ(depthTex);
        Dispatch(2, m_ViewProj, false);
        list.Cull.Indices = m_Out[2];
        list.Cull.Section = 2;
        list.Cull.DrawPlain = true;
    }

    void OcclusionCulling::End(DrawList& list) {
        if (list.Cull.Section < 0) return;
        // the counts of this frame, read kRing frames later. No fence: they are only statistics, and a fence each frame
        // (glFenceSync flushes the commands) cost more than the culling saved
        glCopyNamedBufferSubData(m_StatsBuf, m_Ring[m_RingAt], 0, 0, 16);
        m_RingAt = (m_RingAt + 1) % kRing;
        m_Frames++;
        list.Cull.Section = -1;
        m_PrevViewProj = m_ViewProj;
        m_HasHistory = true;
    }

    void OcclusionCulling::ReadStats() {
        // The slot about to be written again was copied into kRing frames ago: the GPU is done with it by then (the
        // driver queues at most a few frames), and a stale or half-new value would only be a count off
        if (m_Frames < (uint64_t)kRing) return;
        const uint32_t* v = (const uint32_t*)m_RingPtr[m_RingAt];
        m_Stats.Phase0 = v[0];
        m_Stats.Phase1 = v[1];
        m_Stats.Culled = v[2];
        m_Stats.Tested = v[3];
    }

#endif

} // namespace Engine
