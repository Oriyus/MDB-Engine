#include "Core/Mounts.h"
#include "Core/Log.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace fs = std::filesystem;

namespace Engine::Mounts {

    namespace {
        std::mutex g_Lock;
        std::vector<Mount> g_Mounts;                                  // highest priority first
        std::unordered_map<std::string, int> g_Cache;                 // path -> index into g_Mounts (-1 = the project)
        std::atomic<bool> g_Any{ false };
        std::atomic<uint64_t> g_Revision{ 1 };

        std::string Slashed(const fs::path& p) {
            const auto u = p.generic_u8string();
            std::string s(u.begin(), u.end());
            if (!s.empty() && s.back() != '/') s += '/';
            return s;
        }
        void SortLocked() {
            std::stable_sort(g_Mounts.begin(), g_Mounts.end(), [](const Mount& a, const Mount& b) {
                if (a.Priority != b.Priority) return a.Priority > b.Priority;
                return a.Name > b.Name;
            });
            g_Cache.clear();
            g_Any = !g_Mounts.empty();
            g_Revision++;
        }
        bool Plain(const std::string& path) {          // a relative asset path (no drive, no leading slash, no ..)
            if (path.empty() || path[0] == '/' || path[0] == '\\' || path.find(':') != std::string::npos) return false;
            return path.find("..") == std::string::npos;
        }
        int FindLocked(const std::string& path) {
            if (auto it = g_Cache.find(path); it != g_Cache.end()) return it->second;
            int at = -1;
            for (size_t i = 0; i < g_Mounts.size(); i++) {
                std::error_code ec;
                if (fs::is_regular_file(fs::u8path(g_Mounts[i].Folder + path), ec)) { at = (int)i; break; }
            }
            g_Cache[path] = at;
            return at;
        }
    }

    bool ReadInfo(const std::string& folder, Mount& out, std::string* error) {
        const fs::path dir = fs::u8path(folder);
        std::ifstream in(dir / "mod.json", std::ios::binary);
        if (!in) return false;
        out = Mount{};
        out.Folder = Slashed(fs::absolute(dir));
        const auto u = dir.filename().u8string();
        out.Name = std::string(u.begin(), u.end());
        try {
            nlohmann::json j = nlohmann::json::parse(in);
            if (!j.is_object()) throw std::runtime_error("not a JSON object");
            out.Name = j.value("name", out.Name);
            out.Title = j.value("title", out.Name);
            out.Version = j.value("version", std::string());
            out.Priority = j.value("priority", 0);
            out.Enabled = j.value("enabled", true);
            out.DlcApp = j.value("dlc", 0u);
        }
        catch (const std::exception& e) {
            if (error) *error = e.what();
            return false;
        }
        if (out.Title.empty()) out.Title = out.Name;
        return true;
    }

    int MountFolders(const std::string& dir, const std::string& kind, bool (*owned)(uint32_t)) {
        std::error_code ec;
        if (!fs::is_directory(fs::u8path(dir), ec)) return 0;
        std::vector<fs::path> folders;
        for (const auto& entry : fs::directory_iterator(fs::u8path(dir), ec))
            if (entry.is_directory(ec)) folders.push_back(entry.path());
        std::sort(folders.begin(), folders.end());
        int n = 0;
        for (const fs::path& f : folders) {
            Mount m;
            std::string err;
            const auto u = f.generic_u8string();
            if (!ReadInfo(std::string(u.begin(), u.end()), m, &err)) {
                if (!err.empty()) ENGINE_WARN("{} {}: mod.json can't be read: {}", kind, std::string(u.begin(), u.end()), err);
                continue;
            }
            m.Kind = kind;
            if (!m.Enabled) { ENGINE_INFO("{} '{}' is turned off (mod.json enabled false)", kind, m.Name); continue; }
            if (m.DlcApp && owned && !owned(m.DlcApp)) { ENGINE_INFO("{} '{}' not owned (DLC {}): not mounted", kind, m.Name, m.DlcApp); continue; }
            if (Add(m)) { n++; ENGINE_INFO("Mounted {} '{}' {} from {}", kind, m.Title, m.Version, m.Folder); }
        }
        return n;
    }

    int MountList(const std::string& list, const std::string& root) {
        int n = 0;
        size_t at = 0;
        while (at <= list.size()) {
            size_t end = list.find(';', at);
            if (end == std::string::npos) end = list.size();
            std::string item = list.substr(at, end - at);
            at = end + 1;
            if (item.empty()) continue;
            fs::path p = fs::u8path(item);
            if (p.is_relative()) p = fs::u8path(root) / p;
            std::error_code ec;
            if (!fs::is_directory(p, ec)) { ENGINE_WARN("Mount: {} is not a folder", item); continue; }
            Mount m;
            const auto u = p.generic_u8string();
            std::string err;
            if (!ReadInfo(std::string(u.begin(), u.end()), m, &err)) {
                if (!err.empty()) { ENGINE_WARN("Mount {}: mod.json can't be read: {}", item, err); continue; }
                m.Folder = Slashed(fs::absolute(p));
                const auto nm = fs::absolute(p).filename().u8string();
                m.Name = m.Title = std::string(nm.begin(), nm.end());
            }
            if (Add(m)) { n++; ENGINE_INFO("Mounted {} '{}' from {}", m.Kind, m.Title, m.Folder); }
        }
        return n;
    }

    bool Add(const Mount& m) {
        std::lock_guard lock(g_Lock);
        for (const Mount& x : g_Mounts) if (x.Name == m.Name) return false;
        Mount copy = m;
        if (!copy.Folder.empty() && copy.Folder.back() != '/') copy.Folder += '/';
        g_Mounts.push_back(copy);
        SortLocked();
        return true;
    }
    bool Remove(const std::string& name) {
        std::lock_guard lock(g_Lock);
        const auto it = std::find_if(g_Mounts.begin(), g_Mounts.end(), [&](const Mount& m) { return m.Name == name; });
        if (it == g_Mounts.end()) return false;
        g_Mounts.erase(it);
        SortLocked();
        return true;
    }
    void Clear() {
        std::lock_guard lock(g_Lock);
        g_Mounts.clear();
        SortLocked();
    }
    std::vector<Mount> List() { std::lock_guard lock(g_Lock); return g_Mounts; }
    bool Any() { return g_Any; }
    uint64_t Revision() { return g_Revision; }

    std::string File(const std::string& assetDir, const std::string& path) {
        if (!g_Any || !Plain(path)) return assetDir + path;
        std::lock_guard lock(g_Lock);
        const int at = FindLocked(path);
        return at < 0 ? assetDir + path : g_Mounts[(size_t)at].Folder + path;
    }
    std::string Source(const std::string& path) {
        if (!g_Any || !Plain(path)) return {};
        std::lock_guard lock(g_Lock);
        const int at = FindLocked(path);
        return at < 0 ? std::string() : g_Mounts[(size_t)at].Name;
    }
    std::vector<std::string> Copies(const std::string& path) {
        std::vector<std::string> out;
        if (!g_Any || !Plain(path)) return out;
        std::lock_guard lock(g_Lock);
        for (auto it = g_Mounts.rbegin(); it != g_Mounts.rend(); ++it) {
            std::error_code ec;
            if (fs::is_regular_file(fs::u8path(it->Folder + path), ec)) out.push_back(it->Folder + path);
        }
        return out;
    }

} // namespace Engine::Mounts
