#pragma once
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class DrawList;
    class Shader;

    // GPU occlusion culling of the opaque scene, two-phase (desktop only: compute shaders and indirect draws).
    //
    // Each frame, with the depth pre-pass (SceneRenderer):
    //   Phase 0  every opaque part's world box is tested against last frame's Hi-Z (a max-depth pyramid) seen from last
    //            frame's camera; those that may be visible are drawn into the pre-pass (a part off last frame's screen,
    //            or with no box, always is).
    //   Hi-Z     built from that depth.
    //   Phase 1  the parts phase 0 left out are tested against it and the visible ones drawn into the pre-pass too.
    //            The depth then lacks only hidden parts, so nothing visible is ever missing: a part phase 0 got wrong
    //            is tested against a depth without it, which can only be further away.
    //   Hi-Z     built again from the whole pre-pass (grass included): kept for the next frame's phase 0.
    //   Phase 2  every part tested against it; the lit opaque pass draws only those (it tests LEQUAL against the
    //            pre-pass, so what is hidden would shade nothing, but it still costs its vertices).
    // A test projects the box's 8 corners with the (jittered) view-projection the depth was drawn with, picks the
    // pyramid level where the box covers at most 2 x 2 texels, and calls it hidden if its nearest depth lies behind
    // the farthest depth there. Batches draw with glDrawElementsIndirect: the shader adds each visible part to its
    // batch's command (instance count) and writes its instance index after the ones before it (DrawList::Cull). Parts
    // that can't be culled (skinned: they move out of their box; shader graphs (vertex offsets); several draws per batch)
    // are copied as they are. Measured in Scenes/interiors.json: see CLAUDE.md.
    class OcclusionCulling {
    public:
        OcclusionCulling();
        ~OcclusionCulling();
        OcclusionCulling(const OcclusionCulling&) = delete;
        OcclusionCulling& operator=(const OcclusionCulling&) = delete;

        static bool Supported();                 // desktop GL with compute (false on the web)
        void SetShaderDir(const std::string& dir) { m_ShaderDir = dir; }
        void Reload();                           // F5: the compute shaders again

        // Before the pre-pass: uploads the parts of list.Opaque (needs list.OpaqueBoxes: DrawList::WantBoxes) and runs
        // phase 0 with last frame's pyramid. viewProj: the jittered camera the pre-pass draws with. False: nothing to
        // cull (then the list draws as usual). Sets list.Cull for phase 0.
        bool Begin(DrawList& list, const glm::mat4& viewProj, uint32_t width, uint32_t height);
        // After phase 0's pre-pass draw: Hi-Z from depthTex, phase 1; list.Cull for phase 1 (only the newly found parts)
        void Phase1(DrawList& list, uint32_t depthTex);
        // After the whole pre-pass: Hi-Z again, phase 2; list.Cull for the lit pass
        void Phase2(DrawList& list, uint32_t depthTex);
        // After the lit opaque pass: list.Cull off; the pyramid and camera are kept for next frame's phase 0
        void End(DrawList& list);
        // Forget last frame (camera cuts, level loads): next phase 0 draws everything
        void Reset() { m_HasHistory = false; }
        // Resting: little was hidden lately (under kMinShare of the tested parts for kLowReads readings in a row), so it
        // skips kRestFrames frames (Begin returns false) and then tries again: where nothing hides (open landscapes) the
        // pyramids and dispatches only cost time (the village: about 0.2 ms a frame for 3% hidden)
        bool Resting() const { return m_Rest > 0; }

        // Counts from a few frames ago (read back without waiting): parts that could be culled, culled from the lit
        // pass, drawn in phase 0 and found visible in phase 1
        struct Stats { uint32_t Tested = 0, Culled = 0, Phase0 = 0, Phase1 = 0; };
        const Stats& LastStats() const { return m_Stats; }

    private:
        void BuildHiZ(uint32_t depthTex);
        void Dispatch(int phase, const glm::mat4& viewProj, bool acceptAll);
        void ReadStats();

        std::string m_ShaderDir;
        std::unique_ptr<Shader> m_HiZShader, m_CullShader;
        uint32_t m_HiZ = 0;
        glm::uvec2 m_HiZSize{ 0 }, m_Screen{ 0 };
        int m_HiZLevels = 0;
        bool m_HasHistory = false;
        glm::mat4 m_PrevViewProj{ 1.0f }, m_ViewProj{ 1.0f };

        // Buffers: entries (one per opaque index), phase-0 flags, commands (3 sections), compacted indices per phase, stats
        uint32_t m_Entries = 0, m_Flags = 0, m_Commands = 0, m_Out[3] = { 0, 0, 0 }, m_StatsBuf = 0;
        size_t m_EntryCap = 0, m_FlagCap = 0, m_CmdCap = 0, m_OutCap = 0;
        uint32_t m_Count = 0, m_CmdCount = 0, m_Tested = 0;
        struct Entry { glm::vec4 Center, Extent; uint32_t Instance, Cmd, First, Slot; };
        std::vector<Entry> m_EntryData;
        std::vector<uint32_t> m_CmdData;

        // Stats read back through a ring of persistently mapped buffers, kRing frames later (never a GL wait or fence)
        static constexpr int kRing = 4;
        uint32_t m_Ring[kRing] = {};
        void* m_RingPtr[kRing] = {};
        int m_RingAt = 0;
        uint64_t m_Frames = 0;
        static constexpr float kMinShare = 0.1f;
        static constexpr int kLowReads = 8, kRestFrames = 120;
        int m_Rest = 0, m_Low = 0, m_RunFrames = 0;
        Stats m_Stats;
    };

} // namespace Engine
