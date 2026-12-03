#pragma once
#include "Renderer/DrawList.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class Shader;

    // The GPU scene: still parts whose draw data stays on the GPU (desktop only: compute shaders and indirect draws).
    //
    // During Play, Static Mesh Renderers that have stood still (Scene::BuildDrawList decides who: see Scene.cpp) are
    // moved out of the per-frame draw list into here once: their InstanceData go into a buffer of their own, they are
    // sorted into batches once (one set for the camera, one for shadows), and each batch becomes an indirect draw
    // command. From then on the CPU only checks each frame that they haven't changed (a cheap signature: their local
    // transform, components and material revisions), and a compute pass (gpu_scene_cull.comp) does the per-view work
    // the CPU did: per section (a view) every part is tested against that view's frustum (plus a light's reach, the
    // camera's small-object culling, and for the lit pass this frame's Hi-Z pyramid from the pre-pass), and the visible
    // ones are added to their batch's command and written to that section's compacted index list. The passes then
    // draw the GPU scene's batches with glDrawElementsIndirect after the draw list's own (DrawListBatches,
    // RenderShadows), binding its instance buffer (binding 0) and the section's indices (binding 1, a range).
    //
    // Sections: 0 = the camera's lit pass (Hi-Z), 1 = the camera's pre-pass (frustum only: it makes the depth the
    // pyramid comes from), 2.. = the shadow views drawn this frame (not a cached cascade, not a cascade's moving-caster
    // overlay: these parts are still). A part that changes is taken out at once (its commands are never filled again)
    // and handed back to the draw list; parts join in batches (Rebuild), at most every RebuildInterval builds.
    class GpuScene {
    public:
        GpuScene();
        ~GpuScene();
        GpuScene(const GpuScene&) = delete;
        GpuScene& operator=(const GpuScene&) = delete;

        static bool Supported();                  // desktop GL with compute (false on the web)
        bool Usable() { return EnsureShader(); }  // its compute shader compiled (else nothing joins: the draw list keeps all)
        void SetShaderDir(const std::string& dir) { m_ShaderDir = dir; }
        void Reload();

        // One drawn part: its instance, its batch states (the shadow one with only what alpha tests need), its world box
        struct Part {
            InstanceData Inst;
            DrawBatch Camera, Shadow;
            bool Casts = false;                    // in shadow views
            glm::vec3 Center{ 0.0f }, Extent{ 0.0f };
            float Radius = 0.0f;                   // small-object culling, light reach
        };
        // An entity in the GPU scene: Scene compares its signature each build (Scene.cpp GpuSceneSignature)
        struct Member {
            uint32_t Key = 0;                      // entt integral
            uint64_t Signature = 0;
            glm::mat4 World{ 1.0f };               // with LocalOffset (handed back to the draw list's Residents on leaving)
            uint32_t FirstPart = 0, Parts = 0;
            bool Alive = true;
        };

        // Membership, by entity index (Scene skips these in its per-object loop)
        bool Contains(uint32_t index, uint32_t key) const { return index < m_ByIndex.size() && m_ByIndex[index] == key; }
        const std::vector<Member>& Members() const { return m_Members; }
        size_t PartCount() const { return m_PartCount; }
        bool Empty() const { return m_Members.empty(); }

        // Replaces everything (sorts the parts into batches, uploads). parts: in member order (FirstPart / Parts).
        void Rebuild(std::vector<Member> members, std::vector<Part> parts);
        void Clear();                              // nobody in it (GL objects kept)
        // A member changed: its parts are never drawn again from here (until the next Rebuild, which leaves it out)
        void Kill(size_t member);

        // Bookkeeping Scene keeps here: an epoch (Scene::DrawEpoch: a cleared or restored scene starts over), when the
        // next rebuild may run, and whether someone is waiting to join
        uint64_t Epoch = ~0ull;
        uint64_t NextRebuild = 0;
        bool JoinWanted = false;
        static constexpr uint64_t RebuildInterval = 30;   // builds between rebuilds (about half a second)
        static constexpr uint32_t StillBuilds = 2;        // a Static part joins after this many builds unmoved
        static constexpr uint64_t Cooldown = 600;         // a part that changed waits this many builds to come back

        // Per frame, after the draw list is built and uploaded: the pre-pass section and every shadow view drawn this
        // frame (from list.Views). camera: the jittered view-projection the passes draw with; smallObjects: the camera's
        // CullSmallObjects (0 = off) and lodFactor its distance factor (as BuildDrawList's)
        void CullViews(const DrawList& list, const glm::mat4& cameraVP, const glm::vec3& cameraPos, float smallObjects, float lodFactor);
        // After the pre-pass: the lit section against a Hi-Z pyramid (OcclusionCulling::Pyramid). Not called = the lit
        // pass draws the pre-pass section
        void CullLit(uint32_t hiz, int levels, const glm::uvec2& screen, const glm::mat4& viewProj);
        bool Ready() const { return m_Ready; }    // CullViews ran this frame with something in it

        // Drawing: the camera's section (the lit one when CullLit ran, else the pre-pass one), set by SceneRenderer before
        // each pass (-1: don't draw); a shadow view's section, or -1
        int CameraSection = -1;
        int ShadowSection(size_t view) const { return view < m_ViewSection.size() ? m_ViewSection[view] : -1; }
        bool LitCulled() const { return m_LitCulled; }
        // Binds the instances (0) and the section's indices (1), and points Cull at the section (DrawBatchGeometry)
        DrawList::GpuCull& Bind(int section);
        const std::vector<DrawBatch>& CameraBatches() const { return m_CameraBatches; }
        const std::vector<DrawBatch>& ShadowBatches() const { return m_ShadowBatches; }

        // Counts read back a few frames late (no wait): parts drawn by the lit pass, part x shadow view pairs drawn
        uint32_t LastDrawn() const { return m_LastDrawn; }
        uint32_t LastCasters() const { return m_LastCasters; }

    private:
        bool EnsureShader();
        void Dispatch(int firstSection, int sections);

        std::string m_ShaderDir;
        std::unique_ptr<Shader> m_Shader;
        std::vector<Member> m_Members;
        std::vector<uint32_t> m_ByIndex;           // entity index -> key (~0u = not a member)
        size_t m_PartCount = 0;
        std::vector<DrawBatch> m_CameraBatches, m_ShadowBatches;
        uint32_t m_CmdCount = 0;                   // commands a section: the camera batches, then the shadow ones
        std::vector<uint32_t> m_Template;          // one section's commands (instance counts 0)
        uint32_t m_Stride = 0;                     // indices a section (padded to the storage buffer offset alignment)
        std::vector<int> m_ViewSection;            // per list view
        int m_Sections = 0;
        bool m_Ready = false, m_LitCulled = false;
        DrawList::GpuCull m_Cull;

        // Buffers: instances, records (box, radius, commands, instance), the commands' first index in a section, views,
        // commands (sections x m_CmdCount), compacted indices (sections x m_Stride), stats
        uint32_t m_Instances = 0, m_Records = 0, m_Firsts = 0, m_Views = 0, m_Commands = 0, m_Out = 0, m_Stats = 0, m_TemplateBuf = 0;
        size_t m_ViewCap = 0, m_CmdCap = 0, m_OutCap = 0, m_TemplateCap = 0;
        struct Record { glm::vec4 Center, Extent; glm::uvec4 Info; };   // Center.w radius; Info: camera cmd, shadow cmd, instance, alive
        std::vector<Record> m_RecordData;
        struct View { glm::vec4 Planes[6]; glm::vec4 Sphere; glm::vec4 Params; };
        std::vector<View> m_ViewData;

        static constexpr int kRing = 4;
        uint32_t m_Ring[kRing] = {};
        void* m_RingPtr[kRing] = {};
        bool m_RingLit[kRing] = {};
        bool m_LitWas = false;                     // this frame's lit section was culled (its count is the lit pass's)
        int m_RingAt = 0;
        uint64_t m_Frames = 0;
        uint32_t m_LastDrawn = 0, m_LastCasters = 0;
    };

} // namespace Engine
