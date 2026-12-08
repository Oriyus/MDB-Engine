#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <memory>
#include <cstddef>
#include <vector>

namespace Engine {

    namespace TextureCompress { struct Image; }

    // A 2D texture with mipmaps, repeating, trilinear + anisotropic filtering.
    //
    // Compression (compress = true, the default for image files): stored as BC7 (Renderer/TextureCompress), a quarter
    // of RGBA8, and cached on disk by content, so later loads skip decoding the image. An image with transparency
    // stays RGBA8 until it is known how it is used: PreserveAlphaCoverage (alpha-tested) builds its mips for the
    // cutoff and then compresses, DropPixels (alpha is data) compresses with plain mips; one only ever blended stays
    // RGBA8. Generated images (the pixel constructor) are compressed only when asked. UI images and light cookies
    // pass compress = false (crisp UI; cookies are copied with a framebuffer blit, which can't read BC7).
    class Texture2D {
    public:
        // Decode a PNG/JPG/etc. held in memory (used for textures embedded in model files)
        static std::shared_ptr<Texture2D> FromMemory(const uint8_t* data, size_t size, bool srgb = true, bool compress = true, bool normalMap = false);

        // Load from an image file (png, jpg, tga, bmp)
        // normalMap: a tangent-space normal map (linear): compressed to BC5 (X and Y; shaders rebuild Z), its own cache key
        explicit Texture2D(const std::string& path, bool srgb = true, bool compress = true, bool normalMap = false);
        Texture2D(uint32_t width, uint32_t height, const uint8_t* rgbaPixels, bool srgb = true, bool compress = false, bool normalMap = false);
        ~Texture2D();

        Texture2D(const Texture2D&) = delete;
        Texture2D& operator=(const Texture2D&) = delete;

        void Bind(uint32_t slot = 0) const;

        uint32_t GetWidth()  const { return m_Width; }
        uint32_t GetHeight() const { return m_Height; }
        // The GL texture (0 if loading failed). It can change once, when a texture with transparency gets compressed
        // (PreserveAlphaCoverage / DropPixels): read it when binding, don't keep it.
        uint32_t GetID() const { if (m_Job) Poll(); return m_ID; }
        bool IsCompressed() const { return m_Compressed; }
        bool IsCompressing() const { return m_Job != nullptr; }   // RGBA8 for now: BC7 blocks being made on the worker
        bool IsSRGB() const { return m_SRGB; }
        bool IsNormalMap() const { return m_Normal; }   // made as a normal map (BC5 when compressed)
        bool IsBC5() const { if (m_Job) Poll(); return m_BC5; }   // compressed as BC5 (a normal map), else BC7 if IsCompressed
        uint64_t ContentHash() const { return m_Hash; }   // what it was made from (file or pixels; 0 = not known): cache keys
        const std::string& Label() const { return m_Label; }   // the file name, "embedded" or "generated"
        // An RGBA8 copy of level `level` (decoded by the driver if compressed), rows bottom first
        std::vector<uint8_t> ReadPixels(uint32_t level, uint32_t& width, uint32_t& height) const;

        // Alpha-tested (Cutout) use: rebuild the smaller mip levels so the share of pixels at or above `cutoff`
        // stays what it is at full size. Plain mipmaps average thin leaves into faint alpha that falls below the
        // cutoff, so alpha-cut foliage thins out and vanishes with distance. Done once, on first use (the
        // first cutoff wins: a texture is rarely cut at two different cutoffs); cheap to call every frame.
        // Only textures with transparency keep the full-size pixels this needs, until it has run.
        void PreserveAlphaCoverage(float cutoff) const;
        // Never used alpha-tested (alpha holds data, e.g. a height): free the CPU copy kept for the above
        // (compressing first, if asked for)
        void DropPixels() const;

        // GPU memory of every live texture (bytes, with mips), and how much of it is compressed
        static size_t GpuBytes() { return s_Bytes.load(); }
        static size_t CompressedBytes() { return s_CompressedBytes.load(); }
        static double LoadSeconds() { return s_LoadSeconds; }   // time spent making textures (decode, encode, cache, upload)
        // Once a frame (Application, after the swap): GL textures replaced a while ago are deleted. Not at once: an ImGui
        // image call may have recorded the old id earlier in the frame.
        static void EndFrame();

    private:
        Texture2D() = default;
        void Create(const uint8_t* pixels, bool srgb, bool compress, uint64_t hash);
        bool CreateFromCache(uint64_t hash) const;
        void UseCompressed(const TextureCompress::Image& image) const;   // replaces the GL texture
        void CompressAndSave(const std::vector<std::vector<uint8_t>>& levels, const std::string& name) const;
        // Compress these levels (buildMips: only level 0 given, make the rest) now, or on the worker if TextureCompress::Background()
        void Compress(std::vector<std::vector<uint8_t>> levels, bool buildMips, const std::string& name) const;
        void Poll() const;                                // a finished background job: swap to its texture
        struct Job;
        mutable std::shared_ptr<Job> m_Job;
        void SetBytes(size_t bytes, bool compressed) const;
        static void ApplyParams(uint32_t id);
        static uint64_t KeyFor(const void* data, size_t size, bool srgb);

        mutable uint32_t m_ID = 0;
        uint32_t m_Width = 0, m_Height = 0;
        mutable uint32_t m_Levels = 1;
        bool m_SRGB = true;
        bool m_Normal = false;
        mutable bool m_BC5 = false;
        mutable bool m_Compressed = false;
        mutable bool m_PendingCompress = false;        // RGBA8 for now: compress once the alpha use is known
        uint64_t m_Hash = 0;                           // content key for the cache
        std::string m_Label = "generated";            // for the log: the file name, "embedded" or "generated"
        mutable size_t m_Bytes = 0;
        mutable std::vector<uint8_t> m_Pixels;          // level 0 RGBA, kept while coverage may still be fixed
        mutable bool m_CoverageDone = false;

        static inline std::atomic<size_t> s_Bytes{ 0 }, s_CompressedBytes{ 0 };
        static inline double s_LoadSeconds = 0.0;
        struct LoadTimer;
    };

} // namespace Engine
