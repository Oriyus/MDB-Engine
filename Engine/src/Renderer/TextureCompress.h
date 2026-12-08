#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Engine {

    // BC7 texture compression and its disk cache (used by Texture2D).
    //
    // An image is compressed to BC7 (4:1 against RGBA8; colour, normal and packed data maps alike) the first time it
    // loads, with its whole mip chain (box filtered, in linear light for sRGB), and the result is written to the
    // project's cache folder (<project>/Library/TextureCache, made again when missing, git-ignored) under a hash of
    // the image's bytes and how it is used (sRGB or not). The next load reads the blocks from there: no PNG / JPG
    // decoding, no mip generation, a quarter of the GPU memory. Renaming or moving an image keeps its cache entry
    // (the name is the content); a changed image gets a new one.
    //
    // The web build only reads the cache (shipped in game.pak by the web builds), and only if the browser has
    // EXT_texture_compression_bptc (desktop Chrome / Edge / Firefox do; Safari, phones and software WebGL don't). It
    // never encodes (one thread), so an image without an entry, or a browser without BC7, stays RGBA8.
    // MDB_TEXTURE_COMPRESSION=0 turns it off (to compare; on the web ?MDB_TEXTURE_COMPRESSION=0); the cache is not
    // read then either.
    namespace TextureCompress {

        struct Level { uint32_t Width = 0, Height = 0; std::vector<uint8_t> Data; };   // BC7 blocks, rows of 4x4 pixels

        struct Image {
            uint32_t Width = 0, Height = 0;
            bool SRGB = true;
            bool BC5 = false;                        // two channels (a normal map's X and Y), else BC7
            std::vector<Level> Levels;               // level 0 first, down to 1 x 1
        };

        bool Enabled();                              // cache entries are used (desktop; the web if it has BC7)
        bool CanEncode();                            // new images are compressed and cached (desktop only)
        // BC5 entries can be used (desktop; the web if it has EXT_texture_compression_rgtc): normal maps
        bool HasBC5();
        // New images are compressed on a worker thread (desktop; MDB_TEXTURE_BACKGROUND=0 turns it off): the texture
        // is drawn as RGBA8 meanwhile and swaps to BC7 when the blocks are ready (Texture2D)
        bool Background();
        // Run fn on the worker thread, after every job queued before it (one at a time, in order)
        void RunInBackground(std::function<void()> fn);
        void WaitForBackground();                    // until every queued job is done (before copying the cache)
        size_t BackgroundJobs();                     // queued or running
        void SetCacheDir(const std::string& dir);    // trailing slash; "" = no cache (compress in memory only)
        const std::string& CacheDir();

        // 64-bit FNV-1a, continuing from `seed`
        uint64_t Hash(const void* data, size_t size, uint64_t seed = 1469598103934665603ull);

        // The mip chain of an RGBA8 image (rows bottom first, as GL wants them): each level a 2 x 2 box filter of the
        // one above, colour in linear light when sRGB, alpha as it is. Level 0 is a copy.
        std::vector<std::vector<uint8_t>> BuildMips(const uint8_t* rgba, uint32_t width, uint32_t height, bool srgb);
        // Encode one RGBA8 level to BC7 (several threads). perceptual: weigh errors as the eye does (colour maps);
        // off for data (normals, roughness), where every channel counts the same.
        // threads: at most that many (0 = one per hardware thread)
        std::vector<uint8_t> EncodeBC7(const uint8_t* rgba, uint32_t width, uint32_t height, bool perceptual, size_t threads = 0);
        // Every level (as BuildMips gives them, or any chain halving down to 1 x 1)
        // bc5: a normal map, R and G kept (BC5, the same size as BC7 but each channel on its own: smoother normals),
        // B and alpha dropped (shaders rebuild Z from X and Y)
        Image Encode(const std::vector<std::vector<uint8_t>>& levels, uint32_t width, uint32_t height, bool srgb, size_t threads = 0, bool bc5 = false);
        std::vector<uint8_t> EncodeBC5(const uint8_t* rgba, uint32_t width, uint32_t height, size_t threads = 0);

        // Cache entries by name ("<hash in hex>" or "<hash>-a<cutoff>"). Load is false when missing or unreadable.
        bool Load(const std::string& name, Image& out);
        void Save(const std::string& name, const Image& image);
        // The name of an entry for this hash made for alpha testing ("<hash>-a..."), or "" if none
        std::string FindAlphaEntry(const std::string& hashName);
        std::string HashName(uint64_t hash);
        // The cache key of an image file's (or embedded image's) bytes as Texture2D uses it (encoder version and sRGB in it)
        uint64_t ContentKey(const void* data, size_t size, bool srgb);
        void ContentKeys(const void* data, size_t size, uint64_t& srgbKey, uint64_t& linearKey, uint64_t* normalKey = nullptr);
        uint64_t NormalKey(const void* data, size_t size);   // the key of an image file used as a normal map (BC5)

        // The cache's size limit: when the folder holds more, the entries used least recently go (a load marks an entry
        // used by its file time). Default 4096 MB, MDB_TEXTURE_CACHE_MB, 0 = no limit. Checked when the folder is first
        // read and after each new entry.
        void SetCacheLimit(uint64_t bytes);
        struct CacheStats { size_t Entries = 0; uint64_t Bytes = 0, Limit = 0; size_t Pruned = 0; };   // Pruned: removed this run
        CacheStats GetCacheStats();   // both, one pass
        // Every cache entry made from this key ("<hash>" and "<hash>-a..."), file names without folder or extension
        std::vector<std::string> EntriesFor(const std::string& hashName);

        // Upload: a new GL texture with every level (GL_COMPRESSED_[SRGB_ALPHA_]BPTC_UNORM); 0 on failure
        uint32_t CreateTexture(const Image& image);
        size_t ByteSize(const Image& image);
    }

} // namespace Engine
