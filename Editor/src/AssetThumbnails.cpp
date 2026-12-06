#include "AssetThumbnails.h"

#include "Renderer/Camera.h"
#include "Renderer/Model.h"
#include "Renderer/SceneRenderer.h"
#include "Renderer/Texture.h"
#include "Renderer/Thumbnail.h"
#include "Runtime/ResourceLibrary.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Prefab.h"
#include "Scene/Scene.h"
#include "Core/Log.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>

using namespace Engine;
namespace fs = std::filesystem;

namespace {
    double Now() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    std::string Lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }
    bool IsModel(const std::string& ext) { return ext == ".gltf" || ext == ".glb" || ext == ".fbx" || ext == ".obj" || ext == ".dae"; }
}

AssetThumbnails::AssetThumbnails(std::string engineDir, std::string assetDir, std::string cacheDir)
    : m_EngineDir(std::move(engineDir)), m_AssetDir(std::move(assetDir)), m_CacheDir(std::move(cacheDir)) {}
AssetThumbnails::~AssetThumbnails() = default;

bool AssetThumbnails::Supports(const std::string& path) {
    const std::string ext = Lower(fs::path(path).extension().string());
    if (IsModel(ext) || ext == ".mat") return true;
    return ext == ".json" && path.rfind("Prefabs/", 0) == 0;
}

std::string AssetThumbnails::CacheFile(const std::string& path) const {
    std::error_code ec;
    const auto t = fs::last_write_time(fs::u8path(m_AssetDir + path), ec);
    if (ec) return {};
    const std::string key = path + "|" + std::to_string((long long)t.time_since_epoch().count()) + "|v2";
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : key) { h ^= c; h *= 1099511628211ull; }
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)h);
    return m_CacheDir + hex + ".bmp";
}

uint32_t AssetThumbnails::Get(const std::string& path) {
    if (!Supports(path)) return 0;
    Entry& e = m_Entries[path];
    const double now = Now();
    if (now - e.Checked > 2.0) {                     // has the file changed? (at most every 2 s per file)
        e.Checked = now;
        std::error_code ec;
        const auto t = fs::last_write_time(fs::u8path(m_AssetDir + path), ec);
        if (!ec && t != e.Time) {
            e.Time = t;
            e.Failed = false;
            if (!e.Queued) { e.Queued = true; m_Queue.push_back(path); }
        }
    }
    return e.Texture ? e.Texture->GetID() : 0;
}

void AssetThumbnails::Clear() { m_Entries.clear(); m_Queue.clear(); }

bool AssetThumbnails::Mean(const std::string& path, float rgb[3]) {
    auto it = m_Entries.find(path);
    if (it == m_Entries.end() || !it->second.Texture) return false;
    Texture2D& t = *it->second.Texture;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!ReadTextureScaled(t.GetID(), t.GetWidth(), t.GetHeight(), kSize, rgba, w, h) || rgba.empty()) return false;
    double s[3] = { 0, 0, 0 };
    for (size_t i = 0; i < rgba.size(); i += 4) for (int c = 0; c < 3; c++) s[c] += rgba[i + c];
    for (int c = 0; c < 3; c++) rgb[c] = (float)(s[c] / (rgba.size() / 4) / 255.0);
    return true;
}

void AssetThumbnails::Update(ResourceLibrary& resources, PrefabLibrary& prefabs) {
    // Cached pictures load at once (a few a frame); one new picture a frame
    int reads = 0;
    while (!m_Queue.empty()) {
        const std::string path = m_Queue.front();
        auto it = m_Entries.find(path);
        if (it == m_Entries.end()) { m_Queue.erase(m_Queue.begin()); continue; }
        Entry& e = it->second;
        const std::string file = CacheFile(path);
        std::shared_ptr<Texture2D> cached;
        if (!file.empty() && fs::exists(fs::u8path(file))) {
            if (reads >= 8) break;
            reads++;
            cached = std::make_shared<Texture2D>(file, true, false);   // a BMP (WriteBmp), as any image file loads
            if (cached->GetWidth() == 0) cached.reset();
        }
        m_Queue.erase(m_Queue.begin());
        e.Queued = false;
        if (cached) {
            e.Texture = std::move(cached);
            m_Loaded++;
            continue;
        }
        if (!Make(path, e, resources, prefabs)) e.Failed = true;
        break;                                       // one drawn picture a frame
    }
}

bool AssetThumbnails::Make(const std::string& path, Entry& out, ResourceLibrary& resources, PrefabLibrary& prefabs) {
    const std::string ext = Lower(fs::path(path).extension().string());
    Scene scene;
    scene.StudioLight.On = true;
    scene.StudioLight.Intensity = 3.5f;
    try {
        if (IsModel(ext)) {
            auto model = resources.LoadModel(path);
            if (!model) return false;
            Entity e = scene.CreateEntity("Model");
            auto& mr = e.Add<MeshRendererComponent>();
            mr.Geometry = model;
            mr.LocalOffset = model->GetGroundedMatrix(2.0f);
            mr.UseModelMaterials = model->HasTexturedMaterials();
        }
        else if (ext == ".mat") {
            Entity e = scene.CreateEntity("Material");
            auto& mr = e.Add<MeshRendererComponent>();
            mr.Geometry = resources.Sphere();
            MaterialSlot slot;
            slot.Path = path;
            slot.Asset = resources.LoadMaterial(path);
            mr.Materials.push_back(slot);
        }
        else {
            Entity root = prefabs.Instantiate(scene, path);
            if (!root) return false;
            root.Get<TransformComponent>().Position = glm::vec3(0.0f);
        }
    }
    catch (const std::exception& ex) {
        ENGINE_WARN("No thumbnail for {}: {}", path, ex.what());
        return false;
    }

    // Frame everything drawn: the world box of every mesh part
    glm::vec3 wmn(1e30f), wmx(-1e30f);
    bool any = false;
    for (auto [h, mr] : scene.Registry().view<MeshRendererComponent>().each()) {
        if (!mr.Geometry) continue;
        glm::vec3 mn, mx;
        mr.Geometry->GetLocalBounds(mn, mx);
        const glm::mat4 m = scene.GetWorldMatrix(h) * mr.LocalOffset;
        for (int i = 0; i < 8; i++) {
            const glm::vec3 c((i & 1) ? mx.x : mn.x, (i & 2) ? mx.y : mn.y, (i & 4) ? mx.z : mn.z);
            const glm::vec3 w = glm::vec3(m * glm::vec4(c, 1.0f));
            wmn = glm::min(wmn, w);
            wmx = glm::max(wmx, w);
            any = true;
        }
    }
    if (!any) { wmn = glm::vec3(-0.5f); wmx = glm::vec3(0.5f); }   // a prefab of lights / sounds only: the sky
    const glm::vec3 center = (wmn + wmx) * 0.5f;
    const float radius = std::max(0.5f * glm::length(wmx - wmn), 0.05f);
    Camera cam(30.0f, 1.0f, 0.01f, 100.0f);
    const float dist = radius / std::sin(glm::radians(15.0f)) * 1.02f;
    const float yaw = glm::radians(35.0f), pitch = glm::radians(22.0f);
    const glm::vec3 pos = center + glm::vec3(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)) * dist;
    cam.SetLens(30.0f, std::max(0.01f, dist * 0.02f), dist + radius * 10.0f);
    cam.SetAspect(1.0f);
    cam.SetPose(pos, glm::quatLookAt(glm::normalize(center - pos), glm::vec3(0.0f, 1.0f, 0.0f)));

    const uint32_t size = kSize * 2;                 // drawn at twice the size, box-filtered down (smooth edges)
    if (!m_Renderer) {
        m_Renderer = std::make_unique<SceneRenderer>(m_EngineDir, m_AssetDir, size, size);
        m_Renderer->Post.TAA = false;                // one frame: no history to blend
        m_Renderer->Post.Vignette = 0.0f;
        m_Renderer->Post.Grain = 0.0f;
        auto& sh = m_Renderer->Shadows();
        sh.CascadeCount = 1;
        sh.SunCacheFrom = 4;
    }
    m_Renderer->Shadows().ShadowDistance = dist + radius * 2.0f;
    m_Renderer->Render(scene, cam, size, size);
    // A second frame: the first one baked the sky
    m_Renderer->Render(scene, cam, size, size);

    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!ReadTextureScaled(m_Renderer->GetOutput(), size, size, kSize, rgba, w, h)) return false;
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
    out.Texture = std::make_shared<Texture2D>((uint32_t)w, (uint32_t)h, rgba.data(), true, false);
    m_Made++;

    // Kept for the next start (rows bottom-up, as BMP has them)
    if (const std::string file = CacheFile(path); !file.empty()) {
        std::error_code ec;
        fs::create_directories(fs::u8path(m_CacheDir), ec);
        const std::string tmp = file + ".tmp";
        if (WriteBmp(tmp, rgba.data(), (uint32_t)w, (uint32_t)h)) {
            fs::rename(fs::u8path(tmp), fs::u8path(file), ec);
            if (ec) fs::remove(fs::u8path(tmp), ec);
        }
    }
    return true;
}
