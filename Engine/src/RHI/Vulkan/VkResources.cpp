// The Vulkan backend: textures, samplers, buffers, vertex arrays, framebuffers; uploads, copies and read-backs.
#if MDB_VULKAN
#include "RHI/Vulkan/VkInternal.h"
#include "Core/Log.h"
#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <cstring>

namespace Engine::Gfx::Vk {

    VkFormat ToVk(Format f) {
        switch (f) {
        case Format::R8: return VK_FORMAT_R8_UNORM;
        case Format::RG8: return VK_FORMAT_R8G8_UNORM;
        case Format::RGBA8: return VK_FORMAT_R8G8B8A8_UNORM;
        case Format::SRGBA8: return VK_FORMAT_R8G8B8A8_SRGB;
        case Format::R16F: return VK_FORMAT_R16_SFLOAT;
        case Format::RG16F: return VK_FORMAT_R16G16_SFLOAT;
        case Format::RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case Format::R32F: return VK_FORMAT_R32_SFLOAT;
        case Format::RG32F: return VK_FORMAT_R32G32_SFLOAT;
        case Format::RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case Format::R32I: return VK_FORMAT_R32_SINT;
        case Format::R32UI: return VK_FORMAT_R32_UINT;
        case Format::RGBA32UI: return VK_FORMAT_R32G32B32A32_UINT;
        case Format::Depth16: return VK_FORMAT_D16_UNORM;
        case Format::Depth24S8: return S().Depth24;
        case Format::Depth32F: return VK_FORMAT_D32_SFLOAT;
        case Format::BC7: return VK_FORMAT_BC7_UNORM_BLOCK;
        case Format::BC7_SRGB: return VK_FORMAT_BC7_SRGB_BLOCK;
        case Format::BC5: return VK_FORMAT_BC5_UNORM_BLOCK;
        case Format::RGB8: return VK_FORMAT_R8G8B8A8_UNORM;     // RGB data is stored as RGBA
        case Format::RGB32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
        default: return VK_FORMAT_R8G8B8A8_UNORM;
        }
    }

    static VkImageViewType DefaultViewType(const TextureDesc& d) {
        switch (d.Type) {
        case TextureType::Tex2DArray: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        case TextureType::Cube: return VK_IMAGE_VIEW_TYPE_CUBE;
        case TextureType::CubeArray: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        case TextureType::Tex3D: return VK_IMAGE_VIEW_TYPE_3D;
        default: return VK_IMAGE_VIEW_TYPE_2D;
        }
    }

    void ImageToGeneral(VkImage image, VkImageAspectFlags aspect, uint32_t levels, uint32_t layers) {
        VkImageMemoryBarrier2 b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
        b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = { aspect, 0, levels, 0, layers };
        VkDependencyInfo di{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        di.imageMemoryBarrierCount = 1;
        di.pImageMemoryBarriers = &b;
        EndPass();
        vkCmdPipelineBarrier2(Cmd(), &di);
    }

    uint32_t CreateTexture(const TextureDesc& d) {
        auto& s = S();
        auto img = std::make_unique<Image>();
        img->D = d;
        img->D.Layers = std::max(1u, d.Layers);
        img->D.Levels = std::max(1u, d.Levels);
        img->F = ToVk(d.Fmt);
        const bool depth = IsDepth(d.Fmt);
        img->Aspect = depth ? (d.Fmt == Format::Depth24S8 ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT) : VK_IMAGE_ASPECT_COLOR_BIT;
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(s.Physical, img->F, &fp);
        const VkFormatFeatureFlags ff = fp.optimalTilingFeatures;
        VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ci.imageType = d.Type == TextureType::Tex3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        ci.format = img->F;
        ci.extent = { d.Width, d.Height, d.Type == TextureType::Tex3D ? img->D.Layers : 1u };
        ci.mipLevels = img->D.Levels;
        ci.arrayLayers = d.Type == TextureType::Tex3D ? 1u : img->D.Layers;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (ff & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if ((ff & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && !IsCompressed(d.Fmt)) ci.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        if (d.Type == TextureType::Cube || d.Type == TextureType::CubeArray) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        if (d.Type == TextureType::Tex2DArray && d.Width == d.Height && img->D.Layers % 6 == 0) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        if (d.Type == TextureType::Tex3D) ci.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
        if (d.Fmt == Format::SRGBA8 || d.Fmt == Format::RGBA8) ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (vmaCreateImage(s.Alloc, &ci, &ai, &img->I, &img->A, nullptr) != VK_SUCCESS) {
            ENGINE_ERROR("Vulkan: couldn't make a {} x {} texture", d.Width, d.Height);
            return 0;
        }
        ImageToGeneral(img->I, img->Aspect, img->D.Levels, ci.arrayLayers);
        // GL's default: mipmapped linear repeat, no comparison
        img->S.Mipmaps = img->D.Levels > 1;
        return Add(s.Images, std::move(img));
    }

    void DestroyImage(Image& img) {
        auto& s = S();
        for (auto& [k, v] : img.Views) vkDestroyImageView(s.Device, v, nullptr);
        img.Views.clear();
        if (!img.Swapchain && img.I) vmaDestroyImage(s.Alloc, img.I, img.A);
        img.I = VK_NULL_HANDLE;
    }

    void DeleteTexture(uint32_t tex) {
        auto& s = S();
        Image* img = Get(s.Images, tex);
        if (!img || img->Swapchain) return;
        for (auto& u : s.Units) if (u == tex) u = 0;
        std::unique_ptr<Image> owned = std::move(s.Images[tex - 1]);
        auto* raw = owned.release();
        Defer([raw]() { DestroyImage(*raw); delete raw; });
    }

    TextureDesc DescribeTexture(uint32_t tex) {
        Image* img = Get(S().Images, tex);
        return img ? img->D : TextureDesc{};
    }

    VkImageView ViewOf(Image& img, VkImageViewType type, uint32_t level, uint32_t levels, uint32_t layer, uint32_t layers) {
        const uint64_t key = (uint64_t)type | ((uint64_t)level << 8) | ((uint64_t)levels << 16) | ((uint64_t)layer << 24) | ((uint64_t)layers << 44);
        auto it = img.Views.find(key);
        if (it != img.Views.end()) return it->second;
        VkImageViewCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        ci.image = img.I;
        ci.viewType = type;
        ci.format = img.F;
        // a sampled view of a depth + stencil image reads the depth only
        VkImageAspectFlags aspect = img.Aspect;
        if (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        ci.subresourceRange = { aspect, level, levels, layer, layers };
        VkImageView v = VK_NULL_HANDLE;
        Check(vkCreateImageView(S().Device, &ci, nullptr, &v), "image view");
        img.Views[key] = v;
        return v;
    }

    // The whole texture seen as the shader wants it (a 2D texture as a one-layer array, the first layer of an array as 2D...)
    VkImageView SampledView(Image& img, VkImageViewType wanted) {
        const uint32_t layers = img.D.Type == TextureType::Tex3D ? 1 : img.D.Layers;
        uint32_t count = layers;
        switch (wanted) {
        case VK_IMAGE_VIEW_TYPE_2D: case VK_IMAGE_VIEW_TYPE_3D: count = 1; break;
        case VK_IMAGE_VIEW_TYPE_CUBE: count = 6; break;
        case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY: count = layers / 6 * 6; break;
        default: break;
        }
        if (wanted == VK_IMAGE_VIEW_TYPE_3D && img.D.Type != TextureType::Tex3D) wanted = DefaultViewType(img.D);
        if ((wanted == VK_IMAGE_VIEW_TYPE_CUBE || wanted == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) && (layers < 6 || img.D.Width != img.D.Height)) {
            wanted = DefaultViewType(img.D);   // not a cube: something else bound there; at least a valid view
            count = wanted == VK_IMAGE_VIEW_TYPE_2D ? 1 : layers;
        }
        return ViewOf(img, wanted, 0, img.D.Levels, 0, std::max(1u, count));
    }

    static VkFilter VkFilt(Filter f) { return f == Filter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; }
    static VkSamplerAddressMode VkWrap(Wrap w) {
        switch (w) {
        case Wrap::Clamp: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case Wrap::Border: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        case Wrap::Mirror: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    }

    VkSampler SamplerFor(const SamplerDesc& sd) {
        auto& s = S();
        uint64_t key = 1469598103934665603ull;
        auto mix = [&](const void* p, size_t n) { for (size_t i = 0; i < n; i++) key = (key ^ ((const uint8_t*)p)[i]) * 1099511628211ull; };
        mix(&sd.Min, 1); mix(&sd.Mag, 1); mix(&sd.Mip, 1); mix(&sd.Mipmaps, 1); mix(&sd.U, 1); mix(&sd.V, 1); mix(&sd.W, 1);
        mix(&sd.Anisotropy, 4); mix(&sd.CompareOn, 1); mix(&sd.CompareOp, 1); mix(&sd.Border, 16); mix(&sd.MinLod, 4); mix(&sd.MaxLod, 4); mix(&sd.LodBias, 4);
        auto it = s.Samplers.find(key);
        if (it != s.Samplers.end()) return it->second;
        VkSamplerCreateInfo ci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        ci.magFilter = VkFilt(sd.Mag);
        ci.minFilter = VkFilt(sd.Min);
        ci.mipmapMode = sd.Mip == Filter::Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.addressModeU = VkWrap(sd.U);
        ci.addressModeV = VkWrap(sd.V);
        ci.addressModeW = VkWrap(sd.W);
        ci.mipLodBias = sd.LodBias;
        ci.anisotropyEnable = sd.Anisotropy > 1.0f && s.MaxAnisotropy > 1.0f;
        ci.maxAnisotropy = std::min(sd.Anisotropy, s.MaxAnisotropy);
        ci.compareEnable = sd.CompareOn;
        static const VkCompareOp ops[] = { VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL,
                                           VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS };
        ci.compareOp = ops[(int)sd.CompareOp];
        ci.minLod = sd.Mipmaps ? std::max(0.0f, sd.MinLod) : 0.0f;
        ci.maxLod = sd.Mipmaps ? sd.MaxLod : 0.25f;   // GL's non-mipmap minification: level 0 only
        // a border colour: transparent black, opaque black or opaque white (what GL users ask for in practice)
        ci.borderColor = sd.Border.r > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : sd.Border.a > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        VkSampler smp = VK_NULL_HANDLE;
        Check(vkCreateSampler(s.Device, &ci, nullptr, &smp), "sampler");
        s.Samplers[key] = smp;
        return smp;
    }

    void SetSampler(uint32_t tex, const SamplerDesc& sd) {
        Image* img = Get(S().Images, tex);
        if (!img) return;
        img->S = sd;
        img->Sampler = VK_NULL_HANDLE;
        img->Generation++;
    }

    // ---- uploads ----
    static uint32_t BlockBytes(Format f) { return f == Format::BC5 || f == Format::BC7 || f == Format::BC7_SRGB ? 16 : 0; }

    // Pixels in `from` converted to what an image of format `to` stores (the conversions the engine's uploads need)
    static bool Convert(Format from, Format to, const uint8_t* src, size_t pixels, std::vector<uint8_t>& out) {
        auto half = [](float v) { return glm::packHalf1x16(v); };
        if (from == Format::RGB8 && (to == Format::RGBA8 || to == Format::SRGBA8)) {
            out.resize(pixels * 4);
            for (size_t i = 0; i < pixels; i++) { out[i * 4] = src[i * 3]; out[i * 4 + 1] = src[i * 3 + 1]; out[i * 4 + 2] = src[i * 3 + 2]; out[i * 4 + 3] = 255; }
            return true;
        }
        const int fromN = from == Format::R32F ? 1 : from == Format::RG32F ? 2 : from == Format::RGB32F ? 3 : from == Format::RGBA32F ? 4 : 0;
        const int toN = to == Format::R16F ? 1 : to == Format::RG16F ? 2 : to == Format::RGBA16F ? 4 : to == Format::R32F ? 1 : to == Format::RG32F ? 2 : to == Format::RGBA32F ? 4 : 0;
        const bool toHalf = to == Format::R16F || to == Format::RG16F || to == Format::RGBA16F;
        if (fromN && toN) {
            const float* f = (const float*)src;
            out.resize(pixels * toN * (toHalf ? 2 : 4));
            for (size_t i = 0; i < pixels; i++)
                for (int c = 0; c < toN; c++) {
                    const float v = c < fromN ? f[i * fromN + c] : (c == 3 ? 1.0f : 0.0f);
                    if (toHalf) ((uint16_t*)out.data())[i * toN + c] = half(v);
                    else ((float*)out.data())[i * toN + c] = v;
                }
            return true;
        }
        return false;
    }

    // A staging area for `bytes` this frame (or a buffer of its own for big uploads, freed with the frame)
    static uint8_t* Stage(size_t bytes, VkBuffer& buffer, size_t& offset) {
        auto& s = S();
        s.FrameStats.Uploads++;
        s.FrameStats.UploadBytes += bytes;
        return s.Cur->Staging.Alloc(bytes, 16, buffer, offset);
    }

    void UploadTexture(uint32_t tex, uint32_t level, uint32_t x, uint32_t y, uint32_t layer, uint32_t w, uint32_t h, uint32_t layers,
                       Format dataFormat, const void* data, size_t bytes) {
        auto& s = S();
        Image* img = Get(s.Images, tex);
        if (!img || !data || !w || !h) return;
        std::vector<uint8_t> converted;
        const uint8_t* src = (const uint8_t*)data;
        size_t size = bytes;
        if (dataFormat != img->D.Fmt && !IsCompressed(dataFormat)) {
            const bool same = (dataFormat == Format::RGBA8 && img->D.Fmt == Format::SRGBA8) || (dataFormat == Format::SRGBA8 && img->D.Fmt == Format::RGBA8) ||
                              (BytesPerPixel(dataFormat) == BytesPerPixel(img->D.Fmt) && dataFormat != Format::RGB8 && dataFormat != Format::RGB32F &&
                               !((dataFormat == Format::R32F && img->D.Fmt == Format::RG16F) || (dataFormat == Format::RG16F && img->D.Fmt == Format::R32F)));
            if (!same) {
                if (!Convert(dataFormat, img->D.Fmt, src, size_t(w) * h * std::max(1u, layers), converted)) {
                    ENGINE_WARN("Vulkan: no conversion of texture data from format {} to {}", (int)dataFormat, (int)img->D.Fmt);
                    return;
                }
                src = converted.data();
                size = converted.size();
            }
        }
        VkBuffer buffer = VK_NULL_HANDLE;
        size_t offset = 0;
        uint8_t* dst = Stage(size, buffer, offset);
        std::memcpy(dst, src, size);
        EndPass();
        Barrier();
        VkBufferImageCopy r{};
        r.bufferOffset = offset;
        r.imageSubresource = { img->Aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? (VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT : img->Aspect, level,
                               img->D.Type == TextureType::Tex3D ? 0 : layer, img->D.Type == TextureType::Tex3D ? 1 : std::max(1u, layers) };
        r.imageOffset = { (int32_t)x, (int32_t)y, img->D.Type == TextureType::Tex3D ? (int32_t)layer : 0 };
        r.imageExtent = { w, h, img->D.Type == TextureType::Tex3D ? std::max(1u, layers) : 1u };
        if (BlockBytes(dataFormat)) {   // compressed: whole blocks (the extent is in pixels, cut at the image's edge)
            const uint32_t lw = std::max(1u, img->D.Width >> level), lh = std::max(1u, img->D.Height >> level);
            r.imageExtent.width = std::min(w, lw - x);
            r.imageExtent.height = std::min(h, lh - y);
        }
        vkCmdCopyBufferToImage(Cmd(), buffer, img->I, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        s.NeedBarrier = true;
    }

    void GenerateMipmaps(uint32_t tex) {
        auto& s = S();
        Image* img = Get(s.Images, tex);
        if (!img || img->D.Levels < 2 || IsCompressed(img->D.Fmt)) return;
        EndPass();
        const uint32_t layers = img->D.Type == TextureType::Tex3D ? 1 : img->D.Layers;
        int32_t w = (int32_t)img->D.Width, h = (int32_t)img->D.Height;
        for (uint32_t l = 1; l < img->D.Levels; l++) {
            s.NeedBarrier = true;
            Barrier();
            const int32_t nw = std::max(1, w / 2), nh = std::max(1, h / 2);
            VkImageBlit b{};
            b.srcSubresource = { img->Aspect, l - 1, 0, layers };
            b.srcOffsets[1] = { w, h, 1 };
            b.dstSubresource = { img->Aspect, l, 0, layers };
            b.dstOffsets[1] = { nw, nh, 1 };
            vkCmdBlitImage(Cmd(), img->I, VK_IMAGE_LAYOUT_GENERAL, img->I, VK_IMAGE_LAYOUT_GENERAL, 1, &b, IsDepth(img->D.Fmt) || IsInteger(img->D.Fmt) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
            w = nw; h = nh;
        }
        s.NeedBarrier = true;
    }

    bool ReadTexture(uint32_t tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Format outFormat, void* out, size_t bytes) {
        auto& s = S();
        Image* img = Get(s.Images, tex);
        if (!img || !w || !h) return false;
        if (IsCompressed(img->D.Fmt)) {
            // Decoded by the GPU: blitted into a plain RGBA8 image (sRGB kept: the stored values come back as GL gives
            // them), which is read instead. BC formats can be blit sources on desktop GPUs; checked anyway.
            VkFormatProperties fp{};
            vkGetPhysicalDeviceFormatProperties(s.Physical, img->F, &fp);
            if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) return false;
            TextureDesc td;
            td.Fmt = img->D.Fmt == Format::BC7_SRGB ? Format::SRGBA8 : Format::RGBA8;
            td.Width = w;
            td.Height = h;
            const uint32_t temp = Vk::CreateTexture(td);
            Image* t = Get(s.Images, temp);
            if (!t) return false;
            EndPass();
            Barrier();
            VkImageBlit b{};
            b.srcSubresource = { img->Aspect, level, img->D.Type == TextureType::Tex3D ? 0 : layer, 1 };
            b.srcOffsets[0] = { (int32_t)x, (int32_t)y, 0 };
            b.srcOffsets[1] = { (int32_t)(x + w), (int32_t)(y + h), 1 };
            b.dstSubresource = { t->Aspect, 0, 0, 1 };
            b.dstOffsets[1] = { (int32_t)w, (int32_t)h, 1 };
            vkCmdBlitImage(Cmd(), img->I, VK_IMAGE_LAYOUT_GENERAL, t->I, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
            s.NeedBarrier = true;
            const bool ok = Vk::ReadTexture(temp, 0, 0, 0, 0, w, h, outFormat == Format::SRGBA8 ? td.Fmt : outFormat, out, bytes);
            Vk::DeleteTexture(temp);
            return ok;
        }
        const uint32_t bpp = BytesPerPixel(img->D.Fmt);
        const size_t size = size_t(w) * h * bpp;
        VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = size;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VkBuffer buf = VK_NULL_HANDLE;
        VmaAllocation alloc = nullptr;
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(s.Alloc, &bi, &ai, &buf, &alloc, &info) != VK_SUCCESS) return false;
        EndPass();
        Barrier();
        VkBufferImageCopy r{};
        r.imageSubresource = { img->Aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? (VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT : img->Aspect, level, img->D.Type == TextureType::Tex3D ? 0 : layer, 1 };
        r.imageOffset = { (int32_t)x, (int32_t)y, img->D.Type == TextureType::Tex3D ? (int32_t)layer : 0 };
        r.imageExtent = { w, h, 1 };
        vkCmdCopyImageToBuffer(Cmd(), img->I, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &r);
        s.NeedBarrier = true;
        SubmitAndWait();
        vmaInvalidateAllocation(s.Alloc, alloc, 0, VK_WHOLE_SIZE);
        const uint8_t* src = (const uint8_t*)info.pMappedData;
        bool ok = true;
        const size_t pixels = size_t(w) * h;
        if (outFormat == img->D.Fmt || (BytesPerPixel(outFormat) == bpp && !(outFormat == Format::RGBA32F && img->D.Fmt == Format::RGBA16F))) {
            std::memcpy(out, src, std::min(bytes, size));
            if (img->Swapchain && img->F == VK_FORMAT_B8G8R8A8_UNORM)   // the window's BGRA as RGBA
                for (size_t i = 0; i < std::min(bytes, size) / 4; i++) std::swap(((uint8_t*)out)[i * 4], ((uint8_t*)out)[i * 4 + 2]);
        }
        else if (img->D.Fmt == Format::RGBA16F && outFormat == Format::RGBA32F && bytes >= pixels * 16) {
            for (size_t i = 0; i < pixels * 4; i++) ((float*)out)[i] = glm::unpackHalf1x16(((const uint16_t*)src)[i]);
        }
        else if ((img->D.Fmt == Format::RGBA16F || img->D.Fmt == Format::RGBA32F) && outFormat == Format::RGBA8 && bytes >= pixels * 4) {
            for (size_t i = 0; i < pixels * 4; i++) {
                const float v = img->D.Fmt == Format::RGBA16F ? glm::unpackHalf1x16(((const uint16_t*)src)[i]) : ((const float*)src)[i];
                ((uint8_t*)out)[i] = (uint8_t)std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f);
            }
        }
        else if (img->D.Fmt == Format::R16F && outFormat == Format::R32F && bytes >= pixels * 4) {
            for (size_t i = 0; i < pixels; i++) ((float*)out)[i] = glm::unpackHalf1x16(((const uint16_t*)src)[i]);
        }
        else if (img->D.Fmt == Format::Depth24S8 && outFormat == Format::Depth32F && bytes >= pixels * 4 && s.Depth24 == VK_FORMAT_D24_UNORM_S8_UINT) {
            for (size_t i = 0; i < pixels; i++) ((float*)out)[i] = float(((const uint32_t*)src)[i] & 0xFFFFFF) / 16777215.0f;
        }
        else ok = false;
        vmaDestroyBuffer(s.Alloc, buf, alloc);
        return ok;
    }

    void CopyTexture(uint32_t src, uint32_t srcLevel, uint32_t srcLayer, uint32_t dst, uint32_t dstLevel, uint32_t dstLayer, uint32_t w, uint32_t h, uint32_t layers) {
        auto& s = S();
        Image* a = Get(s.Images, src);
        Image* b = Get(s.Images, dst);
        if (!a || !b) return;
        EndPass();
        Barrier();
        VkImageCopy c{};
        c.srcSubresource = { a->Aspect, srcLevel, a->D.Type == TextureType::Tex3D ? 0 : srcLayer, a->D.Type == TextureType::Tex3D ? 1 : layers };
        c.dstSubresource = { b->Aspect, dstLevel, b->D.Type == TextureType::Tex3D ? 0 : dstLayer, b->D.Type == TextureType::Tex3D ? 1 : layers };
        c.srcOffset = { 0, 0, a->D.Type == TextureType::Tex3D ? (int32_t)srcLayer : 0 };
        c.dstOffset = { 0, 0, b->D.Type == TextureType::Tex3D ? (int32_t)dstLayer : 0 };
        c.extent = { w, h, (a->D.Type == TextureType::Tex3D) ? layers : 1u };
        vkCmdCopyImage(Cmd(), a->I, VK_IMAGE_LAYOUT_GENERAL, b->I, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        s.NeedBarrier = true;
    }

    // ---- buffers ----
    static void MakeBuffer(Buffer& b, size_t bytes) {
        VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = std::max<size_t>(bytes, 16);
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        Check(vmaCreateBuffer(S().Alloc, &bi, &ai, &b.B, &b.A, nullptr), "buffer");
        b.Size = bytes;
        b.Generation++;
    }

    static void FillBuffer(Buffer& b, size_t offset, size_t bytes, const void* data) {
        auto& s = S();
        if (!bytes || !data) return;
        VkBuffer staging = VK_NULL_HANDLE;
        size_t at = 0;
        std::memcpy(Stage(bytes, staging, at), data, bytes);
        EndPass();
        Barrier();
        VkBufferCopy c{ at, offset, bytes };
        vkCmdCopyBuffer(Cmd(), staging, b.B, 1, &c);
        s.NeedBarrier = true;
    }

    uint32_t CreateBuffer(size_t bytes, const void* data, uint32_t uses) {
        auto b = std::make_unique<Buffer>();
        b->Uses = uses;
        MakeBuffer(*b, bytes);
        FillBuffer(*b, 0, bytes, data);
        return Add(S().Buffers, std::move(b));
    }

    static void DropBuffer(Buffer& b) {
        VkBuffer vb = b.B;
        VmaAllocation va = b.A;
        b.B = VK_NULL_HANDLE;
        b.A = nullptr;
        if (vb) Defer([vb, va]() { vmaDestroyBuffer(S().Alloc, vb, va); });
    }

    void DeleteBuffer(uint32_t buf) {
        auto& s = S();
        Buffer* b = Get(s.Buffers, buf);
        if (!b) return;
        DropBuffer(*b);
        s.Buffers[buf - 1].reset();
    }

    void BufferData(uint32_t buf, size_t bytes, const void* data) {
        Buffer* b = Get(S().Buffers, buf);
        if (!b) return;
        DropBuffer(*b);
        MakeBuffer(*b, bytes);
        FillBuffer(*b, 0, bytes, data);
    }

    void BufferSubData(uint32_t buf, size_t offset, size_t bytes, const void* data) {
        Buffer* b = Get(S().Buffers, buf);
        if (!b || offset + bytes > std::max<size_t>(b->Size, 16)) return;
        FillBuffer(*b, offset, bytes, data);
    }

    uint32_t CreateReadbackBuffer(size_t bytes) {
        auto b = std::make_unique<Buffer>();
        VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = std::max<size_t>(bytes, 16);
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        Check(vmaCreateBuffer(S().Alloc, &bi, &ai, &b->B, &b->A, &info), "read-back buffer");
        b->Size = bytes;
        b->Mapped = info.pMappedData;
        std::memset(b->Mapped, 0, bytes);
        return Add(S().Buffers, std::move(b));
    }

    const void* MappedBuffer(uint32_t buf) {
        Buffer* b = Get(S().Buffers, buf);
        if (!b || !b->Mapped) return nullptr;
        vmaInvalidateAllocation(S().Alloc, b->A, 0, VK_WHOLE_SIZE);   // (a no-op on coherent memory)
        return b->Mapped;
    }

    void CopyBuffer(uint32_t src, size_t srcOffset, uint32_t dst, size_t dstOffset, size_t bytes) {
        auto& s = S();
        Buffer* a = Get(s.Buffers, src);
        Buffer* b = Get(s.Buffers, dst);
        if (!a || !b || !a->B || !b->B || !bytes) return;
        EndPass();
        Barrier();
        VkBufferCopy c{ srcOffset, dstOffset, bytes };
        vkCmdCopyBuffer(Cmd(), a->B, b->B, 1, &c);
        s.NeedBarrier = true;
        if (b->Mapped) {                   // made visible to the CPU (read once the frame's fence has passed)
            VkMemoryBarrier2 mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
            mb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
            mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            VkDependencyInfo di{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            di.memoryBarrierCount = 1;
            di.pMemoryBarriers = &mb;
            vkCmdPipelineBarrier2(Cmd(), &di);
        }
    }

    void CopyTextureToBuffer(uint32_t tex, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Format,
                             uint32_t buf, size_t offset) {
        auto& s = S();
        Image* img = Get(s.Images, tex);
        Buffer* b = Get(s.Buffers, buf);
        if (!img || !b || !b->B || !w || !h || IsCompressed(img->D.Fmt)) return;
        EndPass();
        Barrier();
        VkBufferImageCopy r{};
        r.bufferOffset = offset;
        r.imageSubresource = { img->Aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? (VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT : img->Aspect, level, 0, 1 };
        r.imageOffset = { (int32_t)x, (int32_t)y, 0 };
        r.imageExtent = { w, h, 1 };
        vkCmdCopyImageToBuffer(Cmd(), img->I, VK_IMAGE_LAYOUT_GENERAL, b->B, 1, &r);
        s.NeedBarrier = true;
        if (b->Mapped) {                   // made visible to the CPU (read once the frame's fence has passed)
            VkMemoryBarrier2 mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
            mb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
            mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            VkDependencyInfo di{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            di.memoryBarrierCount = 1;
            di.pMemoryBarriers = &mb;
            vkCmdPipelineBarrier2(Cmd(), &di);
        }
    }

    size_t BufferSize(uint32_t buf) { Buffer* b = Get(S().Buffers, buf); return b ? b->Size : 0; }

    bool ReadBuffer(uint32_t buf, size_t offset, size_t bytes, void* out) {
        auto& s = S();
        Buffer* b = Get(s.Buffers, buf);
        if (!b || !bytes) return false;
        VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VkBuffer rb = VK_NULL_HANDLE;
        VmaAllocation ra = nullptr;
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(s.Alloc, &bi, &ai, &rb, &ra, &info) != VK_SUCCESS) return false;
        EndPass();
        Barrier();
        VkBufferCopy c{ offset, 0, bytes };
        vkCmdCopyBuffer(Cmd(), b->B, rb, 1, &c);
        s.NeedBarrier = true;
        SubmitAndWait();
        vmaInvalidateAllocation(s.Alloc, ra, 0, VK_WHOLE_SIZE);
        std::memcpy(out, info.pMappedData, bytes);
        vmaDestroyBuffer(s.Alloc, rb, ra);
        return true;
    }

    // ---- vertex arrays ----
    uint32_t CreateVertexArray() { return Add(S().VAOs, std::make_unique<VertexArray>()); }
    void DeleteVertexArray(uint32_t vao) { auto& s = S(); if (Get(s.VAOs, vao)) { s.VAOs[vao - 1].reset(); if (s.VAO == vao) s.VAO = 0; } }
    void VertexArrayBuffer(uint32_t vao, uint32_t binding, uint32_t buf, uint32_t stride, size_t offset) {
        VertexArray* v = Get(S().VAOs, vao);
        if (v && binding < kMaxAttribs) v->Binds[binding] = { buf, stride, offset };
    }
    void VertexArrayAttrib(uint32_t vao, uint32_t location, uint32_t binding, AttribType type, uint32_t offset) {
        VertexArray* v = Get(S().VAOs, vao);
        if (v && location < kMaxAttribs) v->Attrs[location] = { true, binding, type, offset };
    }
    void VertexArrayIndexBuffer(uint32_t vao, uint32_t buf) { if (VertexArray* v = Get(S().VAOs, vao)) v->Index = buf; }
    void BindVertexArray(uint32_t vao) { S().VAO = vao; }
    void VertexAttrib(uint32_t location, const glm::vec4& v) { auto& s = S(); if (location < kMaxAttribs) { s.Generic[location] = v; s.GenericInt[location] = false; } }
    void VertexAttribI(uint32_t location, const glm::ivec4& v) {
        auto& s = S();
        if (location >= kMaxAttribs) return;
        std::memcpy(&s.Generic[location], &v, sizeof(v));
        s.GenericInt[location] = true;
    }

    // ---- framebuffers ----
    uint32_t CreateFramebuffer() { return Add(S().FBs, std::make_unique<Framebuffer>()); }
    void DeleteFramebuffer(uint32_t fb) {
        auto& s = S();
        if (!Get(s.FBs, fb)) return;
        if (s.FB == fb) { EndPass(); s.FB = 0; }
        s.FBs[fb - 1].reset();
    }
    void FramebufferTexture(uint32_t fb, uint32_t attachment, uint32_t tex, uint32_t level, int layer) {
        auto& s = S();
        Framebuffer* f = Get(s.FBs, fb);
        if (!f) return;
        if (s.FB == fb) EndPass();
        if (attachment == DepthAttachment) f->Depth = { tex, level, layer };
        else if (attachment < 8) f->Color[attachment] = { tex, level, layer };
    }
    void FramebufferDrawBuffers(uint32_t fb, uint32_t mask) {
        auto& s = S();
        if (Framebuffer* f = Get(s.FBs, fb)) { f->DrawMask = mask; if (s.FB == fb) s.StateDirty = true; }
    }
    void BindFramebuffer(uint32_t fb) {
        auto& s = S();
        if (s.FB == fb && s.Rendering) return;
        EndPass();
        s.FB = fb;
    }
    uint32_t BoundFramebuffer() { return S().FB; }

    void BlitFramebuffer(uint32_t src, uint32_t dst, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1, bool linear, bool depth) {
        auto& s = S();
        auto attachmentImage = [&](uint32_t fb, uint32_t& level, uint32_t& layer) -> Image* {
            level = 0; layer = 0;
            if (fb == 0) return s.Tgt->HaveImage ? Get(s.Images, s.Tgt->SwapHandles[s.Tgt->SwapIndex]) : nullptr;
            Framebuffer* f = Get(s.FBs, fb);
            if (!f) return nullptr;
            const Framebuffer::Att& a = depth ? f->Depth : f->Color[0];
            level = a.Level; layer = a.Layer < 0 ? 0 : (uint32_t)a.Layer;
            return Get(s.Images, a.Tex);
        };
        uint32_t sl, sa, dl, da;
        Image* a = attachmentImage(src, sl, sa);
        Image* b = attachmentImage(dst, dl, da);
        if (!a || !b) return;
        if (dst == 0) { const int h = (int)s.Tgt->SwapExtent.height; dy0 = h - dy0; dy1 = h - dy1; }   // the window is drawn the other way up
        if (src == 0) { const int h = (int)s.Tgt->SwapExtent.height; sy0 = h - sy0; sy1 = h - sy1; }
        EndPass();
        Barrier();
        VkImageBlit r{};
        r.srcSubresource = { depth ? (VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT : a->Aspect, sl, sa, 1 };
        r.srcOffsets[0] = { sx0, sy0, 0 };
        r.srcOffsets[1] = { sx1, sy1, 1 };
        r.dstSubresource = { depth ? (VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT : b->Aspect, dl, da, 1 };
        r.dstOffsets[0] = { dx0, dy0, 0 };
        r.dstOffsets[1] = { dx1, dy1, 1 };
        vkCmdBlitImage(Cmd(), a->I, VK_IMAGE_LAYOUT_GENERAL, b->I, VK_IMAGE_LAYOUT_GENERAL, 1, &r, linear && !depth ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        s.NeedBarrier = true;
    }

    // ---- stand-ins for what a shader reads and nothing is bound to ----
    uint32_t DummyTexture(VkImageViewType type, uint8_t sampled, bool shadow) {
        auto& s = S();
        const uint32_t key = (uint32_t)type | (uint32_t(sampled) << 8) | (uint32_t(shadow) << 12);
        auto it = s.DummyTextures.find(key);
        if (it != s.DummyTextures.end()) return it->second;
        TextureDesc d;
        d.Type = type == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? TextureType::Tex2DArray : type == VK_IMAGE_VIEW_TYPE_CUBE ? TextureType::Cube :
                 type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? TextureType::CubeArray : type == VK_IMAGE_VIEW_TYPE_3D ? TextureType::Tex3D : TextureType::Tex2D;
        d.Fmt = shadow ? Format::Depth32F : sampled == 1 ? Format::R32I : sampled == 2 ? Format::RGBA32UI : Format::RGBA8;
        d.Layers = (d.Type == TextureType::Cube || d.Type == TextureType::CubeArray) ? 6 : 1;
        const uint32_t tex = Vk::CreateTexture(d);
        Image* img = Get(s.Images, tex);
        if (img) {
            // GL reads an unbound unit as (0, 0, 0, 1); a shadow stand-in is lit (depth 1)
            VkClearColorValue c{};
            c.float32[3] = 1.0f;
            VkImageSubresourceRange range{ img->Aspect, 0, 1, 0, d.Type == TextureType::Tex3D ? 1u : d.Layers };
            EndPass();
            if (shadow) { VkClearDepthStencilValue dv{ 1.0f, 0 }; vkCmdClearDepthStencilImage(Cmd(), img->I, VK_IMAGE_LAYOUT_GENERAL, &dv, 1, &range); }
            else vkCmdClearColorImage(Cmd(), img->I, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &range);
            s.NeedBarrier = true;
            SamplerDesc sd;
            sd.Min = sd.Mag = Filter::Nearest;
            sd.Mipmaps = false;
            sd.CompareOn = shadow;
            img->S = sd;
        }
        s.DummyTextures[key] = tex;
        return tex;
    }

    void InitResources() {
        auto& s = S();
        std::vector<uint8_t> zeros(65536, 0);
        s.DummyBuffer = CreateBuffer(zeros.size(), zeros.data(), BufferStorage | BufferUniform);
    }

    void ShutdownResources() {
        auto& s = S();
        for (auto& b : s.Buffers) if (b && b->B) vmaDestroyBuffer(s.Alloc, b->B, b->A);
        s.Buffers.clear();
        for (auto& i : s.Images) if (i) DestroyImage(*i);
        s.Images.clear();
        for (auto& [k, v] : s.Samplers) vkDestroySampler(s.Device, v, nullptr);
        s.Samplers.clear();
        s.Main.SwapHandles.clear();
        for (auto& t : s.Extra) if (t) t->SwapHandles.clear();
    }

} // namespace Engine::Gfx::Vk
#endif
