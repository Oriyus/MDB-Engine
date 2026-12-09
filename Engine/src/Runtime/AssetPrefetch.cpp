#include "Runtime/AssetPrefetch.h"
#include "Core/Mounts.h"
#include "Renderer/TextureCompress.h"
#include "Renderer/Model.h"
#include "Scene/SceneSerializer.h"
#include "Core/Profiler.h"

#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace Engine::AssetPrefetch {

    namespace {
        struct Job {
            std::string Scene, AssetDir, BuiltinModel, CacheDir;
            json SceneJson;                                    // parsed (taken by SceneSerializer::Load)
            bool HasScene = false;
            bool Background = false;
            std::unordered_set<std::string> Loaded;            // keys of what is loaded already
            std::unordered_set<std::string> CacheNames;        // entries in the texture cache folder (without .mdbtex)
            std::atomic<bool> Stop{ false }, Done{ false };
            std::atomic<int> Total{ 1 }, Finished{ 0 };
            float Shown = 0.0f;                                // the most Progress has said (totals grow as images turn up)
            std::thread Thread;
            // Results: under g_Mutex
            std::unordered_map<std::string, std::unique_ptr<Assimp::Importer>> Models;
            std::unordered_map<std::string, std::string> Files;
            Stats St;
        };

        std::mutex g_Mutex;                                     // the job list and every job's results
        std::vector<std::unique_ptr<Job>> g_Jobs;
        void DropAll();
        struct AtExit { ~AtExit() { DropAll(); } } g_AtExit;   // join any worker before the statics above go

        std::string Key(const std::string& path) {
            const auto s = fs::u8path(path).lexically_normal().generic_u8string();
            return std::string(s.begin(), s.end());
        }

        bool ReadAll(const std::string& path, std::string& out) {
            std::ifstream f(fs::u8path(path), std::ios::binary | std::ios::ate);
            if (!f) return false;
            const std::streamoff size = f.tellg();
            if (size <= 0) return false;
            out.resize((size_t)size);
            f.seekg(0);
            return (bool)f.read(out.data(), size);
        }

        std::string LowerExt(const std::string& s) {
            const size_t dot = s.find_last_of('.');
            if (dot == std::string::npos || s.find('/', dot) != std::string::npos) return "";
            std::string e = s.substr(dot);
            std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            return e;
        }

        // fn(i) for i in [0, count) on up to hardware threads - 1 workers pulling the next index (models differ in size)
        void Pool(size_t count, const std::function<void(size_t)>& fn) {
            if (count == 0) return;
#ifdef __EMSCRIPTEN__
            for (size_t i = 0; i < count; i++) fn(i);
#else
            const size_t hw = std::max<size_t>(2, std::thread::hardware_concurrency());
            const size_t n = std::min(count, hw - 1);
            std::atomic<size_t> next{ 0 };
            auto run = [&] { for (size_t i; (i = next.fetch_add(1)) < count;) fn(i); };
            std::vector<std::thread> threads;
            for (size_t k = 1; k < n; k++) threads.emplace_back([&] { Profiler::SetThreadName("Asset reader"); run(); });
            run();
            for (auto& t : threads) t.join();
#endif
        }

        void Run(Job& job) {
            Profiler::SetThreadName("Asset prefetch");
            PROFILE_SCOPE("Read a level ahead");
            const auto t0 = std::chrono::steady_clock::now();
            auto finish = [&] {
                std::lock_guard<std::mutex> lock(g_Mutex);
                job.St.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                job.Finished = job.Total.load();
                job.Done = true;
            };
            std::string sceneBytes;
            if (!ReadAll(job.Scene, sceneBytes)) { finish(); return; }
            json root = json::parse(sceneBytes, nullptr, false);
            if (root.is_discarded()) { finish(); return; }   // (the load reads it again and reports the error)

            // What the level uses: models, images and terrain files, through prefabs and material files
            std::vector<std::string> models, images, terrains;
            std::unordered_set<std::string> seen, walked;
            auto add = [&](std::vector<std::string>& list, const std::string& path) {
                const std::string k = Key(path);
                if (job.Loaded.count(k) || !seen.insert(k).second) return;
                list.push_back(path);
            };
            std::function<void(const json&, const std::string&)> walk = [&](const json& j, const std::string& key) {
                if (j.is_object()) { for (auto it = j.begin(); it != j.end(); ++it) walk(it.value(), it.key()); return; }
                if (j.is_array()) { for (const json& x : j) walk(x, key); return; }
                if (!j.is_string()) return;
                const std::string& s = j.get_ref<const std::string&>();
                if (s == "model" && key == "geometry" && !job.BuiltinModel.empty()) { add(models, job.BuiltinModel); return; }
                if (s.rfind("model:", 0) == 0) {
                    std::string rel = s.substr(6);
                    if (const size_t h = rel.find('#'); h != std::string::npos) rel.resize(h);
                    add(models, Mounts::File(job.AssetDir, rel));
                    return;
                }
                if (s.rfind("texture:", 0) == 0) { add(images, Mounts::File(job.AssetDir, s.substr(8))); return; }
                if (s.rfind("normal:", 0) == 0) { add(images, Mounts::File(job.AssetDir, s.substr(7))); return; }
                const std::string ext = LowerExt(s);
                if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp") add(images, Mounts::File(job.AssetDir, s));
                else if (ext == ".terrain") add(terrains, Mounts::File(job.AssetDir, s));
                else if (ext == ".glb" || ext == ".gltf" || ext == ".fbx" || ext == ".obj" || ext == ".dae") add(models, Mounts::File(job.AssetDir, s));
                else if (ext == ".mat" || (ext == ".json" && key == "prefab")) {
                    if (!walked.insert(Key(Mounts::File(job.AssetDir, s))).second) return;
                    std::string text;
                    if (!ReadAll(Mounts::File(job.AssetDir, s), text)) return;
                    const json inner = json::parse(text, nullptr, false);
                    if (!inner.is_discarded()) walk(inner, "");
                }
            };
            walk(root, "");
            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                job.SceneJson = std::move(root);
                job.HasScene = true;
                job.St.Files++;
            }
            job.Total = 1 + (int)(models.size() + images.size() + terrains.size());
            job.Finished = 1;

            // Models: imported in parallel; each lists the image files it names and the cache keys of its embedded ones
            std::mutex local;
            std::vector<std::string> modelImages;
            std::unordered_set<uint64_t> keys;                  // texture cache keys (content + sRGB)
            const bool cache = !job.CacheDir.empty();
            Pool(models.size(), [&](size_t i) {
                if (job.Stop) return;
                PROFILE_SCOPE("Import model");
                const std::string& path = models[i];
                auto imp = std::make_unique<Assimp::Importer>();
                const aiScene* sc = imp->ReadFile(path, ModelImportFlags());
                if (sc) { Model::FlattenImport(*imp, path); sc = imp->GetScene(); }   // as Model would, here on the worker
                if (sc && !(sc->mFlags & AI_SCENE_FLAGS_INCOMPLETE) && sc->mNumMeshes > 0) {
                    const fs::path base = fs::u8path(path).parent_path();
                    std::vector<std::string> found;
                    std::vector<uint64_t> found_keys;
                    for (unsigned m = 0; m < sc->mNumMaterials; m++)
                        for (int t = aiTextureType_DIFFUSE; t <= (int)AI_TEXTURE_TYPE_MAX; t++)
                            for (unsigned k = 0; k < sc->mMaterials[m]->GetTextureCount((aiTextureType)t); k++) {
                                aiString str;
                                if (sc->mMaterials[m]->GetTexture((aiTextureType)t, k, &str) != AI_SUCCESS) continue;
                                if (const aiTexture* emb = sc->GetEmbeddedTexture(str.C_Str())) {
                                    if (cache && emb->mHeight == 0) {
                                        uint64_t a, b, n;
                                        TextureCompress::ContentKeys(emb->pcData, emb->mWidth, a, b, &n);
                                        found_keys.push_back(a);
                                        found_keys.push_back(b);
                                        found_keys.push_back(n);
                                    }
                                    continue;
                                }
                                std::string rel = str.C_Str();
                                std::replace(rel.begin(), rel.end(), '\\', '/');
                                std::error_code ec;
                                fs::path p = base / fs::u8path(rel);
                                if (!fs::exists(p, ec)) p = base / fs::u8path(rel).filename();
                                if (fs::exists(p, ec)) { const auto u = p.generic_u8string(); found.emplace_back(u.begin(), u.end()); }
                            }
                    {
                        std::lock_guard<std::mutex> lock(local);
                        modelImages.insert(modelImages.end(), found.begin(), found.end());
                        keys.insert(found_keys.begin(), found_keys.end());
                    }
                    std::lock_guard<std::mutex> lock(g_Mutex);
                    job.Models[Key(path)] = std::move(imp);
                    job.St.Models++;
                }
                job.Finished++;
            });
            for (const std::string& p : modelImages) add(images, p);
            job.Total = job.Finished + (int)(images.size() + terrains.size());   // images seen through models too

            // Image and terrain files
            std::vector<std::string> files = images;
            files.insert(files.end(), terrains.begin(), terrains.end());
            Pool(files.size(), [&](size_t i) {
                if (job.Stop) return;
                PROFILE_SCOPE("Read image or terrain");
                std::string bytes;
                if (ReadAll(files[i], bytes)) {
                    const bool image = i < images.size();
                    if (image && cache) {
                        uint64_t a, b, n;
                        TextureCompress::ContentKeys(bytes.data(), bytes.size(), a, b, &n);
                        std::lock_guard<std::mutex> lock(local);
                        keys.insert(a);
                        keys.insert(b);
                        keys.insert(n);
                    }
                    std::lock_guard<std::mutex> lock(g_Mutex);
                    job.Files[Key(files[i])] = std::move(bytes);
                    job.St.Files++;
                }
                job.Finished++;
            });

            // Texture cache entries for those images (both sRGB keys; the alpha-tested variants too)
            if (cache && !job.Stop) {
                std::vector<std::string> entries;
                for (uint64_t k : keys) {
                    const std::string name = TextureCompress::HashName(k);
                    if (job.CacheNames.count(name)) entries.push_back(name);
                    for (const std::string& n : job.CacheNames)
                        if (n.size() > name.size() && n.compare(0, name.size() + 2, name + "-a") == 0) entries.push_back(n);
                }
                job.Total = job.Finished + (int)entries.size();
                Pool(entries.size(), [&](size_t i) {
                    if (job.Stop) return;
                    PROFILE_SCOPE("Read texture cache");
                    const std::string path = job.CacheDir + entries[i] + ".mdbtex";
                    std::string bytes;
                    if (ReadAll(path, bytes)) {
                        std::lock_guard<std::mutex> lock(g_Mutex);
                        job.Files[Key(path)] = std::move(bytes);
                        job.St.Files++;
                    }
                    job.Finished++;
                });
            }
            finish();
        }

        Job* Find(const std::string& key) {
            for (auto& j : g_Jobs) if (j->Scene == key) return j.get();
            return nullptr;
        }

        // Stop and join jobs matching `drop` (g_Mutex not held: the workers take it)
        void Drop(const std::function<bool(const Job&)>& drop) {
            std::vector<std::unique_ptr<Job>> gone;
            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                for (auto it = g_Jobs.begin(); it != g_Jobs.end();) {
                    if (drop(**it)) { (*it)->Stop = true; gone.push_back(std::move(*it)); it = g_Jobs.erase(it); }
                    else ++it;
                }
            }
            for (auto& j : gone) if (j->Thread.joinable()) j->Thread.join();
        }

        Job* Make(const std::string& key, const Sources& src, bool background) {
            auto job = std::make_unique<Job>();
            job->Scene = key;
            job->AssetDir = src.AssetDir;
            job->BuiltinModel = src.BuiltinModel;
            job->Background = background;
            for (const std::string& l : src.Loaded) job->Loaded.insert(Key(l));
            if (TextureCompress::Enabled() && !TextureCompress::CacheDir().empty()) {
                job->CacheDir = TextureCompress::CacheDir();
                std::error_code ec;
                for (fs::directory_iterator it(fs::u8path(job->CacheDir), ec), end; !ec && it != end; it.increment(ec))
                    if (it->path().extension() == ".mdbtex") {
                        const auto s = it->path().stem().u8string();
                        job->CacheNames.emplace(s.begin(), s.end());
                    }
            }
            Job* raw = job.get();
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Jobs.push_back(std::move(job));
            return raw;
        }
    }

    bool Enabled() {
        static const bool on = [] { const char* v = std::getenv("MDB_PREFETCH"); return !(v && std::string(v) == "0"); }();
        return on;
    }

    unsigned int ModelImportFlags() {
        return aiProcess_Triangulate | aiProcess_GenSmoothNormals | aiProcess_JoinIdenticalVertices |
               aiProcess_SortByPType | aiProcess_LimitBoneWeights;   // at most 4 bones per vertex
    }

    void Start(const std::string& sceneFile, const Sources& sources) {
        if (!Enabled()) return;
        const std::string key = Key(sceneFile);
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (Find(key)) return;
        }
        Drop([](const Job& j) { return j.Background; });
        Job* job = Make(key, sources, true);
#ifdef __EMSCRIPTEN__
        Run(*job);
#else
        job->Thread = std::thread([job] { Run(*job); });
#endif
    }

    void StartStream(const std::string& sceneFile, const Sources& sources) {
        if (!Enabled()) return;
        const std::string key = Key(sceneFile);
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (Find(key)) return;
        }
        Job* job = Make(key, sources, false);           // not Background: Start keeps it
#ifdef __EMSCRIPTEN__
        Run(*job);
#else
        job->Thread = std::thread([job] { Run(*job); });
#endif
    }

    void LoadNow(const std::string& sceneFile) {
        if (!Enabled()) return;
        const std::string key = Key(sceneFile);
        Job* job = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            job = Find(key);
        }
        if (!job) return;                                    // nothing read ahead: the load reads its own files
        if (job->Thread.joinable()) job->Thread.join();     // the background job for it: wait for the rest
    }

    float Progress(const std::string& sceneFile) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        Job* job = Find(Key(sceneFile));
        if (!job) return -1.0f;
        if (job->Done) return 1.0f;
        job->Shown = std::max(job->Shown, std::clamp((float)job->Finished / (float)std::max(job->Total.load(), 1), 0.0f, 0.99f));
        return job->Shown;
    }

    bool Ready(const std::string& sceneFile) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        const Job* job = Find(Key(sceneFile));
        return job && job->Done;
    }

    void Release(const std::string& sceneFile) {
        const std::string key = Key(sceneFile);
        Drop([&](const Job& j) { return j.Scene == key; });
    }

    void Cancel() { Drop([](const Job&) { return true; }); }
    namespace { void DropAll() { Cancel(); } }

    std::unique_ptr<Assimp::Importer> TakeModel(const std::string& path) {
        if (!Enabled()) return nullptr;
        const std::string key = Key(path);
        std::lock_guard<std::mutex> lock(g_Mutex);
        for (auto& j : g_Jobs) {
            const auto it = j->Models.find(key);
            if (it == j->Models.end()) continue;
            auto imp = std::move(it->second);
            j->Models.erase(it);
            j->St.ModelsTaken++;
            return imp;
        }
        return nullptr;
    }

    Sources SourcesFrom(const ResourceRegistry& r) {
        Sources s;
        s.AssetDir = r.AssetDir;
        s.BuiltinModel = r.BuiltinModel;
        if (r.LoadedAssets) s.Loaded = r.LoadedAssets();
        return s;
    }

    bool TakeScene(const std::string& path, json& root) {
        if (!Enabled()) return false;
        const std::string key = Key(path);
        std::lock_guard<std::mutex> lock(g_Mutex);
        for (auto& j : g_Jobs) {
            if (j->Scene != key || !j->HasScene) continue;
            root = std::move(j->SceneJson);
            j->HasScene = false;
            j->St.FilesTaken++;
            return true;
        }
        return false;
    }

    bool TakeFile(const std::string& path, std::string& bytes) {
        if (!Enabled()) return false;
        const std::string key = Key(path);
        std::lock_guard<std::mutex> lock(g_Mutex);
        for (auto& j : g_Jobs) {
            const auto it = j->Files.find(key);
            if (it == j->Files.end()) continue;
            bytes = std::move(it->second);
            j->Files.erase(it);
            j->St.FilesTaken++;
            return true;
        }
        return false;
    }

    Stats LastStats(const std::string& sceneFile) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        const Job* job = Find(Key(sceneFile));
        return job ? job->St : Stats{};
    }

} // namespace Engine::AssetPrefetch
