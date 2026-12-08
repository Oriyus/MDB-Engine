#include "Renderer/Texture.h"
#include "Renderer/TextureCompress.h"
#include "Core/Log.h"
#include "Runtime/AssetPrefetch.h"

#include <glad/glad.h>
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

namespace Engine {

    namespace {
        size_t RGBA8Bytes(uint32_t w, uint32_t h, uint32_t levels) {
            size_t s = 0;
            for (uint32_t i = 0; i < levels; i++) { s += size_t(w) * h * 4; w = std::max(w / 2, 1u); h = std::max(h / 2, 1u); }
            return s;
        }
    }

    // Adds the time of the outermost texture call it guards to s_LoadSeconds (nested calls count once)
    struct Texture2D::LoadTimer {
        static inline thread_local int Depth = 0;
        std::chrono::steady_clock::time_point Start = std::chrono::steady_clock::now();
        LoadTimer() { Depth++; }
        ~LoadTimer() { if (--Depth == 0) s_LoadSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count(); }
    };

    // A compression running on the worker: the result waits here until the texture next asks (Poll)
    struct Texture2D::Job {
        std::atomic<bool> Done{ false };
        TextureCompress::Image Result;
        std::string Name;
        double Ms = 0.0;
    };

    namespace {
        std::vector<std::pair<uint32_t, int>> g_Retired;   // GL textures replaced by compressed ones, frames left
    }

    void Texture2D::EndFrame() {
        for (size_t i = 0; i < g_Retired.size();) {
            if (--g_Retired[i].second > 0) { i++; continue; }
            glDeleteTextures(1, &g_Retired[i].first);
            g_Retired[i] = g_Retired.back();
            g_Retired.pop_back();
        }
    }

    uint64_t Texture2D::KeyFor(const void* data, size_t size, bool srgb) { return TextureCompress::ContentKey(data, size, srgb); }

    Texture2D::Texture2D(const std::string& path, bool srgb, bool compress, bool normalMap) {
        LoadTimer timer;
        std::vector<uint8_t> bytes;
        if (std::string pre; AssetPrefetch::TakeFile(path, pre)) bytes.assign(pre.begin(), pre.end());   // read ahead by a level load
        else {
            std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
            if (f) bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        }
        if (bytes.empty()) { ENGINE_ERROR("Failed to load texture: {}", path); return; }
        m_Normal = normalMap;
        if (normalMap) srgb = false;
        m_Label = std::filesystem::u8path(path).filename().string();
        m_SRGB = srgb;
        if (compress && TextureCompress::Enabled()) {
            m_Hash = normalMap ? TextureCompress::NormalKey(bytes.data(), bytes.size()) : KeyFor(bytes.data(), bytes.size(), srgb);
            if (CreateFromCache(m_Hash)) return;             // no decoding at all
        }
        stbi_set_flip_vertically_on_load(true);   // OpenGL's origin is bottom-left
        int w, h, channels;
        uint8_t* data = stbi_load_from_memory(bytes.data(), (int)bytes.size(), &w, &h, &channels, 4);  // force RGBA
        if (!data) {
            ENGINE_ERROR("Failed to load texture: {}", path);
            return;
        }
        m_Width = (uint32_t)w;
        m_Height = (uint32_t)h;
        Create(data, srgb, compress, m_Hash);
        stbi_image_free(data);
    }

    Texture2D::Texture2D(uint32_t width, uint32_t height, const uint8_t* rgbaPixels, bool srgb, bool compress, bool normalMap)
        : m_Width(width), m_Height(height) {
        LoadTimer timer;
        m_Normal = normalMap;
        if (normalMap) srgb = false;
        m_SRGB = srgb;
        uint64_t hash = 0;
        if (compress && TextureCompress::Enabled()) {
            const uint32_t dims[2] = { width, height };
            hash = TextureCompress::Hash(dims, sizeof(dims), KeyFor(rgbaPixels, size_t(width) * height * 4, srgb) ^ (normalMap ? 0x9E3779B97F4A7C15ull : 0));
            m_Hash = hash;
            if (CreateFromCache(hash)) return;
        }
        Create(rgbaPixels, srgb, compress, hash);
    }

    bool Texture2D::CreateFromCache(uint64_t hash) const {
        const std::string name = TextureCompress::HashName(hash);
        TextureCompress::Image img;
        bool ok = TextureCompress::Load(name, img);
        if (!ok) { const std::string alpha = TextureCompress::FindAlphaEntry(name); ok = !alpha.empty() && TextureCompress::Load(alpha, img); }
        if (!ok) return false;
        auto* self = const_cast<Texture2D*>(this);
        self->m_Width = img.Width;
        self->m_Height = img.Height;
        UseCompressed(img);
        m_CoverageDone = true;                               // an alpha-tested entry already has its coverage mips
        return m_ID != 0;
    }

    void Texture2D::SetBytes(size_t bytes, bool compressed) const {
        s_Bytes -= m_Bytes;
        if (m_Compressed) s_CompressedBytes -= m_Bytes;
        m_Bytes = bytes;
        m_Compressed = compressed;
        s_Bytes += bytes;
        if (compressed) s_CompressedBytes += bytes;
    }

    void Texture2D::UseCompressed(const TextureCompress::Image& img) const {
        const uint32_t id = TextureCompress::CreateTexture(img);
        if (!id) return;
        if (m_ID) g_Retired.emplace_back(m_ID, 3);         // deleted a few frames on (EndFrame)
        m_ID = id;
        m_Levels = (uint32_t)img.Levels.size();
        m_PendingCompress = false;
        m_BC5 = img.BC5;
        ApplyParams(m_ID);
        SetBytes(TextureCompress::ByteSize(img), true);
    }

    void Texture2D::CompressAndSave(const std::vector<std::vector<uint8_t>>& levels, const std::string& name) const {
        const auto start = std::chrono::steady_clock::now();
        const bool bc5 = m_Normal && TextureCompress::HasBC5();
        const TextureCompress::Image img = TextureCompress::Encode(levels, m_Width, m_Height, m_SRGB, 0, bc5);
        ENGINE_INFO("Compressed {} ({}x{}) to {} in {:.0f} ms{}", m_Label, m_Width, m_Height, bc5 ? "BC5" : "BC7",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(),
            m_Hash && !TextureCompress::CacheDir().empty() ? " (cached)" : "");
        UseCompressed(img);
        if (m_Hash) TextureCompress::Save(name, img);
    }

    void Texture2D::Compress(std::vector<std::vector<uint8_t>> levels, bool buildMips, const std::string& name) const {
        m_PendingCompress = false;
        if (levels.empty() || levels[0].empty()) return;
        if (!TextureCompress::Background()) {
            if (buildMips) levels = TextureCompress::BuildMips(levels[0].data(), m_Width, m_Height, m_SRGB);
            CompressAndSave(levels, name);
            return;
        }
        // On the worker: the RGBA8 texture is drawn meanwhile. It leaves a couple of cores to the main thread and the driver.
        static const size_t threads = std::max<size_t>(1, std::thread::hardware_concurrency() > 2 ? std::thread::hardware_concurrency() - 2 : 1);
        auto job = std::make_shared<Job>();
        job->Name = name;
        m_Job = job;
        const uint32_t w = m_Width, h = m_Height;
        const bool bc5 = m_Normal && TextureCompress::HasBC5();
        const bool srgb = m_SRGB, save = m_Hash != 0;
        TextureCompress::RunInBackground([job, levels = std::move(levels), buildMips, w, h, srgb, save, bc5]() mutable {
            const auto start = std::chrono::steady_clock::now();
            if (buildMips) levels = TextureCompress::BuildMips(levels[0].data(), w, h, srgb);
            job->Result = TextureCompress::Encode(levels, w, h, srgb, threads, bc5);
            job->Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            if (save) TextureCompress::Save(job->Name, job->Result);
            job->Done.store(true, std::memory_order_release);
        });
    }

    void Texture2D::Poll() const {
        if (!m_Job || !m_Job->Done.load(std::memory_order_acquire)) return;
        const std::shared_ptr<Job> job = std::move(m_Job);
        m_Job.reset();
        LoadTimer timer;
        ENGINE_INFO("Compressed {} ({}x{}) to {} in {:.0f} ms (worker thread){}", m_Label, m_Width, m_Height, job->Result.BC5 ? "BC5" : "BC7", job->Ms,
            m_Hash && !TextureCompress::CacheDir().empty() ? " (cached)" : "");
        UseCompressed(job->Result);
    }

    void Texture2D::Create(const uint8_t* pixels, bool srgb, bool compress, uint64_t hash) {
        m_SRGB = srgb;
        m_Hash = hash;
        const size_t count = size_t(m_Width) * m_Height;
        bool alpha = false;
        for (size_t i = 0; i < count && !alpha; i++) alpha = pixels[i * 4 + 3] < 255;

        bool queue = false;
        if (compress && TextureCompress::CanEncode()) {
            if (!alpha && !TextureCompress::Background()) {   // opaque: compress now, mips and all
                CompressAndSave(TextureCompress::BuildMips(pixels, m_Width, m_Height, srgb), TextureCompress::HashName(hash));
                if (m_ID) return;
            }
            else if (!alpha) queue = true;                   // on the worker, once the RGBA8 texture is up
            else m_PendingCompress = true;                    // after PreserveAlphaCoverage / DropPixels
        }

        uint32_t levels = 1 + (uint32_t)std::floor(std::log2((double)std::max(m_Width, m_Height)));
        m_Levels = levels;

        // Keep the pixels of an image with transparency: alpha-tested use rebuilds its mipmaps (PreserveAlphaCoverage)
        if (alpha) m_Pixels.assign(pixels, pixels + count * 4);

        glCreateTextures(GL_TEXTURE_2D, 1, &m_ID);
        glTextureStorage2D(m_ID, (GLsizei)levels, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8,
            (GLsizei)m_Width, (GLsizei)m_Height);
        glTextureSubImage2D(m_ID, 0, 0, 0, (GLsizei)m_Width, (GLsizei)m_Height,
            GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        glGenerateTextureMipmap(m_ID);
        ApplyParams(m_ID);
        SetBytes(RGBA8Bytes(m_Width, m_Height, levels), false);
        if (queue) {
            std::vector<std::vector<uint8_t>> base(1);
            base[0].assign(pixels, pixels + count * 4);
            Compress(std::move(base), true, TextureCompress::HashName(hash));
        }
    }

    void Texture2D::ApplyParams(uint32_t id) {
        glTextureParameteri(id, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTextureParameteri(id, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        // Anisotropic filtering (GL 4.6 / EXT_texture_filter_anisotropic, on every desktop GPU; our glad is 4.5, hence
        // the raw enums). Surfaces seen at a slant (ground, roofs, hanging leaf cards) otherwise take the mip level of
        // their most squashed direction: blurred, and alpha-cut leaves thin out with distance.
        static const float maxAniso = [] {
            float m = 0.0f;
            glGetFloatv(0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY */, &m);
            while (glGetError() != GL_NO_ERROR) {}          // not supported: leave it off
            return m;
        }();
        if (maxAniso > 1.0f) glTextureParameterf(id, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, std::min(maxAniso, 16.0f));
        glTextureParameteri(id, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTextureParameteri(id, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }

    void Texture2D::DropPixels() const {
        LoadTimer timer;
        if (m_PendingCompress && !m_Pixels.empty()) {      // alpha is data: plain mips, then compressed
            std::vector<std::vector<uint8_t>> base(1);
            base[0] = std::move(m_Pixels);
            Compress(std::move(base), true, TextureCompress::HashName(m_Hash));
        }
        m_PendingCompress = false;
        m_Pixels.clear();
        m_Pixels.shrink_to_fit();
        m_CoverageDone = true;
    }

    std::vector<uint8_t> Texture2D::ReadPixels(uint32_t level, uint32_t& w, uint32_t& h) const {
        w = std::max(m_Width >> level, 1u);
        h = std::max(m_Height >> level, 1u);
        std::vector<uint8_t> px(size_t(w) * h * 4);
        if (!m_ID) return px;
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTextureImage(m_ID, (GLint)level, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)px.size(), px.data());
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        return px;
    }

    // Coverage-preserving mipmaps (I. Castaño, "Computing Alpha Mipmaps"). Each level is a 2x2 box filter of the
    // one above (colour averaged in linear light for sRGB textures, like glGenerateMipmap). Alpha is filtered
    // from the unscaled chain, then each level gets its own scale: the alpha t that exactly the full-size share
    // of pixels reach becomes the cutoff (scale = cutoff / t, never below 1). Measured on the willow leaves (cutoff 0.5):
    // plain mips kept 60% of the leaf pixels at mip 4, 27% at 5 and 8% at 6; on screen the distant willows went
    // from 1,560 leaf pixels to 7,920 in the same view (9,100 with anisotropic filtering too).
    // A texture waiting to be compressed keeps every level made here and is compressed at the end (cached with the
    // cutoff in its name, "<hash>-a<cutoff x 1000>").
    void Texture2D::PreserveAlphaCoverage(float cutoff) const {
        if (m_CoverageDone || !m_ID) return;
        m_CoverageDone = true;
        LoadTimer timer;
        const bool compress = m_PendingCompress;
        std::vector<uint8_t> base = std::move(m_Pixels);
        m_Pixels.clear();
        m_Pixels.shrink_to_fit();
        auto plain = [&] {                                  // no coverage fix to make: compress with plain mips
            if (compress && !base.empty()) {
                std::vector<std::vector<uint8_t>> one(1);
                one[0] = std::move(base);
                Compress(std::move(one), true, TextureCompress::HashName(m_Hash));
            }
            m_PendingCompress = false;
        };
        if (base.empty() || m_Levels < 2 || cutoff <= 0.0f || cutoff >= 1.0f) { plain(); return; }

        static float toLinear[256];
        static uint8_t toSRGB[4096];
        static bool tables = false;
        if (!tables) {
            for (int i = 0; i < 256; i++) {
                const float c = i / 255.0f;
                toLinear[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
            }
            for (int i = 0; i < 4096; i++) {
                const float l = i / 4095.0f;
                const float c = l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f;
                toSRGB[i] = (uint8_t)std::clamp(std::lround(c * 255.0f), 0L, 255L);
            }
            tables = true;
        }

        // The loops below work through raw pointers: in Debug, std::vector's checked operator[] made this about
        // 100 ms per 1024^2 texture, run while the first frame is built (the village has two)
        uint32_t w = m_Width, h = m_Height;
        const size_t count = size_t(w) * h;
        const size_t count1 = size_t(std::max(w / 2, 1u)) * std::max(h / 2, 1u);   // level 1, the largest made
        std::vector<float> rgbBuf(count * 3), alphaBuf(count), rgbBuf2(count1 * 3), alphaBuf2(count1);
        float* rgb = rgbBuf.data();
        float* alpha = alphaBuf.data();
        size_t covered = 0;
        {
            const uint8_t* px = base.data();
            for (size_t i = 0; i < count; i++, px += 4) {
                float* o = rgb + i * 3;
                if (m_SRGB) { o[0] = toLinear[px[0]]; o[1] = toLinear[px[1]]; o[2] = toLinear[px[2]]; }
                else { o[0] = px[0] / 255.0f; o[1] = px[1] / 255.0f; o[2] = px[2] / 255.0f; }
                alpha[i] = px[3] / 255.0f;
                if (alpha[i] >= cutoff) covered++;
            }
        }
        const double target = double(covered) / double(count);
        if (covered == 0) { plain(); return; }              // nothing passes the cutoff at full size: plain mips are fine

        std::vector<std::vector<uint8_t>> levels;          // when compressing: every level, the full size first
        if (compress) levels.push_back(std::move(base));
        // Non-negative values only: the same as std::lround clamped to a byte
        auto toByte = [](float v) -> uint8_t { const int i = (int)(v + 0.5f); return (uint8_t)(i < 0 ? 0 : i > 255 ? 255 : i); };
        std::vector<uint8_t> outBuf(count1 * 4);
        uint32_t histogram[1024];
        for (uint32_t level = 1; level < m_Levels; level++) {
            const uint32_t w2 = std::max(w / 2, 1u), h2 = std::max(h / 2, 1u);
            float* rgb2 = rgbBuf2.data();
            float* alpha2 = alphaBuf2.data();
            for (uint32_t y = 0; y < h2; y++) {
                const uint32_t y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
                for (uint32_t x = 0; x < w2; x++) {
                    const uint32_t x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
                    const size_t s0 = size_t(y0) * w + x0, s1 = size_t(y0) * w + x1, s2 = size_t(y1) * w + x0, s3 = size_t(y1) * w + x1;
                    const size_t d = size_t(y) * w2 + x;
                    const float* a = rgb + s0 * 3; const float* b = rgb + s1 * 3; const float* c = rgb + s2 * 3; const float* e = rgb + s3 * 3;
                    float* o = rgb2 + d * 3;
                    o[0] = 0.25f * (a[0] + b[0] + c[0] + e[0]);
                    o[1] = 0.25f * (a[1] + b[1] + c[1] + e[1]);
                    o[2] = 0.25f * (a[2] + b[2] + c[2] + e[2]);
                    alpha2[d] = 0.25f * (alpha[s0] + alpha[s1] + alpha[s2] + alpha[s3]);
                }
            }
            // Ping-pong: the level just made becomes the source (every later level is smaller than both buffers)
            rgbBuf.swap(rgbBuf2);
            alphaBuf.swap(alphaBuf2);
            rgb = rgbBuf.data();
            alpha = alphaBuf.data();
            w = w2;
            h = h2;
            const size_t n = size_t(w) * h;

            // The alpha that the full-size share of pixels reach (from the top of a histogram)
            std::fill(histogram, histogram + 1024, 0u);
            for (size_t i = 0; i < n; i++) histogram[std::min((size_t)(alpha[i] * 1023.0f + 0.5f), size_t(1023))]++;
            const double want = target * double(n);
            double sum = 0.0;
            int bin = 1023;
            for (; bin > 0; bin--) { sum += histogram[bin]; if (sum >= want) break; }
            const float threshold = std::max(bin, 1) / 1023.0f;
            // Only ever up: broad shapes gain coverage as they shrink (the village leaves do), and thinning those
            // would trade one look for another; the problem being fixed is leaves vanishing
            const float scale = std::clamp(cutoff / threshold, 1.0f, 16.0f);

            uint8_t* out = outBuf.data();
            for (size_t i = 0; i < n; i++) {
                const float* v = rgb + i * 3;
                uint8_t* o = out + i * 4;
                for (int c = 0; c < 3; c++) {
                    if (m_SRGB) { const int k = (int)(v[c] * 4095.0f + 0.5f); o[c] = toSRGB[k < 0 ? 0 : k > 4095 ? 4095 : k]; }
                    else o[c] = toByte(v[c] * 255.0f);
                }
                o[3] = toByte(alpha[i] * scale * 255.0f);
            }
            if (compress) levels.emplace_back(out, out + n * 4);   // (and drawn as RGBA8 until compressed)
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTextureSubImage2D(m_ID, (GLint)level, 0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, out);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        }
        if (compress) {
            const std::string name = TextureCompress::HashName(m_Hash) + "-a" + std::to_string((int)std::lround(cutoff * 1000.0f));
            Compress(std::move(levels), false, name);
        }
        m_PendingCompress = false;
    }

    Texture2D::~Texture2D() {
        if (m_ID) glDeleteTextures(1, &m_ID);
        s_Bytes -= m_Bytes;
        if (m_Compressed) s_CompressedBytes -= m_Bytes;
    }

    void Texture2D::Bind(uint32_t slot) const {
        glBindTextureUnit(slot, GetID());
    }

    std::shared_ptr<Texture2D> Texture2D::FromMemory(const uint8_t* data, size_t size, bool srgb, bool compress, bool normalMap) {
        LoadTimer timer;
        auto tex = std::shared_ptr<Texture2D>(new Texture2D());   // private ctor, so no make_shared
        tex->m_Label = "embedded";
        tex->m_Normal = normalMap;
        if (normalMap) srgb = false;
        tex->m_SRGB = srgb;
        if (compress && TextureCompress::Enabled()) {
            tex->m_Hash = normalMap ? TextureCompress::NormalKey(data, size) : KeyFor(data, size, srgb);
            if (tex->CreateFromCache(tex->m_Hash)) return tex;
        }
        stbi_set_flip_vertically_on_load(true);
        int w, h, channels;
        uint8_t* px = stbi_load_from_memory(data, (int)size, &w, &h, &channels, 4);
        if (!px) {
            ENGINE_ERROR("Failed to decode embedded texture");
            return nullptr;
        }
        tex->m_Width = (uint32_t)w;
        tex->m_Height = (uint32_t)h;
        tex->Create(px, srgb, compress, tex->m_Hash);
        stbi_image_free(px);
        return tex;
    }

} // namespace Engine
