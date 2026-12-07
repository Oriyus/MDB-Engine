#pragma once
// Small helpers for the caches in a project's Library folder (generated levels of detail: Library/MeshCache,
// impostor atlases: Library/ImpostorCache). An entry is one file named by a 64-bit key in hex, written to a temp file
// and renamed (a crash never leaves half a file), read whole, and the folder keeps its newest entries (by write time).
// Keys mix what an entry was made from (a model file's name, size and first / last 64 KB; material values; a version number), so a
// changed source simply misses and makes a new entry. Off (no folder set) = nothing is read or written.

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace Engine::DiskCache {

    // FNV-1a style mixing of a key with more data
    inline uint64_t Mix(uint64_t h, const void* data, size_t size) {
        const uint8_t* p = (const uint8_t*)data;
        for (size_t i = 0; i < size; i++) { h ^= p[i]; h *= 0x100000001B3ull; }
        return h;
    }
    inline uint64_t Mix(uint64_t h, uint64_t v) { return Mix(h, &v, sizeof v); }
    inline uint64_t Mix(uint64_t h, float v) { uint32_t u; std::memcpy(&u, &v, 4); return Mix(h, &u, 4); }
    inline uint64_t Mix(uint64_t h, const std::string& s) { return Mix(Mix(h, s.data(), s.size()), (uint64_t)s.size()); }
    constexpr uint64_t kSeed = 0xCBF29CE484222325ull;

    // A source file's key: its name (as the project knows it: Assets-relative, so a built game's copy matches), size and
    // its first and last 64 KB; 0 if the file can't be read
    uint64_t FileKey(const std::string& path, const std::string& name);

    // "<folder>/<16 hex>.<ext>", or with a group (the source file's key) "<folder>/<group>-<key>.<ext>", so the entries made
    // from one file can be found (Build Game ships those of the models it ships)
    std::string EntryPath(const std::string& folder, uint64_t key, const char* extension, uint64_t group = 0);
    bool Read(const std::string& file, std::vector<uint8_t>& out);
    // Writes atomically (temp + rename), then keeps the folder's newest `keep` files of that extension
    bool Write(const std::string& file, const std::vector<uint8_t>& data, int keep);

    // Appending and reading plain values (the files are only read by the build that wrote them: a size check in the
    // header guards against layout changes)
    template <class T> void Put(std::vector<uint8_t>& out, const T& v) {
        const uint8_t* p = (const uint8_t*)&v;
        out.insert(out.end(), p, p + sizeof(T));
    }
    inline void PutBytes(std::vector<uint8_t>& out, const void* data, size_t size) {
        const uint8_t* p = (const uint8_t*)data;
        out.insert(out.end(), p, p + size);
    }
    struct Reader {
        const std::vector<uint8_t>& Data;
        size_t At = 0;
        bool Ok = true;
        template <class T> T Get() {
            T v{};
            if (At + sizeof(T) > Data.size()) { Ok = false; return v; }
            std::memcpy(&v, Data.data() + At, sizeof(T));
            At += sizeof(T);
            return v;
        }
        bool GetBytes(void* out, size_t size) {
            if (At + size > Data.size()) { Ok = false; return false; }
            std::memcpy(out, Data.data() + At, size);
            At += size;
            return true;
        }
    };
}
