#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace Engine {

    // Reads an RGBA8 texture back through a framebuffer + glReadPixels (so it works on WebGL too) and box-filters it
    // down to at most maxWidth pixels wide (never up). Rows come bottom-up, as GL and BMP have them. Call on the GL
    // thread; it waits for the GPU (a stall: for save-game thumbnails, not every frame).
    bool ReadTextureScaled(uint32_t texture, uint32_t width, uint32_t height, int maxWidth,
                           std::vector<uint8_t>& rgba, int& outWidth, int& outHeight);

    // A 24-bit BMP from bottom-up RGBA8 rows (stb_image reads it back, so ui.image can show it)
    bool WriteBmp(const std::string& path, const uint8_t* rgba, uint32_t width, uint32_t height);
    // The size in a BMP's header; false if the file isn't one
    bool BmpSize(const std::string& path, int& width, int& height);
    // A PNG (RGB, top-down) from bottom-up RGBA8 rows: save-game thumbnails, a fraction of a BMP's size
    bool WritePng(const std::string& path, const uint8_t* rgba, uint32_t width, uint32_t height);
    // The size in a PNG's header; false if the file isn't one
    bool PngSize(const std::string& path, int& width, int& height);

} // namespace Engine
