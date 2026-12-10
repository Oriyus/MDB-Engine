#include "Renderer/OcclusionCulling.h"
#include "Renderer/DrawList.h"
#include "Renderer/Renderable.h"
#include "Renderer/Shader.h"
#include "Core/Log.h"

#include "RHI/Gfx.h"
#include <glad/glad.h>
#include <glm/gtc/matrix_access.hpp>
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
    bool OcclusionCulling::CullShadows(DrawList&, uint32_t, const glm::mat4&, uint32_t, uint32_t, bool) { return false; }
    bool OcclusionCulling::ShadowResting() { return false; }
    void OcclusionCulling::Phase1(DrawList&, uint32_t) {}
    void OcclusionCulling::Phase2(DrawList&, uint32_t) {}
    void OcclusionCulling::End(DrawList&) {}
    void OcclusionCulling::BuildHiZ(uint32_t) {}
    void OcclusionCulling::Dispatch(int, const glm::mat4&, bool) {}
    void OcclusionCulling::ReadStats() {}
    void OcclusionCulling::TestLights(const std::vector<glm::vec4>&, const std::vector<uint32_t>&, uint64_t, uint32_t, const glm::mat4&, uint32_t, uint32_t) {}
    bool OcclusionCulling::Pyramid(uint32_t, const glm::mat4&, uint32_t, uint32_t, uint32_t&, int&, glm::uvec2&, glm::mat4&) { return false; }
#else

    namespace {
        constexpr uint32_t kNoCmd = 0xFFFFFFFFu;
        constexpr int kHiZUnit = 31;             // a texture unit nothing else holds while these run

        // A buffer of at least `bytes`, made anew (orphaned) each frame like the draw list's
        void Fill(uint32_t buf, size_t& cap, const void* data, size_t bytes) {
            if (bytes > cap || cap == 0) cap = std::max<size_t>({ bytes, cap * 2, 256 });
            Gfx::BufferData(buf, cap, nullptr);
            if (data && bytes) Gfx::BufferSubData(buf, 0, bytes, data);
        }
        void Zero16(uint32_t buf) { const uint32_t z[4] = {}; Gfx::BufferSubData(buf, 0, 16, z); }

        // The program bound before a dispatch, put back after (GL: the driver's own, as before; Vulkan: Gfx's)
        struct KeepProgram {
            int Program = 0;
            KeepProgram() {
                if (Gfx::IsGL()) glGetIntegerv(GL_CURRENT_PROGRAM, &Program);
                else Program = (int)Gfx::CurrentProgram();
            }
            ~KeepProgram() {
                if (Gfx::IsGL()) glUseProgram((GLuint)Program);
                else Gfx::UseProgram((uint32_t)Program);
            }
        };
    }

    OcclusionCulling::OcclusionCulling() {
        for (uint32_t* b : { &m_Entries, &m_Flags, &m_Commands, &m_Out[0], &m_Out[1], &m_Out[2], &m_SEntries, &m_SCommands, &m_SOut })
            *b = Gfx::CreateBuffer(256);
        m_StatsBuf = Gfx::CreateBuffer(16, nullptr, Gfx::BufferStorage);   // the shader's atomics (copied into the ring in End)
        m_SStats = Gfx::CreateBuffer(16, nullptr, Gfx::BufferStorage);
        m_LEntries = Gfx::CreateBuffer(kMaxLights * sizeof(Entry), nullptr, Gfx::BufferStorage);
        m_LFlags = Gfx::CreateBuffer((kMaxLights + 1) * 4, nullptr, Gfx::BufferStorage);
        for (int i = 0; i < kRing; i++) {
            m_Ring[i] = Gfx::CreateReadbackBuffer(16);
            m_RingPtr[i] = const_cast<void*>(Gfx::MappedBuffer(m_Ring[i]));
            m_SRing[i] = Gfx::CreateReadbackBuffer(16);
            m_SRingPtr[i] = const_cast<void*>(Gfx::MappedBuffer(m_SRing[i]));
            m_LRing[i] = Gfx::CreateReadbackBuffer((kMaxLights + 1) * 4);
            m_LRingPtr[i] = const_cast<void*>(Gfx::MappedBuffer(m_LRing[i]));
        }
    }

    OcclusionCulling::~OcclusionCulling() {
        for (int i = 0; i < kRing; i++) { Gfx::DeleteBuffer(m_Ring[i]); Gfx::DeleteBuffer(m_SRing[i]); Gfx::DeleteBuffer(m_LRing[i]); }
        for (uint32_t b : { m_Entries, m_Flags, m_Commands, m_Out[0], m_Out[1], m_Out[2], m_SEntries, m_SCommands, m_SOut,
                            m_StatsBuf, m_SStats, m_LEntries, m_LFlags })
            Gfx::DeleteBuffer(b);
        if (m_HiZ) Gfx::DeleteTexture(m_HiZ);
    }

    bool OcclusionCulling::Supported() { return true; }

    void OcclusionCulling::Reload() {
        if (m_HiZShader) m_HiZShader->Reload();
        if (m_CullShader) m_CullShader->Reload();
    }

    bool OcclusionCulling::Begin(DrawList& list, const glm::mat4& viewProj, uint32_t width, uint32_t height) {
        list.Cull = DrawList::GpuCull{};
        if (list.Opaque.empty() || width == 0 || height == 0 || !EnsureShaders()) return false;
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
        EnsureHiZ(width, height);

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
                e.Sweep = glm::vec4(0.0f);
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
        Zero16(m_StatsBuf);

        m_ViewProj = viewProj;
        Dispatch(0, m_HasHistory ? m_PrevViewProj : viewProj, !m_HasHistory);
        list.Cull.Commands = m_Commands;
        list.Cull.CmdCount = m_CmdCount;
        list.Cull.Indices = m_Out[0];
        list.Cull.Section = 0;
        list.Cull.DrawPlain = true;
        return true;
    }

    bool OcclusionCulling::EnsureShaders() {
        if (m_ShaderDir.empty()) return false;
        if (!m_CullShader) {
            m_HiZShader = Shader::CreateCompute(m_ShaderDir + "/hiz.comp");
            m_CullShader = Shader::CreateCompute(m_ShaderDir + "/occlusion_cull.comp");
        }
        return m_HiZShader->Valid() && m_CullShader->Valid();
    }

    void OcclusionCulling::EnsureHiZ(uint32_t width, uint32_t height) {
        // Level 0 is half the screen rounded up to powers of two, so each level is exactly half the one before
        auto pow2 = [](uint32_t v) { uint32_t p = 1; while (p < v) p <<= 1; return p; };
        const glm::uvec2 size(pow2((width + 1) / 2), pow2((height + 1) / 2));
        if (size != m_HiZSize) {
            if (m_HiZ) Gfx::DeleteTexture(m_HiZ);
            m_HiZSize = size;
            m_HiZLevels = 1 + (int)std::floor(std::log2((float)std::max(size.x, size.y)));
            Gfx::TextureDesc d;
            d.Fmt = Gfx::Format::R32F;
            d.Width = size.x; d.Height = size.y;
            d.Levels = (uint32_t)m_HiZLevels;
            m_HiZ = Gfx::CreateTexture(d);
            Gfx::SamplerDesc s;                          // nearest, every level
            s.Min = s.Mag = s.Mip = Gfx::Filter::Nearest;
            s.U = s.V = Gfx::Wrap::Clamp;
            Gfx::SetSampler(m_HiZ, s);
            m_HasHistory = false;
        }
        m_Screen = glm::uvec2(width, height);
    }

    bool OcclusionCulling::CullShadows(DrawList& list, uint32_t depthTex, const glm::mat4& viewProj, uint32_t width, uint32_t height,
        bool pyramidReady) {
        list.ShadowCull.Section = -1;
        if (width == 0 || height == 0 || list.Views.size() != list.ShadowViews.size() || !EnsureShaders()) return false;

        // Last frames' counts (the ring is kRing frames behind, never waited for); little culled for a while: rest
        if (m_SFrames >= (uint64_t)kRing) {
            const uint32_t* s = (const uint32_t*)m_SRingPtr[m_SRingAt];
            if (s) { m_ShadowStats.Culled = s[2]; m_ShadowStats.Tested = s[3]; }
            if (++m_SRunFrames > kRing && m_ShadowStats.Tested > 0) {
                m_SLow = (float)m_ShadowStats.Culled < kMinShare * (float)m_ShadowStats.Tested ? m_SLow + 1 : 0;
                if (m_SLow >= kLowReads) { m_SRest = kRestFrames; m_SLow = 0; m_SRunFrames = 0; m_SFrames = 0; }
            }
        }

        m_SEntryData.clear();
        m_SCmdData.clear();
        DrawList::GpuCull& gc = list.ShadowCull;
        gc.Vaos.clear();
        gc.Tris.clear();
        uint32_t tested = 0;
        for (size_t v = 0; v < list.Views.size(); v++) {
            ShadowView& view = list.Views[v];
            view.GpuCull = false;
            std::vector<DrawBatch>& batches = list.ShadowViews[v];
            const bool lamp = view.Light >= 0;
            if (lamp ? (view.AtlasTile == 0 || !view.Changing || view.Light >= (int)list.Lights.size()) : (view.SunPass != 0 || view.Cached)) continue;
            if (batches.empty() || v >= list.ShadowBoxes.size()) continue;
            const std::vector<glm::vec4>& boxes = list.ShadowBoxes[v];
            const uint32_t first = batches.front().First;
            const uint32_t count = batches.back().First + batches.back().Count - first;
            if (boxes.size() != size_t(count) * 2) continue;
            // The light's direction (depth grows along it) and the cascade's depth range in metres
            const glm::vec3 row(glm::row(view.ViewProj, 2));
            if (!lamp && glm::length(row) < 1e-12f) continue;
            const glm::vec3 dir = lamp ? glm::vec3(0.0f, -1.0f, 0.0f) : glm::normalize(row);
            // Where shadows can land: nothing lies lower than the lowest caster of this cascade (the ground is one), so a
            // sweep stops there (1 m below it), or at the cascade's depth range when the light comes in flat
            float floorY = 1e30f;
            for (size_t k = 0; k + 1 < boxes.size(); k += 2)
                if (boxes[k + 1].x >= 0.0f) floorY = std::min(floorY, boxes[k].y - boxes[k + 1].y);
            floorY -= 1.0f;
            auto sweepFor = [&](const glm::vec4& c, const glm::vec4& x) {
                if (lamp) return glm::vec4(list.Lights[(size_t)view.Light].Pos, 1.0f + view.Reach);   // radial, out to the reach
                float len = view.DepthRange;
                if (dir.y < -0.05f && x.x >= 0.0f) len = std::min(len, std::max(c.y - x.y - floorY, 0.0f) / -dir.y);
                return glm::vec4(dir * len, 1.0f);
            };
            // Grown by a few shadow-map texels: filtering spreads a shadow a little past its caster's own footprint
            // (a lamp: a few cm plus its size, which widens the soft edge, and 2% of its reach for the texels' size)
            const glm::vec4 grow(glm::vec3(lamp ? 0.05f + list.Lights[(size_t)view.Light].Radius + 0.02f * view.Reach : 4.0f * view.TexelWorld), 0.0f);
            view.GpuCull = true;
            for (DrawBatch& b : batches) {
                b.Cmd = -1;
                IndexedDraw d;
                const bool cullable = b.Geometry && !b.Bones && !b.Graph && b.Geometry->GetIndexedDraw(b.Part, d) && d.Count > 0;
                if (cullable) {
                    b.Cmd = (int32_t)gc.Vaos.size();
                    gc.Vaos.push_back(d.Vao);
                    gc.Tris.push_back(d.Count / 3);
                    m_SCmdData.insert(m_SCmdData.end(), { d.Count, 0u, d.FirstIndex, 0u, 0u });
                }
                for (uint32_t i = 0; i < b.Count; i++) {
                    const size_t local = size_t(b.First + i - first);
                    Entry e;
                    e.Center = boxes[local * 2];
                    e.Extent = boxes[local * 2 + 1];
                    if (e.Extent.x >= 0.0f) e.Extent += grow;   // (negative: no box, never culled)
                    e.Sweep = sweepFor(e.Center, e.Extent);
                    e.Instance = list.Indices[b.First + i];
                    e.Cmd = cullable ? (uint32_t)b.Cmd : kNoCmd;
                    e.First = b.First;
                    e.Slot = i;
                    m_SEntryData.push_back(e);
                    if (cullable) tested++;
                }
            }
        }
        if (m_SCmdData.empty()) {
            for (ShadowView& view : list.Views) view.GpuCull = false;
            for (auto& batches : list.ShadowViews) for (DrawBatch& b : batches) b.Cmd = -1;
            return false;
        }

        EnsureHiZ(width, height);
        if (!pyramidReady) BuildHiZ(depthTex);
        const uint32_t n = (uint32_t)m_SEntryData.size();
        Fill(m_SEntries, m_SEntryCap, m_SEntryData.data(), m_SEntryData.size() * sizeof(Entry));
        Fill(m_SCommands, m_SCmdCap, m_SCmdData.data(), m_SCmdData.size() * 4);
        Fill(m_SOut, m_SOutCap, nullptr, list.Indices.size() * 4);
        Zero16(m_SStats);

        {
        KeepProgram keep;
        Shader& cs = *m_CullShader;
        cs.SetMat4("u_ViewProj", viewProj);
        cs.SetVec2("u_Screen", glm::vec2(m_Screen));
        cs.SetInt("u_Levels", m_HiZLevels);
        cs.SetInt("u_Phase", 3);
        cs.SetInt("u_AcceptAll", 0);
        cs.SetInt("u_Count", (int)n);
        cs.SetInt("u_CmdBase", 0);
        cs.Bind();
        Gfx::BindTexture(kHiZUnit, m_HiZ);
        Gfx::BindStorageBuffer(11, m_SEntries);
        Gfx::BindStorageBuffer(12, m_Flags);      // unused in phase 3 (must be bound)
        Gfx::BindStorageBuffer(13, m_SCommands);
        Gfx::BindStorageBuffer(14, m_SOut);
        Gfx::BindStorageBuffer(15, m_SStats);
        Gfx::Dispatch((n + 63) / 64, 1, 1);
        Gfx::ComputeBarrier();
        Gfx::BindTexture(kHiZUnit, 0);
        }
        Gfx::CopyBuffer(m_SStats, 0, m_SRing[m_SRingAt], 0, 16);
        m_SRingAt = (m_SRingAt + 1) % kRing;
        m_SFrames++;
        (void)tested;

        gc.Commands = m_SCommands;
        gc.Indices = m_SOut;
        gc.CmdCount = (uint32_t)gc.Vaos.size();
        gc.Section = 0;
        gc.DrawPlain = true;
        return true;
    }

    bool OcclusionCulling::ShadowResting() {
        if (m_SRest <= 0) return false;
        if (--m_SRest == 0) m_ShadowStats = Stats{};
        return true;
    }

    void OcclusionCulling::BuildHiZ(uint32_t depthTex) {
        KeepProgram keep;
        m_HiZShader->Bind();
        glm::uvec2 src = m_Screen;
        for (int l = 0; l < m_HiZLevels; l++) {
            const glm::uvec2 dst = l == 0 ? m_HiZSize : glm::max(src / 2u, glm::uvec2(1u));   // GL's own mip sizes
            m_HiZShader->SetInt("u_FromDepth", l == 0 ? 1 : 0);
            m_HiZShader->SetIVec4("u_Sizes", glm::ivec4((int)src.x, (int)src.y, (int)dst.x, (int)dst.y));
            if (l == 0) Gfx::BindTexture(kHiZUnit, depthTex);
            else Gfx::BindImage(0, m_HiZ, (uint32_t)l - 1, Gfx::Format::R32F);
            Gfx::BindImage(1, m_HiZ, (uint32_t)l, Gfx::Format::R32F);
            Gfx::Dispatch((dst.x + 7) / 8, (dst.y + 7) / 8, 1);
            Gfx::ComputeBarrier();
            src = dst;
        }
        Gfx::BindTexture(kHiZUnit, 0);
        Gfx::BindImage(0, 0, 0, Gfx::Format::R32F);
        Gfx::BindImage(1, 0, 0, Gfx::Format::R32F);
    }

    void OcclusionCulling::Dispatch(int phase, const glm::mat4& viewProj, bool acceptAll) {
        KeepProgram keep;
        Shader& cs = *m_CullShader;
        cs.SetMat4("u_ViewProj", viewProj);
        cs.SetVec2("u_Screen", glm::vec2(m_Screen));
        cs.SetInt("u_Levels", m_HiZLevels);
        cs.SetInt("u_Phase", phase);
        cs.SetInt("u_AcceptAll", acceptAll ? 1 : 0);
        cs.SetInt("u_Count", (int)m_Count);
        cs.SetInt("u_CmdBase", (int)(phase * m_CmdCount));
        cs.Bind();
        Gfx::BindTexture(kHiZUnit, acceptAll ? 0 : m_HiZ);
        Gfx::BindStorageBuffer(11, m_Entries);
        Gfx::BindStorageBuffer(12, m_Flags);
        Gfx::BindStorageBuffer(13, m_Commands);
        Gfx::BindStorageBuffer(14, m_Out[phase]);
        Gfx::BindStorageBuffer(15, m_StatsBuf);
        Gfx::Dispatch((m_Count + 63) / 64, 1, 1);
        Gfx::ComputeBarrier();                           // the draws read the commands and the indices next
        Gfx::BindTexture(kHiZUnit, 0);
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
        m_PyramidFresh = true;
        m_PyramidVP = m_ViewProj;
        Dispatch(2, m_ViewProj, false);
        list.Cull.Indices = m_Out[2];
        list.Cull.Section = 2;
        list.Cull.DrawPlain = true;
    }

    void OcclusionCulling::End(DrawList& list) {
        if (list.Cull.Section < 0) return;
        // the counts of this frame, read kRing frames later. No fence: they are only statistics, and a fence each frame
        // (glFenceSync flushes the commands) cost more than the culling saved
        Gfx::CopyBuffer(m_StatsBuf, 0, m_Ring[m_RingAt], 0, 16);
        m_RingAt = (m_RingAt + 1) % kRing;
        m_Frames++;
        list.Cull.Section = -1;
        m_PrevViewProj = m_ViewProj;
        m_HasHistory = true;
    }

    bool OcclusionCulling::Pyramid(uint32_t depthTex, const glm::mat4& viewProj, uint32_t width, uint32_t height,
                                   uint32_t& tex, int& levels, glm::uvec2& screen, glm::mat4& vp) {
        if (!m_PyramidFresh) {
            if (width == 0 || height == 0 || !EnsureShaders()) return false;
            EnsureHiZ(width, height);
            BuildHiZ(depthTex);
            m_PyramidFresh = true;
            m_PyramidVP = viewProj;
            m_HasHistory = false;          // phase 0 must not use it with last frame's camera
        }
        tex = m_HiZ;
        levels = m_HiZLevels;
        screen = m_Screen;
        vp = m_PyramidVP;
        return true;
    }

    void OcclusionCulling::TestLights(const std::vector<glm::vec4>& spheres, const std::vector<uint32_t>& keys, uint64_t frame,
                                      uint32_t depthTex, const glm::mat4& viewProj, uint32_t width, uint32_t height) {
        // The slot about to be reused holds the test of kRing calls ago: take it if its copy has landed (the stamp the
        // shader wrote matches) and it is recent, else nothing counts as hidden
        m_Hidden.clear();
        {
            const int s = m_LRingAt;
            const uint32_t* v = (const uint32_t*)m_LRingPtr[s];
            if (m_LStamp[s] != 0 && v && v[0] == m_LStamp[s] && frame - m_LFrame[s] <= (uint64_t)kRing + 2)
                for (size_t i = 0; i < m_LKeys[s].size(); i++)
                    if (v[1 + i] == 0u) m_Hidden.push_back(m_LKeys[s][i]);
            std::sort(m_Hidden.begin(), m_Hidden.end());
        }
        const int s = m_LRingAt;
        m_LStamp[s] = 0;
        m_LKeys[s].clear();
        const bool fresh = m_PyramidFresh;
        m_PyramidFresh = false;
        if (spheres.empty() || width == 0 || height == 0 || !EnsureShaders()) return;
        glm::mat4 vp = m_PyramidVP;
        if (!fresh) {                    // opaque culling rests (or had nothing): this frame's pyramid, built here
            EnsureHiZ(width, height);
            BuildHiZ(depthTex);
            vp = viewProj;
            m_HasHistory = false;        // phase 0 must not use it with last frame's camera
        }
        const uint32_t n = (uint32_t)std::min<size_t>(spheres.size(), kMaxLights);
        m_LEntryData.resize(n);
        for (uint32_t i = 0; i < n; i++) {
            Entry& e = m_LEntryData[i];
            e.Center = glm::vec4(glm::vec3(spheres[i]), 1.0f);
            e.Extent = glm::vec4(glm::vec3(spheres[i].w), 0.0f);
            e.Sweep = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);       // the shadow rules: off the screen / behind = unseen
            e.Instance = e.Cmd = e.First = e.Slot = 0;
        }
        Gfx::BufferSubData(m_LEntries, 0, n * sizeof(Entry), m_LEntryData.data());
        const uint32_t stamp = m_LNextStamp++;
        if (m_LNextStamp == 0) m_LNextStamp = 1;

        {
        KeepProgram keep;
        Shader& cs = *m_CullShader;
        cs.SetMat4("u_ViewProj", vp);
        cs.SetVec2("u_Screen", glm::vec2(m_Screen));
        cs.SetInt("u_Levels", m_HiZLevels);
        cs.SetInt("u_Phase", 4);
        cs.SetInt("u_AcceptAll", 0);
        cs.SetInt("u_Count", (int)n);
        cs.SetInt("u_CmdBase", (int)stamp);                 // phase 4: the stamp thread 0 writes into flags[0]
        cs.Bind();
        Gfx::BindTexture(kHiZUnit, m_HiZ);
        Gfx::BindStorageBuffer(11, m_LEntries);
        Gfx::BindStorageBuffer(12, m_LFlags);
        Gfx::BindStorageBuffer(13, m_Commands);    // unused in phase 4 (must be bound)
        Gfx::BindStorageBuffer(14, m_Out[2]);
        Gfx::BindStorageBuffer(15, m_StatsBuf);
        Gfx::Dispatch((n + 63) / 64, 1, 1);
        Gfx::ComputeBarrier();
        Gfx::BindTexture(kHiZUnit, 0);
        }
        Gfx::CopyBuffer(m_LFlags, 0, m_LRing[s], 0, (n + 1) * 4);
        m_LStamp[s] = stamp;
        m_LFrame[s] = frame;
        m_LKeys[s].assign(keys.begin(), keys.begin() + n);
        m_LRingAt = (s + 1) % kRing;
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
