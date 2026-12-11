#include "Renderer/PostShaders.h"
#include "Renderer/PostProcess.h"
#include "Renderer/Shader.h"
#include "Renderer/Texture.h"
#include "RHI/Gfx.h"
#include "Core/Log.h"
#include "Core/Mounts.h"

#include <chrono>
#include <cmath>
#include <filesystem>

namespace Engine {

    namespace {
        double Now() {
            using namespace std::chrono;
            return duration<double>(steady_clock::now().time_since_epoch()).count();
        }
        int64_t FileStamp(const std::string& file) {
            std::error_code ec;
            const auto t = std::filesystem::last_write_time(std::filesystem::u8path(file), ec);
            return ec ? 0 : (int64_t)t.time_since_epoch().count();
        }
    }

    PostShaders::PostShaders(const std::string& engineDir, const std::string& assetDir)
        : m_EngineDir(engineDir), m_AssetDir(assetDir), m_Start(Now()) {}

    PostShaders::~PostShaders() {
        if (m_CaptureTex) Gfx::DeleteTexture(m_CaptureTex);
        if (m_CaptureFBO) Gfx::DeleteFramebuffer(m_CaptureFBO);
        if (m_Placeholder) Gfx::DeleteTexture(m_Placeholder);
    }

    PostShaders::Entry* PostShaders::Get(const std::string& path) {
        auto it = m_Shaders.find(path);
        if (it == m_Shaders.end()) {
            Entry e;
            e.File = Mounts::File(m_AssetDir, path);
            e.Stamp = FileStamp(e.File);
            e.Program = std::make_unique<Shader>(m_EngineDir + "Shaders/tonemap.vert", e.File);
            e.Program->QuietMissing = true;          // a param the shader doesn't use is not an error
            it = m_Shaders.emplace(path, std::move(e)).first;
        }
        Entry& e = it->second;
        if (!e.Program->Valid()) {
            if (!e.Reported) {
                ENGINE_ERROR("Post shader {}: {}", path, e.Program->LastError().empty() ? std::string("could not be read") : e.Program->LastError());
                e.Reported = true;
            }
            return nullptr;
        }
        return &e;
    }

    uint32_t PostShaders::TextureFor(const std::string& path) {
        auto it = m_Textures.find(path);
        if (it == m_Textures.end())   // as stored (no sRGB decoding: the picture here is display colours), uncompressed
            it = m_Textures.emplace(path, std::make_shared<Texture2D>(Mounts::File(m_AssetDir, path), false, false)).first;
        const uint32_t id = it->second ? it->second->GetID() : 0;
        if (id) return id;
        if (!m_Placeholder) {
            Gfx::TextureDesc d;
            d.Fmt = Gfx::Format::RGBA8;
            m_Placeholder = Gfx::CreateTexture(d);
            const uint8_t black[4] = { 0, 0, 0, 255 };
            Gfx::UploadTexture(m_Placeholder, 0, 0, 0, 0, 1, 1, 1, Gfx::Format::RGBA8, black, 4);
        }
        return m_Placeholder;
    }

    void PostShaders::Reload() {
        for (auto& [path, e] : m_Shaders) {
            e.Program->Reload();
            e.Stamp = FileStamp(e.File);
            e.Reported = false;
        }
        m_Textures.clear();
    }

    void PostShaders::ResetCapture() { m_CaptureTime = -1.0; }

    void PostShaders::Capture(uint32_t srcFBO, uint32_t w, uint32_t h) {
        if (!m_CaptureTex || m_CaptureW != w || m_CaptureH != h) {
            if (m_CaptureTex) Gfx::DeleteTexture(m_CaptureTex);
            if (m_CaptureFBO) Gfx::DeleteFramebuffer(m_CaptureFBO);
            m_CaptureTex = Gfx::CreateRenderTexture(Gfx::Format::RGBA8, w, h);
            m_CaptureFBO = Gfx::CreateFramebufferWith(m_CaptureTex);
            m_CaptureW = w; m_CaptureH = h;
        }
        Gfx::BlitFramebuffer(srcFBO, m_CaptureFBO, 0, 0, (int)w, (int)h, 0, 0, (int)w, (int)h, false);
        Gfx::BindFramebuffer(0);
        m_CaptureTime = Now();
    }

    void PostShaders::Apply(PostProcess& pp, const std::vector<Scene::PostShader>& list, uint32_t captureRequest, uint32_t width, uint32_t height) {
        const double now = Now();
        m_Frame++;
        if (now - m_LastCheck > 1.0) {               // a shader file saved: compile it again
            m_LastCheck = now;
            for (auto& [path, e] : m_Shaders)
                if (const int64_t s = FileStamp(e.File); s != 0 && s != e.Stamp) {
                    e.Stamp = s;
                    e.Reported = false;
                    if (e.Program->Reload()) ENGINE_INFO("Post shader {} reloaded", path);
                }
        }
        const bool haveCapture = m_CaptureTex != 0 && m_CaptureTime >= 0.0;
        for (const Scene::PostShader& p : list) {
            if (!p.Enabled || p.Path.empty()) continue;
            Entry* e = Get(p.Path);
            if (!e) continue;
            pp.ApplyPass(*e->Program, [&](Shader& s, uint32_t src) {
                s.SetVec2("u_Resolution", glm::vec2((float)width, (float)height));
                s.SetFloat("u_Time", (float)std::fmod(now - m_Start, 3600.0));
                s.SetInt("u_Frame", m_Frame);
                s.SetFloat("u_CaptureAge", haveCapture ? (float)(now - m_CaptureTime) : -1.0f);
                s.SetInt("u_Captured", 1);
                Gfx::BindTexture(1, haveCapture ? m_CaptureTex : src);
                uint32_t unit = 2;
                for (const Scene::PostShaderParam& q : p.Params) {
                    switch (q.Size) {
                    case 0:
                        if (unit >= 8) break;          // units 2..7 for the shader's own textures
                        s.SetInt(q.Name, (int)unit);
                        Gfx::BindTexture(unit++, TextureFor(q.Texture));
                        break;
                    case 1: s.SetFloat(q.Name, q.Value.x); break;
                    case 2: s.SetVec2(q.Name, glm::vec2(q.Value)); break;
                    case 3: s.SetVec3(q.Name, glm::vec3(q.Value)); break;
                    default: s.SetVec4(q.Name, q.Value); break;
                    }
                }
            });
        }
        for (uint32_t u = 1; u < 8; u++) Gfx::BindTexture(u, 0);
        if (captureRequest != m_CaptureSeen) {
            m_CaptureSeen = captureRequest;
            Capture(pp.GetOutputFramebuffer(), width, height);
        }
    }

} // namespace Engine
