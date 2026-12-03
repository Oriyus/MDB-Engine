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
        struct Stats { uint32_t Tested = 0, Culled = 0, Phase0 = 0, Phase1 = 0; };   // see LastStats / LastShadowStats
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

        // Sun shadow caster culling, after the whole pre-pass (SceneRenderer draws the shadow maps after it then): every
        // caster of an uncached sun cascade (ShadowView::SunPass 0, boxes in DrawList::ShadowBoxes) is tested as its box
        // swept along the light through the cascade's depth range (the convex hull of the box and the box moved that far:
        // everything its shadow can fall on) against this frame's pyramid from the camera. If that volume is off the
        // screen, wholly behind the camera, or behind the depth everywhere it covers, no visible surface can receive its
        // shadow (glass and fog lie in front of the depth, so they count as visible): it is left out of that cascade.
        // Cached cascades and lights' atlas squares are never culled (their maps are kept for later frames, when the
        // camera may see more). pyramidReady: Phase2 built this frame's pyramid already (else it is built from depthTex).
        // Sets list.ShadowCull and the views' GpuCull; false when nothing could be culled.
        bool CullShadows(DrawList& list, uint32_t depthTex, const glm::mat4& viewProj, uint32_t width, uint32_t height, bool pyramidReady);
        const Stats& LastShadowStats() const { return m_ShadowStats; }   // Tested / Culled casters (view x part pairs)
        // Shadow culling rests like the opaque one (under kMinShare culled for kLowReads readings: kRestFrames frames off).
        // Called once a frame before the draw list is built: true = not this frame (the maps are drawn as usual)
        bool ShadowResting();
        void WakeShadows() { m_SRest = 0; m_SLow = 0; m_SRunFrames = 0; }   // the setting turned off: next time it starts afresh

        // Lamp shadows behind walls: after Phase2, each shadowed light's reach (a sphere: xyz centre, w radius) is tested
        // against this frame's pyramid as one box (phase 4): off the screen, wholly behind the camera or behind the depth
        // everywhere it covers = no visible surface is within its reach, so its atlas squares need not be redrawn (they
        // keep what they held; whatever would force a redraw stays pending until it shows: Scene's GatherShadowViews).
        // Results come back kRing frames later without waiting (a frame stamp in the buffer tells a finished copy).
        // keys: the lights' entt integrals. frame: the renderer's frame number. When Phase2 didn't run this frame
        // (resting, nothing opaque) the pyramid is built here from depthTex, seen with viewProj (the jittered camera).
        void TestLights(const std::vector<glm::vec4>& spheres, const std::vector<uint32_t>& keys, uint64_t frame,
                        uint32_t depthTex, const glm::mat4& viewProj, uint32_t width, uint32_t height);
        // The lights found hidden in the newest finished test (sorted keys; empty if none came back in time)
        const std::vector<uint32_t>& HiddenLights() const { return m_Hidden; }

        // This frame's pyramid from the whole pre-pass (Phase2's, else built here from depthTex seen with viewProj), for
        // the GPU scene's lit pass: its texture, levels, the screen and the camera it was drawn with. False: none
        bool Pyramid(uint32_t depthTex, const glm::mat4& viewProj, uint32_t width, uint32_t height,
                     uint32_t& tex, int& levels, glm::uvec2& screen, glm::mat4& vp);

        // Counts from a few frames ago (read back without waiting): parts that could be culled, culled from the lit
        // pass, drawn in phase 0 and found visible in phase 1
        const Stats& LastStats() const { return m_Stats; }

    private:
        bool EnsureShaders();
        void EnsureHiZ(uint32_t width, uint32_t height);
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
        // Sweep: xyz = how far the box is swept (a sun's shadow; w 1), or the light's position (a lamp's: w = 1 + its
        // reach, each corner pushed away from the light out to it); w 0 = a plain box
        struct Entry { glm::vec4 Center, Extent, Sweep; uint32_t Instance, Cmd, First, Slot; };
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

        // Shadow caster culling: its own entries, commands, compacted indices and stats (and stats ring)
        uint32_t m_SEntries = 0, m_SCommands = 0, m_SOut = 0, m_SStats = 0;
        size_t m_SEntryCap = 0, m_SCmdCap = 0, m_SOutCap = 0;
        uint32_t m_SRing[kRing] = {};
        void* m_SRingPtr[kRing] = {};
        int m_SRingAt = 0;
        uint64_t m_SFrames = 0;
        std::vector<Entry> m_SEntryData;
        std::vector<uint32_t> m_SCmdData;
        Stats m_ShadowStats;
        int m_SRest = 0, m_SLow = 0, m_SRunFrames = 0;

        // Light tests: entries, flags ([0] = stamp, then one per light), a ring of mapped copies with their keys
        static constexpr int kMaxLights = 256;
        uint32_t m_LEntries = 0, m_LFlags = 0;
        uint32_t m_LRing[kRing] = {};
        void* m_LRingPtr[kRing] = {};
        std::vector<uint32_t> m_LKeys[kRing];
        uint64_t m_LFrame[kRing] = {};
        uint32_t m_LStamp[kRing] = {};
        int m_LRingAt = 0;
        uint32_t m_LNextStamp = 1;
        std::vector<uint32_t> m_Hidden;
        std::vector<Entry> m_LEntryData;
        bool m_PyramidFresh = false;      // Phase2 built this frame's final pyramid (TestLights uses it, else builds one)
        glm::mat4 m_PyramidVP{ 1.0f };    // the camera that pyramid was drawn with
    };

} // namespace Engine
