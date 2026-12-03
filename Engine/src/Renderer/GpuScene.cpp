#include "Renderer/GpuScene.h"
#include "Renderer/Renderable.h"
#include "Renderer/Shader.h"
#include "Core/Log.h"
#include "Core/Profiler.h"

#include <glad/glad.h>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace Engine {

#ifdef __EMSCRIPTEN__
    // WebGL2 has neither compute shaders nor indirect draws
    GpuScene::GpuScene() = default;
    GpuScene::~GpuScene() = default;
    bool GpuScene::Supported() { return false; }
    void GpuScene::Reload() {}
    void GpuScene::Rebuild(std::vector<Member>, std::vector<Part>) {}
    void GpuScene::Clear() { m_Members.clear(); m_ByIndex.clear(); m_PartCount = 0; }
    void GpuScene::Kill(size_t) {}
    void GpuScene::CullViews(const DrawList&, const glm::mat4&, const glm::vec3&, float, float) {}
    void GpuScene::CullLit(uint32_t, int, const glm::uvec2&, const glm::mat4&) {}
    DrawList::GpuCull& GpuScene::Bind(int) { return m_Cull; }
    bool GpuScene::EnsureShader() { return false; }
    void GpuScene::Dispatch(int, int) {}
#else

    namespace {
        constexpr uint32_t kNone = 0xFFFFFFFFu;
        constexpr int kHiZUnit = 31;

        void Grow(uint32_t buf, size_t& cap, size_t bytes) {
            if (bytes <= cap && cap != 0) return;
            cap = std::max<size_t>({ bytes, cap * 2, 256 });
            glNamedBufferData(buf, (GLsizeiptr)cap, nullptr, GL_DYNAMIC_DRAW);
        }

        // The six planes of a view-projection (Gribb / Hartmann), normalised: inside where dot(n, p) + d >= 0
        void Planes(const glm::mat4& m, glm::vec4 out[6]) {
            const glm::vec4 r0(m[0][0], m[1][0], m[2][0], m[3][0]), r1(m[0][1], m[1][1], m[2][1], m[3][1]),
                            r2(m[0][2], m[1][2], m[2][2], m[3][2]), r3(m[0][3], m[1][3], m[2][3], m[3][3]);
            out[0] = r3 + r0; out[1] = r3 - r0; out[2] = r3 + r1; out[3] = r3 - r1; out[4] = r3 + r2; out[5] = r3 - r2;
            for (int i = 0; i < 6; i++) {
                const float l = glm::length(glm::vec3(out[i]));
                if (l > 0.0f) out[i] /= l;
            }
        }
    }

    GpuScene::GpuScene() {
        glCreateBuffers(1, &m_Instances);
        glCreateBuffers(1, &m_Records);
        glCreateBuffers(1, &m_Firsts);
        glCreateBuffers(1, &m_Views);
        glCreateBuffers(1, &m_Commands);
        glCreateBuffers(1, &m_Out);
        glCreateBuffers(1, &m_TemplateBuf);
        glCreateBuffers(1, &m_Stats);
        glNamedBufferStorage(m_Stats, 16, nullptr, GL_DYNAMIC_STORAGE_BIT);
        glCreateBuffers(kRing, m_Ring);
        for (int i = 0; i < kRing; i++) {
            const GLbitfield f = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
            glNamedBufferStorage(m_Ring[i], 16, nullptr, f | GL_CLIENT_STORAGE_BIT);
            m_RingPtr[i] = glMapNamedBufferRange(m_Ring[i], 0, 16, f);
        }
    }

    GpuScene::~GpuScene() {
        for (int i = 0; i < kRing; i++) if (m_RingPtr[i]) glUnmapNamedBuffer(m_Ring[i]);
        glDeleteBuffers(kRing, m_Ring);
        uint32_t bufs[] = { m_Instances, m_Records, m_Firsts, m_Views, m_Commands, m_Out, m_TemplateBuf, m_Stats };
        glDeleteBuffers((GLsizei)std::size(bufs), bufs);
    }

    bool GpuScene::Supported() { return true; }

    void GpuScene::Reload() { if (m_Shader) m_Shader->Reload(); }

    bool GpuScene::EnsureShader() {
        if (m_ShaderDir.empty()) return false;
        if (!m_Shader) m_Shader = Shader::CreateCompute(m_ShaderDir + "/gpu_scene_cull.comp");
        return m_Shader->Valid();
    }

    void GpuScene::Clear() {
        m_Members.clear();
        m_ByIndex.clear();
        m_PartCount = 0;
        m_CameraBatches.clear();
        m_ShadowBatches.clear();
        m_RecordData.clear();
        m_CmdCount = 0;
        m_Ready = false;
        m_LitCulled = false;
        CameraSection = -1;
        m_ViewSection.clear();
    }

    void GpuScene::Rebuild(std::vector<Member> members, std::vector<Part> parts) {
        Clear();
        if (members.empty() || parts.empty()) return;
        m_Members = std::move(members);
        m_PartCount = parts.size();
        for (const Member& m : m_Members) {
            const uint32_t index = m.Key & 0xFFFFFu;            // entt's entity index (the low 20 bits)
            if (index >= m_ByIndex.size()) m_ByIndex.resize(size_t(index) + 1, kNone);
            m_ByIndex[index] = m.Key;
        }

        // Batches: the parts sorted by state, equal neighbours one batch; each batch one command. A section's indices hold
        // each batch's parts from its First (camera and shadow batches both count from 0: a section is one or the other)
        m_RecordData.assign(parts.size(), Record{});
        m_Cull = DrawList::GpuCull{};
        std::vector<uint32_t> firsts;
        auto group = [&](bool shadow, std::vector<DrawBatch>& out) {
            std::vector<uint32_t> order;
            for (uint32_t i = 0; i < (uint32_t)parts.size(); i++) if (!shadow || parts[i].Casts) order.push_back(i);
            auto state = [&](uint32_t i) -> const DrawBatch& { return shadow ? parts[i].Shadow : parts[i].Camera; };
            std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return state(a) < state(b); });
            uint32_t slot = 0;
            for (size_t k = 0; k < order.size();) {
                size_t e = k + 1;
                while (e < order.size() && state(order[e]).SameState(state(order[k]))) e++;
                DrawBatch b = state(order[k]);
                IndexedDraw d;
                if (!b.Geometry || !b.Geometry->GetIndexedDraw(b.Part, d) || d.Count == 0) { k = e; continue; }   // (Scene checked)
                b.First = slot;
                b.Count = (uint32_t)(e - k);
                b.Cmd = (int32_t)m_CmdCount++;
                m_Cull.Vaos.push_back(d.Vao);
                m_Cull.Tris.push_back(0);                   // (the stats count what the GPU kept: LastDrawn)
                m_Template.insert(m_Template.end(), { d.Count, 0u, d.FirstIndex, 0u, 0u });
                firsts.push_back(slot);
                for (size_t j = k; j < e; j++) {
                    Record& r = m_RecordData[order[j]];
                    (shadow ? r.Info.y : r.Info.x) = (uint32_t)b.Cmd;
                }
                slot += b.Count;
                out.push_back(b);
                k = e;
            }
        };
        m_Template.clear();
        for (Record& r : m_RecordData) r.Info = glm::uvec4(kNone, kNone, 0u, 1u);
        group(false, m_CameraBatches);
        group(true, m_ShadowBatches);
        for (uint32_t i = 0; i < (uint32_t)parts.size(); i++) {
            Record& r = m_RecordData[i];
            r.Center = glm::vec4(parts[i].Center, parts[i].Radius);
            r.Extent = glm::vec4(parts[i].Extent, 0.0f);
            r.Info.z = i;
        }
        GLint align = 256;
        glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &align);
        const uint32_t a = (uint32_t)std::max(align / 4, 1);
        m_Stride = (uint32_t)((parts.size() + a - 1) / a * a);

        std::vector<InstanceData> inst(parts.size());
        for (size_t i = 0; i < parts.size(); i++) inst[i] = parts[i].Inst;
        glNamedBufferData(m_Instances, (GLsizeiptr)(inst.size() * sizeof(InstanceData)), inst.data(), GL_STATIC_DRAW);
        glNamedBufferData(m_Records, (GLsizeiptr)(m_RecordData.size() * sizeof(Record)), m_RecordData.data(), GL_DYNAMIC_DRAW);
        glNamedBufferData(m_Firsts, (GLsizeiptr)(std::max<size_t>(firsts.size(), 1) * 4), firsts.empty() ? nullptr : firsts.data(), GL_STATIC_DRAW);
        m_TemplateCap = 0;                                   // the per-section template copies grow again in CullViews
        m_Cull.Commands = m_Commands;
        m_Cull.Indices = m_Out;
        m_Cull.CmdCount = m_CmdCount;
        m_Cull.DrawPlain = false;
    }

    void GpuScene::Kill(size_t member) {
        if (member >= m_Members.size() || !m_Members[member].Alive) return;
        Member& m = m_Members[member];
        m.Alive = false;
        const uint32_t index = m.Key & 0xFFFFFu;
        if (index < m_ByIndex.size()) m_ByIndex[index] = kNone;
        // its records: never drawn again (Info.w = 0)
        for (uint32_t p = m.FirstPart; p < m.FirstPart + m.Parts && p < m_RecordData.size(); p++) {
            m_RecordData[p].Info.w = 0;
            glNamedBufferSubData(m_Records, (GLintptr)(p * sizeof(Record) + offsetof(Record, Info) + 12), 4, &m_RecordData[p].Info.w);
        }
    }

    void GpuScene::CullViews(const DrawList& list, const glm::mat4& cameraVP, const glm::vec3& cameraPos, float smallObjects, float lodFactor) {
        m_Ready = false;
        m_LitCulled = false;
        CameraSection = -1;
        m_ViewSection.assign(list.Views.size(), -1);
        if (m_CmdCount == 0 || m_PartCount == 0 || !EnsureShader()) return;

        // Last frame's counts into the ring; the slot about to be reused holds those of kRing frames ago (no wait)
        if (m_Frames > 0) {
            glCopyNamedBufferSubData(m_Stats, m_Ring[m_RingAt], 0, 0, 16);
            m_RingLit[m_RingAt] = m_LitWas;
            m_RingAt = (m_RingAt + 1) % kRing;
        }
        if (m_Frames >= (uint64_t)kRing + 1) {
            const uint32_t* v = (const uint32_t*)m_RingPtr[m_RingAt];
            if (v) { m_LastDrawn = m_RingLit[m_RingAt] ? v[0] : v[1]; m_LastCasters = v[2]; }
        }
        m_Frames++;

        // Sections: 0 lit, 1 pre-pass, then the shadow views drawn this frame that take still casters
        m_ViewData.clear();
        auto addView = [&](const glm::mat4& vp, const glm::vec4& sphere, const glm::vec4& params) {
            View v;
            Planes(vp, v.Planes);
            v.Sphere = sphere;
            v.Params = params;
            m_ViewData.push_back(v);
        };
        const float small = smallObjects > 0.0f ? smallObjects * std::tan(glm::radians(30.0f)) : 0.0f;
        const glm::vec4 camParams(1.0f, small, lodFactor, 0.0f);           // x kind: 1 = lit (Hi-Z), 0 = pre-pass, 2 = shadow
        addView(cameraVP, glm::vec4(cameraPos, -1.0f), camParams);
        addView(cameraVP, glm::vec4(cameraPos, -1.0f), glm::vec4(0.0f, small, lodFactor, 0.0f));
        for (size_t v = 0; v < list.Views.size(); v++) {
            const ShadowView& view = list.Views[v];
            if (view.Cached || view.SunPass == 2 || m_ShadowBatches.empty()) continue;   // kept from earlier / moving casters only
            glm::vec4 sphere(0.0f, 0.0f, 0.0f, -1.0f);
            if (view.Light >= 0 && view.Light < (int)list.Lights.size()) sphere = glm::vec4(list.Lights[(size_t)view.Light].Pos, view.Reach);
            m_ViewSection[v] = (int)m_ViewData.size();
            addView(view.ViewProj, sphere, glm::vec4(2.0f, 0.0f, 0.0f, 0.0f));
        }
        m_Sections = (int)m_ViewData.size();

        // Per frame: the views, fresh commands (instance counts 0, copied from a template on the GPU), room for the indices
        // (made anew each frame: writing into the one last frame's dispatch still reads made the CPU wait for the GPU)
        if (m_ViewData.size() * sizeof(View) > m_ViewCap) m_ViewCap = std::max<size_t>(m_ViewData.size() * sizeof(View) * 2, 4096);
        glNamedBufferData(m_Views, (GLsizeiptr)m_ViewCap, nullptr, GL_STREAM_DRAW);
        glNamedBufferSubData(m_Views, 0, (GLsizeiptr)(m_ViewData.size() * sizeof(View)), m_ViewData.data());
        const size_t sectionBytes = size_t(m_CmdCount) * 5 * 4;
        if (m_TemplateCap < sectionBytes * (size_t)m_Sections) {
            const int cap = std::max(m_Sections, 8) * 2;
            std::vector<uint32_t> all;
            all.reserve(m_Template.size() * (size_t)cap);
            for (int s = 0; s < cap; s++) all.insert(all.end(), m_Template.begin(), m_Template.end());
            m_TemplateCap = sectionBytes * (size_t)cap;
            glNamedBufferData(m_TemplateBuf, (GLsizeiptr)m_TemplateCap, all.data(), GL_STATIC_DRAW);
            m_CmdCap = 0;
        }
        Grow(m_Commands, m_CmdCap, m_TemplateCap);
        glCopyNamedBufferSubData(m_TemplateBuf, m_Commands, 0, 0, (GLsizeiptr)(sectionBytes * (size_t)m_Sections));
        Grow(m_Out, m_OutCap, size_t(m_Stride) * 4 * (size_t)m_Sections);
        const uint32_t zero = 0;
        glClearNamedBufferData(m_Stats, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        m_Cull.Commands = m_Commands;
        m_Cull.Indices = m_Out;

        Dispatch(1, m_Sections - 1);                 // the pre-pass and the shadow views
        m_LitWas = false;
        CameraSection = 1;
        m_Ready = true;
    }

    void GpuScene::CullLit(uint32_t hiz, int levels, const glm::uvec2& screen, const glm::mat4& viewProj) {
        if (!m_Ready || !hiz || !m_Shader) return;
        m_Shader->SetMat4("u_ViewProj", viewProj);
        m_Shader->SetVec2("u_Screen", glm::vec2(screen));
        m_Shader->SetInt("u_Levels", levels);
        glBindTextureUnit(kHiZUnit, hiz);
        Dispatch(0, 1);
        glBindTextureUnit(kHiZUnit, 0);
        m_LitCulled = m_LitWas = true;
    }

    void GpuScene::Dispatch(int firstSection, int sections) {
        if (sections <= 0) return;
        // (the program is left bound: every pass binds its own. A glGet of the current one made the CPU wait for a
        // GPU-bound frame to drain, about 6.7 ms on the village)
        Shader& cs = *m_Shader;
        cs.SetInt("u_Count", (int)m_PartCount);
        cs.SetInt("u_SectionBase", firstSection);
        cs.SetInt("u_CmdCount", (int)m_CmdCount);
        cs.SetInt("u_Stride", (int)m_Stride);
        cs.SetInt("u_HiZ", kHiZUnit);
        cs.Bind();
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, m_Records);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, m_Views);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, m_Commands);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, m_Out);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, m_Firsts);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 16, m_Stats);
        glDispatchCompute((uint32_t)(m_PartCount + 63) / 64, (uint32_t)sections, 1);
        glMemoryBarrier(GL_COMMAND_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
    }

    DrawList::GpuCull& GpuScene::Bind(int section) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_Instances);
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 1, m_Out, (GLintptr)(size_t(section) * m_Stride * 4), (GLsizeiptr)(size_t(m_Stride) * 4));
        m_Cull.Section = section;
        return m_Cull;
    }

#endif

} // namespace Engine
