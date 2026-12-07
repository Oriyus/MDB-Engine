#include "Renderer/DiskCache.h"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace Engine::DiskCache {

    uint64_t FileKey(const std::string& path, const std::string& name) {
        std::error_code ec;
        const fs::path p = fs::u8path(path);
        const auto size = fs::file_size(p, ec);
        if (ec) return 0;
        // its first and last 64 KB (not the write time: a web build unpacks its files anew every visit)
        uint64_t h = Mix(kSeed, name);
        h = Mix(h, (uint64_t)size);
        std::ifstream f(p, std::ios::binary);
        if (!f) return 0;
        std::vector<char> buf((size_t)std::min<uintmax_t>(size, 65536));
        f.read(buf.data(), (std::streamsize)buf.size());
        h = Mix(h, buf.data(), buf.size());
        if (size > buf.size()) {
            f.seekg((std::streamoff)(size - buf.size()));
            f.read(buf.data(), (std::streamsize)buf.size());
            h = Mix(h, buf.data(), buf.size());
        }
        return h ? h : 1;
    }

    std::string EntryPath(const std::string& folder, uint64_t key, const char* extension, uint64_t group) {
        char name[64];
        if (group) std::snprintf(name, sizeof name, "%016llx-%016llx.%s", (unsigned long long)group, (unsigned long long)key, extension);
        else std::snprintf(name, sizeof name, "%016llx.%s", (unsigned long long)key, extension);
        const std::u8string s = (fs::u8path(folder) / name).generic_u8string();
        return std::string(s.begin(), s.end());
    }

    bool Read(const std::string& file, std::vector<uint8_t>& out) {
        std::ifstream f(fs::u8path(file), std::ios::binary);
        if (!f) return false;
        f.seekg(0, std::ios::end);
        const std::streamoff n = f.tellg();
        if (n <= 0) return false;
        f.seekg(0);
        out.resize((size_t)n);
        f.read((char*)out.data(), n);
        return (bool)f;
    }

    bool Write(const std::string& file, const std::vector<uint8_t>& data, int keep) {
        std::error_code ec;
        const fs::path p = fs::u8path(file);
        fs::create_directories(p.parent_path(), ec);
        const fs::path tmp = p.string() + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return false;
            f.write((const char*)data.data(), (std::streamsize)data.size());
            if (!f) { f.close(); fs::remove(tmp, ec); return false; }
        }
        fs::rename(tmp, p, ec);
        if (ec) { fs::remove(tmp, ec); return false; }
        // the newest `keep` entries of this kind stay
        std::vector<std::pair<fs::file_time_type, fs::path>> entries;
        const std::string ext = p.extension().string();
        for (auto it = fs::directory_iterator(p.parent_path(), ec); !ec && it != fs::directory_iterator(); it.increment(ec))
            if (it->is_regular_file(ec) && it->path().extension() == ext) entries.push_back({ it->last_write_time(ec), it->path() });
        if ((int)entries.size() > keep) {
            std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            for (size_t i = (size_t)std::max(keep, 0); i < entries.size(); i++) fs::remove(entries[i].second, ec);
        }
        return true;
    }
}
