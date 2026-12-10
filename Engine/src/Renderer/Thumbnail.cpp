#include "Renderer/Thumbnail.h"
#include "RHI/Gfx.h"
#include <glad/glad.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stb_image_write.h>   // (implemented in MapBake.cpp)

namespace Engine {

    bool ReadTextureScaled(uint32_t texture, uint32_t width, uint32_t height, int maxWidth,
                           std::vector<uint8_t>& rgba, int& outWidth, int& outHeight) {
        if (!texture || width == 0 || height == 0 || maxWidth <= 0) return false;
        std::vector<uint8_t> full(size_t(width) * height * 4);
        if (Gfx::IsVulkan()) {   // (an HDR picture comes back clamped to 0..1, as glReadPixels gives it)
            if (!Gfx::ReadTexture(texture, 0, 0, 0, 0, width, height, Gfx::Format::RGBA8, full.data(), full.size())) return false;
        }
        else {
            GLint before = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &before);
            GLuint fb = 0;
            glCreateFramebuffers(1, &fb);
            glNamedFramebufferTexture(fb, GL_COLOR_ATTACHMENT0, texture, 0);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glReadPixels(0, 0, (GLsizei)width, (GLsizei)height, GL_RGBA, GL_UNSIGNED_BYTE, full.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)before);
            glDeleteFramebuffers(1, &fb);
        }

        // box filter: each output pixel averages the source pixels it covers
        const int ow = std::min<int>(maxWidth, (int)width);
        const int oh = std::max(1, (int)std::lround(double(height) * ow / width));
        rgba.assign(size_t(ow) * oh * 4, 0);
        for (int y = 0; y < oh; y++) {
            const uint32_t y0 = uint32_t(uint64_t(y) * height / oh), y1 = std::max(y0 + 1, uint32_t(uint64_t(y + 1) * height / oh));
            for (int x = 0; x < ow; x++) {
                const uint32_t x0 = uint32_t(uint64_t(x) * width / ow), x1 = std::max(x0 + 1, uint32_t(uint64_t(x + 1) * width / ow));
                uint32_t sum[4] = {}, n = 0;
                for (uint32_t sy = y0; sy < y1; sy++)
                    for (uint32_t sx = x0; sx < x1; sx++, n++) {
                        const uint8_t* p = &full[(size_t(sy) * width + sx) * 4];
                        for (int c = 0; c < 4; c++) sum[c] += p[c];
                    }
                uint8_t* o = &rgba[(size_t(y) * ow + x) * 4];
                for (int c = 0; c < 4; c++) o[c] = uint8_t((sum[c] + n / 2) / n);
            }
        }
        outWidth = ow;
        outHeight = oh;
        return true;
    }

    bool WriteBmp(const std::string& path, const uint8_t* rgba, uint32_t w, uint32_t h) {
        const uint32_t row = (w * 3 + 3) & ~3u, size = 54 + row * h;
        std::ofstream f(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
        if (!f) return false;
        auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
        auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
        f.write("BM", 2); u32(size); u32(0); u32(54);
        u32(40); u32(w); u32(h); u16(1); u16(24); u32(0); u32(row * h); u32(2835); u32(2835); u32(0); u32(0);
        std::vector<uint8_t> line(row, 0);
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t* p = rgba + (size_t(y) * w + x) * 4;
                line[x * 3 + 0] = p[2]; line[x * 3 + 1] = p[1]; line[x * 3 + 2] = p[0];
            }
            f.write(reinterpret_cast<const char*>(line.data()), row);
        }
        return (bool)f;
    }

    bool BmpSize(const std::string& path, int& width, int& height) {
        std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
        char head[26] = {};
        if (!f.read(head, sizeof head) || head[0] != 'B' || head[1] != 'M') return false;
        int32_t w = 0, h = 0;
        std::memcpy(&w, head + 18, 4);
        std::memcpy(&h, head + 22, 4);
        width = w;
        height = h < 0 ? -h : h;
        return w > 0 && height > 0;
    }


    bool WritePng(const std::string& path, const uint8_t* rgba, uint32_t w, uint32_t h) {
        if (!w || !h) return false;
        std::vector<uint8_t> rgb((size_t)w * h * 3);           // top-down RGB (no alpha: a picture of the screen)
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t* p = rgba + (size_t(h - 1 - y) * w + x) * 4;
                uint8_t* o = &rgb[(size_t(y) * w + x) * 3];
                o[0] = p[0]; o[1] = p[1]; o[2] = p[2];
            }
        std::ofstream f(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);   // (UTF-8 paths: not stb's fopen)
        if (!f) return false;
        auto put = [](void* ctx, void* data, int size) { static_cast<std::ofstream*>(ctx)->write(static_cast<const char*>(data), size); };
        return stbi_write_png_to_func(put, &f, (int)w, (int)h, 3, rgb.data(), (int)w * 3) != 0 && (bool)f;
    }

    bool PngSize(const std::string& path, int& width, int& height) {
        std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
        unsigned char head[24] = {};
        static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        if (!f.read(reinterpret_cast<char*>(head), sizeof head) || std::memcmp(head, sig, 8) != 0 || std::memcmp(head + 12, "IHDR", 4) != 0) return false;
        auto be = [&](int at) { return int((uint32_t(head[at]) << 24) | (uint32_t(head[at + 1]) << 16) | (uint32_t(head[at + 2]) << 8) | head[at + 3]); };
        width = be(16);
        height = be(20);
        return width > 0 && height > 0;
    }

} // namespace Engine
