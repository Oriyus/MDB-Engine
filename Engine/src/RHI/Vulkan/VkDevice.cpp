// The Vulkan backend: instance, device, swapchain, frames, command buffers, barriers, per-frame memory.
#if MDB_VULKAN
#include "RHI/Vulkan/VkInternal.h"
#include "Core/Log.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace Engine::Gfx::Vk {

    static State g_State;
    State& S() { return g_State; }

    void Check(VkResult r, const char* what) {
        if (r != VK_SUCCESS) ENGINE_ERROR("Vulkan: {} failed ({})", what, (int)r);
    }

    // ---- per-frame memory ----
    uint8_t* Ring::Alloc(size_t bytes, size_t align, VkBuffer& buffer, size_t& offset) {
        auto& s = S();
        size_t at = (Offset + align - 1) / align * align;
        while (Current < Chunks.size() && at + bytes > Chunks[Current].Size) { Current++; Offset = 0; at = 0; }
        if (Current >= Chunks.size()) {
            Chunk c;
            c.Size = std::max(ChunkSize, bytes);
            VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
            bi.size = c.Size;
            bi.usage = Usage;
            VmaAllocationCreateInfo ai{};
            ai.usage = VMA_MEMORY_USAGE_AUTO;
            ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo info{};
            Check(vmaCreateBuffer(s.Alloc, &bi, &ai, &c.B, &c.A, &info), "ring buffer");
            c.Ptr = (uint8_t*)info.pMappedData;
            Chunks.push_back(c);
            Current = Chunks.size() - 1;
            at = 0;
        }
        buffer = Chunks[Current].B;
        offset = at;
        Offset = at + bytes;
        return Chunks[Current].Ptr + at;
    }

    void Ring::Destroy() {
        for (auto& c : Chunks) vmaDestroyBuffer(S().Alloc, c.B, c.A);
        Chunks.clear();
        Current = Offset = 0;
    }

    // A frame's rings keep their chunks for the next use, except big ones made for one large upload
    static void TrimRing(Ring& r) {
        size_t kept = 0;
        for (size_t i = 0; i < r.Chunks.size(); i++) {
            if (r.Chunks[i].Size > r.ChunkSize || kept >= 4) { vmaDestroyBuffer(S().Alloc, r.Chunks[i].B, r.Chunks[i].A); r.Chunks[i].B = VK_NULL_HANDLE; }
            else kept++;
        }
        r.Chunks.erase(std::remove_if(r.Chunks.begin(), r.Chunks.end(), [](const Ring::Chunk& c) { return c.B == VK_NULL_HANDLE; }), r.Chunks.end());
        r.Reset();
    }

    static void MakeFrame(FrameData& f) {
        auto& s = S();
        VkCommandPoolCreateInfo pi{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pi.queueFamilyIndex = s.QueueFamily;
        pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        Check(vkCreateCommandPool(s.Device, &pi, nullptr, &f.Pool), "command pool");
        VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        Check(vkCreateFence(s.Device, &fi, nullptr, &f.Fence), "fence");
        f.Uniforms.Usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        f.Uniforms.ChunkSize = 16u << 20;
        f.Staging.Usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        f.Staging.ChunkSize = 32u << 20;
    }

    static VkDescriptorPool MakeDescriptorPool() {
        const VkDescriptorPoolSize sizes[] = {
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096 * 24 },
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096 * 8 },
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096 * 2 },
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4096 },
            { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024 },
        };
        VkDescriptorPoolCreateInfo ci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        ci.maxSets = 4096;
        ci.poolSizeCount = (uint32_t)std::size(sizes);
        ci.pPoolSizes = sizes;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        Check(vkCreateDescriptorPool(S().Device, &ci, nullptr, &pool), "descriptor pool");
        return pool;
    }

    VkDescriptorSet AllocSet(VkDescriptorSetLayout layout) {
        FrameData& f = *S().Cur;
        for (;;) {
            if (f.DescPool >= f.DescPools.size()) f.DescPools.push_back(MakeDescriptorPool());
            VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            ai.descriptorPool = f.DescPools[f.DescPool];
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &layout;
            VkDescriptorSet set = VK_NULL_HANDLE;
            const VkResult r = vkAllocateDescriptorSets(S().Device, &ai, &set);
            if (r == VK_SUCCESS) { S().FrameStats.DescriptorSets++; return set; }
            if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) { Check(r, "descriptor set"); return VK_NULL_HANDLE; }
            f.DescPool++;
        }
    }

    // ---- recording ----
    VkCommandBuffer Cmd() {
        auto& s = S();
        FrameData& f = *s.Cur;
        if (!f.Recording) {
            if (f.CmdIndex >= f.Cmds.size()) {
                VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
                ai.commandPool = f.Pool;
                ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                ai.commandBufferCount = 1;
                VkCommandBuffer cb = VK_NULL_HANDLE;
                Check(vkAllocateCommandBuffers(s.Device, &ai, &cb), "command buffer");
                f.Cmds.push_back(cb);
            }
            VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(f.Cmds[f.CmdIndex], &bi);
            f.Recording = true;
            s.StateDirty = true;
            s.BoundPipeline = VK_NULL_HANDLE;
            s.NeedBarrier = true;   // whatever an earlier command buffer wrote
        }
        return f.Cmds[f.CmdIndex];
    }

    void Barrier() {
        auto& s = S();
        if (!s.NeedBarrier) return;
        VkMemoryBarrier2 mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
        mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo di{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(Cmd(), &di);
        s.NeedBarrier = false;
    }

    void EndPass() {
        auto& s = S();
        if (!s.Rendering) return;
        vkCmdEndRendering(Cmd());
        s.Rendering = false;
        s.NeedBarrier = true;
        s.BoundPipeline = VK_NULL_HANDLE;
    }

    void Defer(std::function<void()> fn) {
        auto& s = S();
        if (!s.Device) return;
        s.Cur->Deletes.push_back(std::move(fn));
    }

    static void SwapImageLayout(SwapTarget& t, VkImageLayout from, VkImageLayout to) {
        auto& s = S();
        VkImageMemoryBarrier2 b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = t.SwapImages[t.SwapIndex];
        b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkDependencyInfo di{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        di.imageMemoryBarrierCount = 1;
        di.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(Cmd(), &di);
    }

    // Submit what is recorded in the current frame data (waiting for the window's image the first time in a frame)
    static void Submit(FrameData& f, const std::vector<VkSemaphore>& signals, VkFence fence) {
        auto& s = S();
        VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkCommandBuffer cb = VK_NULL_HANDLE;
        if (f.Recording) {
            cb = f.Cmds[f.CmdIndex];
            vkEndCommandBuffer(cb);
            f.Recording = false;
            f.CmdIndex++;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cb;
        }
        std::vector<VkSemaphore> waits;
        std::vector<VkPipelineStageFlags> stages;
        if (&f != &s.Init && !s.Waits.empty()) {   // images acquired since the last submit
            waits.swap(s.Waits);
            stages.assign(waits.size(), waitStage);
            si.waitSemaphoreCount = (uint32_t)waits.size();
            si.pWaitSemaphores = waits.data();
            si.pWaitDstStageMask = stages.data();
        }
        if (!signals.empty()) { si.signalSemaphoreCount = (uint32_t)signals.size(); si.pSignalSemaphores = signals.data(); }
        Check(vkQueueSubmit(s.Queue, 1, &si, fence), "queue submit");
    }

    static void ResetFrame(FrameData& f) {
        auto& s = S();
        for (auto& d : f.Deletes) d();
        f.Deletes.clear();
        vkResetCommandPool(s.Device, f.Pool, 0);
        f.CmdIndex = 0;
        for (auto p : f.DescPools) vkResetDescriptorPool(s.Device, p, 0);
        f.DescPool = 0;
        TrimRing(f.Uniforms);
        TrimRing(f.Staging);
        f.Submitted = false;
    }

    void SubmitAndWait() {
        auto& s = S();
        EndPass();
        FrameData& f = *s.Cur;
        if (!f.Recording) return;
        Submit(f, {}, VK_NULL_HANDLE);
        vkQueueWaitIdle(s.Queue);
        if (&f == &s.Init) ResetFrame(f);
    }

    // The loading done outside frames, run before the first frame that follows
    static void FlushInit() {
        auto& s = S();
        FrameData& f = s.Init;
        if (!f.Recording && f.Deletes.empty()) return;
        FrameData* cur = s.Cur;
        s.Cur = &f;
        EndPass();
        s.Cur = cur;
        if (f.Recording) {
            Submit(f, {}, f.Fence);
            vkWaitForFences(s.Device, 1, &f.Fence, VK_TRUE, UINT64_MAX);
            vkResetFences(s.Device, 1, &f.Fence);
        }
        ResetFrame(f);
    }

    // ---- swapchain ----
    static void DestroySwapchainImages(SwapTarget& t) {
        auto& s = S();
        for (uint32_t h : t.SwapHandles) {
            if (Image* img = Get(s.Images, h)) {
                for (auto& [k, v] : img->Views) vkDestroyImageView(s.Device, v, nullptr);
                s.Images[h - 1].reset();
            }
        }
        t.SwapHandles.clear();
        for (auto sem : t.RenderDone) vkDestroySemaphore(s.Device, sem, nullptr);
        t.RenderDone.clear();
    }

    static bool MakeSwapchain(SwapTarget& t) {
        auto& s = S();
        int fw = 0, fh = 0;
        glfwGetFramebufferSize(t.Window, &fw, &fh);
        if (fw <= 0 || fh <= 0) return false;   // minimized
        VkSurfaceCapabilitiesKHR caps{};
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s.Physical, t.Surface, &caps);
        uint32_t n = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(s.Physical, t.Surface, &n, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(n);
        vkGetPhysicalDeviceSurfaceFormatsKHR(s.Physical, t.Surface, &n, formats.data());
        VkSurfaceFormatKHR fmt = formats.empty() ? VkSurfaceFormatKHR{ VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR } : formats[0];
        for (auto& f : formats) if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { fmt = f; break; }
        vkGetPhysicalDeviceSurfacePresentModesKHR(s.Physical, t.Surface, &n, nullptr);
        std::vector<VkPresentModeKHR> modes(n);
        vkGetPhysicalDeviceSurfacePresentModesKHR(s.Physical, t.Surface, &n, modes.data());
        VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
        if (!s.VSync) {
            if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end()) mode = VK_PRESENT_MODE_MAILBOX_KHR;
            if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end()) mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        }
        VkExtent2D extent = caps.currentExtent;
        if (extent.width == UINT32_MAX) extent = { (uint32_t)fw, (uint32_t)fh };
        extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
        if (extent.width == 0 || extent.height == 0) return false;
        uint32_t count = caps.minImageCount + 1;
        if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;

        VkSwapchainCreateInfoKHR ci{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
        ci.surface = t.Surface;
        ci.minImageCount = count;
        ci.imageFormat = fmt.format;
        ci.imageColorSpace = fmt.colorSpace;
        ci.imageExtent = extent;
        ci.imageArrayLayers = 1;
        ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.preTransform = caps.currentTransform;
        ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        ci.presentMode = mode;
        ci.clipped = VK_TRUE;
        ci.oldSwapchain = t.Swapchain;
        VkSwapchainKHR sc = VK_NULL_HANDLE;
        const VkResult r = vkCreateSwapchainKHR(s.Device, &ci, nullptr, &sc);
        if (r != VK_SUCCESS) { Check(r, "swapchain"); return false; }
        DestroySwapchainImages(t);
        if (t.Swapchain) vkDestroySwapchainKHR(s.Device, t.Swapchain, nullptr);
        t.Swapchain = sc;
        t.SwapFormat = fmt.format;
        t.SwapExtent = extent;
        vkGetSwapchainImagesKHR(s.Device, sc, &n, nullptr);
        t.SwapImages.resize(n);
        vkGetSwapchainImagesKHR(s.Device, sc, &n, t.SwapImages.data());
        for (VkImage vi : t.SwapImages) {
            auto img = std::make_unique<Image>();
            img->I = vi;
            img->F = fmt.format;
            img->D.Fmt = Format::RGBA8;
            img->D.Width = extent.width;
            img->D.Height = extent.height;
            img->Aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            img->Swapchain = true;
            t.SwapHandles.push_back(Add(s.Images, std::move(img)));
            VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            VkSemaphore sem = VK_NULL_HANDLE;
            vkCreateSemaphore(s.Device, &si, nullptr, &sem);
            t.RenderDone.push_back(sem);
        }
        t.SwapDirty = false;
        return true;
    }

    static void MakeAcquireSemaphores(SwapTarget& t) {
        auto& s = S();
        VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        for (auto& a : t.Acquired) Check(vkCreateSemaphore(s.Device, &si, nullptr, &a), "semaphore");
    }

    static void DestroyTarget(SwapTarget& t) {
        auto& s = S();
        DestroySwapchainImages(t);
        if (t.Swapchain) vkDestroySwapchainKHR(s.Device, t.Swapchain, nullptr);
        for (auto& a : t.Acquired) if (a) vkDestroySemaphore(s.Device, a, nullptr);
        if (t.Surface) vkDestroySurfaceKHR(s.Instance, t.Surface, nullptr);
        t = SwapTarget();
    }

    // The target's next image (remade when its window's size changed); false = nothing to draw into (minimized)
    static bool Acquire(SwapTarget& t) {
        auto& s = S();
        t.HaveImage = false;
        int fw = 0, fh = 0;
        glfwGetFramebufferSize(t.Window, &fw, &fh);
        if (fw <= 0 || fh <= 0) return false;
        if (!t.Swapchain || t.SwapDirty || (uint32_t)fw != t.SwapExtent.width || (uint32_t)fh != t.SwapExtent.height) {
            vkDeviceWaitIdle(s.Device);
            MakeSwapchain(t);
        }
        if (!t.Swapchain) return false;
        VkSemaphore sem = t.Acquired[s.FrameNo % kFrames];
        VkResult r = vkAcquireNextImageKHR(s.Device, t.Swapchain, UINT64_MAX, sem, VK_NULL_HANDLE, &t.SwapIndex);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            vkDeviceWaitIdle(s.Device);
            if (MakeSwapchain(t)) r = vkAcquireNextImageKHR(s.Device, t.Swapchain, UINT64_MAX, sem, VK_NULL_HANDLE, &t.SwapIndex);
        }
        t.HaveImage = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
        if (r == VK_SUBOPTIMAL_KHR) t.SwapDirty = true;
        if (t.HaveImage) s.Waits.push_back(sem);
        return t.HaveImage;
    }

    // ---- start and stop ----
    static VKAPI_ATTR VkBool32 VKAPI_CALL OnDebug(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT,
                                                  const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
        static int count = 0;
        if (count++ < 200) {
            if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ENGINE_ERROR("Vulkan: {}", data->pMessage);
            else ENGINE_WARN("Vulkan: {}", data->pMessage);
        }
        return VK_FALSE;
    }

    static bool HasExtension(const std::vector<VkExtensionProperties>& list, const char* name) {
        for (auto& e : list) if (!std::strcmp(e.extensionName, name)) return true;
        return false;
    }

    bool Init(GLFWwindow* window, bool vsync, std::string& error) {
        auto& s = S();
        if (volkInitialize() != VK_SUCCESS) { error = "no Vulkan loader (vulkan-1.dll / libvulkan.so) on this system"; return false; }
        if (volkGetInstanceVersion() < VK_API_VERSION_1_3) { error = "the Vulkan loader is older than 1.3"; return false; }

        // instance
        uint32_t glfwCount = 0;
        const char** glfwExt = glfwGetRequiredInstanceExtensions(&glfwCount);
        if (!glfwExt) { error = "GLFW found no Vulkan surface support"; return false; }
        std::vector<const char*> exts(glfwExt, glfwExt + glfwCount);
        uint32_t n = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> instExts(n);
        vkEnumerateInstanceExtensionProperties(nullptr, &n, instExts.data());
        const bool debugUtils = HasExtension(instExts, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        if (debugUtils) exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        std::vector<const char*> layers;
        const char* want = std::getenv("MDB_VK_VALIDATION");
        if (want && *want == '1') {
            vkEnumerateInstanceLayerProperties(&n, nullptr);
            std::vector<VkLayerProperties> lp(n);
            vkEnumerateInstanceLayerProperties(&n, lp.data());
            bool found = false;
            for (auto& l : lp) if (!std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation")) found = true;
            if (found) layers.push_back("VK_LAYER_KHRONOS_validation");
            else ENGINE_WARN("MDB_VK_VALIDATION=1, but the validation layer isn't installed (the Vulkan SDK has it)");
        }
        VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
        app.pApplicationName = "MDB Engine";
        app.pEngineName = "MDB Engine";
        app.apiVersion = VK_API_VERSION_1_3;
        VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
        ici.pApplicationInfo = &app;
        ici.enabledExtensionCount = (uint32_t)exts.size();
        ici.ppEnabledExtensionNames = exts.data();
        ici.enabledLayerCount = (uint32_t)layers.size();
        ici.ppEnabledLayerNames = layers.data();
        if (vkCreateInstance(&ici, nullptr, &s.Instance) != VK_SUCCESS) { error = "vkCreateInstance failed"; return false; }
        volkLoadInstance(s.Instance);
        if (debugUtils && !layers.empty()) {
            VkDebugUtilsMessengerCreateInfoEXT mi{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
            mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            mi.pfnUserCallback = &OnDebug;
            vkCreateDebugUtilsMessengerEXT(s.Instance, &mi, nullptr, &s.Messenger);
        }
        s.Main.Window = window;
        if (glfwCreateWindowSurface(s.Instance, window, nullptr, &s.Main.Surface) != VK_SUCCESS) { error = "no Vulkan surface for the window"; Shutdown(); return false; }

        // the GPU: Vulkan 1.3 with the extensions this backend draws with; a discrete one first
        static const char* kDeviceExts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME,
                                             VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME, VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME };
        vkEnumeratePhysicalDevices(s.Instance, &n, nullptr);
        std::vector<VkPhysicalDevice> gpus(n);
        vkEnumeratePhysicalDevices(s.Instance, &n, gpus.data());
        int best = -1;
        std::string why = "no GPU";
        for (int i = 0; i < (int)gpus.size(); i++) {
            VkPhysicalDeviceProperties p{};
            vkGetPhysicalDeviceProperties(gpus[i], &p);
            if (p.apiVersion < VK_API_VERSION_1_3) { why = std::string(p.deviceName) + " has Vulkan older than 1.3"; continue; }
            uint32_t m = 0;
            vkEnumerateDeviceExtensionProperties(gpus[i], nullptr, &m, nullptr);
            std::vector<VkExtensionProperties> de(m);
            vkEnumerateDeviceExtensionProperties(gpus[i], nullptr, &m, de.data());
            bool all = true;
            for (auto* e : kDeviceExts) if (!HasExtension(de, e)) { all = false; why = std::string(p.deviceName) + " lacks " + e; }
            if (!all) continue;
            uint32_t qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(gpus[i], &qn, nullptr);
            std::vector<VkQueueFamilyProperties> qf(qn);
            vkGetPhysicalDeviceQueueFamilyProperties(gpus[i], &qn, qf.data());
            int family = -1;
            for (uint32_t q = 0; q < qn; q++) {
                VkBool32 present = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(gpus[i], q, s.Main.Surface, &present);
                if ((qf[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qf[q].queueFlags & VK_QUEUE_COMPUTE_BIT) && present) { family = (int)q; break; }
            }
            if (family < 0) { why = std::string(p.deviceName) + " has no queue that draws, computes and presents"; continue; }
            if (best < 0 || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { best = i; s.QueueFamily = (uint32_t)family; }
        }
        if (best < 0) { error = why; Shutdown(); return false; }
        s.Physical = gpus[best];
        vkGetPhysicalDeviceProperties(s.Physical, &s.Props);

        // features: what is there of what is used
        VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT };
        VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vin{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT };
        VkPhysicalDeviceDepthClipControlFeaturesEXT clip{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT };
        VkPhysicalDeviceVulkan13Features f13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        VkPhysicalDeviceVulkan12Features f12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        VkPhysicalDeviceVulkan11Features f11{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
        VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        f2.pNext = &f11; f11.pNext = &f12; f12.pNext = &f13; f13.pNext = &vin; vin.pNext = &eds3; eds3.pNext = &clip;
        vkGetPhysicalDeviceFeatures2(s.Physical, &f2);
        if (!f13.dynamicRendering || !f13.synchronization2 || !vin.vertexInputDynamicState || !clip.depthClipControl ||
            !eds3.extendedDynamicState3ColorBlendEnable || !eds3.extendedDynamicState3ColorBlendEquation ||
            !eds3.extendedDynamicState3ColorWriteMask || !eds3.extendedDynamicState3PolygonMode) {
            error = std::string(s.Props.deviceName) + " lacks a Vulkan feature this backend needs (dynamic rendering, dynamic vertex input or blend state, depth clip control)";
            Shutdown();
            return false;
        }
        // keep only what is used (the chain stays as queried for the rest)
        VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3On{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT };
        eds3On.extendedDynamicState3ColorBlendEnable = eds3On.extendedDynamicState3ColorBlendEquation = VK_TRUE;
        eds3On.extendedDynamicState3ColorWriteMask = eds3On.extendedDynamicState3PolygonMode = VK_TRUE;
        VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vinOn{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT };
        vinOn.vertexInputDynamicState = VK_TRUE;
        VkPhysicalDeviceDepthClipControlFeaturesEXT clipOn{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT };
        clipOn.depthClipControl = VK_TRUE;
        VkPhysicalDeviceVulkan13Features on13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        on13.dynamicRendering = on13.synchronization2 = VK_TRUE;
        on13.maintenance4 = f13.maintenance4;
        VkPhysicalDeviceVulkan12Features on12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
        on12.shaderOutputLayer = f12.shaderOutputLayer;
        on12.shaderOutputViewportIndex = f12.shaderOutputViewportIndex;
        on12.drawIndirectCount = f12.drawIndirectCount;
        on12.samplerFilterMinmax = f12.samplerFilterMinmax;
        on12.scalarBlockLayout = f12.scalarBlockLayout;
        on12.storageBuffer8BitAccess = f12.storageBuffer8BitAccess;
        VkPhysicalDeviceVulkan11Features on11{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
        on11.shaderDrawParameters = f11.shaderDrawParameters;
        VkPhysicalDeviceFeatures2 on2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        const VkPhysicalDeviceFeatures& have = f2.features;
        VkPhysicalDeviceFeatures& use = on2.features;
        use.samplerAnisotropy = have.samplerAnisotropy;
        use.textureCompressionBC = have.textureCompressionBC;
        use.fillModeNonSolid = have.fillModeNonSolid;
        use.wideLines = have.wideLines;
        use.largePoints = have.largePoints;
        use.multiDrawIndirect = have.multiDrawIndirect;
        use.drawIndirectFirstInstance = have.drawIndirectFirstInstance;
        use.imageCubeArray = have.imageCubeArray;
        use.independentBlend = have.independentBlend;
        use.depthClamp = have.depthClamp;
        use.depthBiasClamp = have.depthBiasClamp;
        use.fragmentStoresAndAtomics = have.fragmentStoresAndAtomics;
        use.vertexPipelineStoresAndAtomics = have.vertexPipelineStoresAndAtomics;
        use.shaderStorageImageWriteWithoutFormat = have.shaderStorageImageWriteWithoutFormat;
        use.shaderStorageImageReadWithoutFormat = have.shaderStorageImageReadWithoutFormat;
        use.shaderClipDistance = have.shaderClipDistance;
        use.shaderImageGatherExtended = have.shaderImageGatherExtended;
        use.geometryShader = have.geometryShader;
        use.shaderInt64 = have.shaderInt64;
        on2.pNext = &on11; on11.pNext = &on12; on12.pNext = &on13; on13.pNext = &vinOn; vinOn.pNext = &eds3On; eds3On.pNext = &clipOn;
        s.MaxAnisotropy = have.samplerAnisotropy ? s.Props.limits.maxSamplerAnisotropy : 1.0f;

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo qi{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
        qi.queueFamilyIndex = s.QueueFamily;
        qi.queueCount = 1;
        qi.pQueuePriorities = &priority;
        VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
        dci.pNext = &on2;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qi;
        dci.enabledExtensionCount = (uint32_t)std::size(kDeviceExts);
        dci.ppEnabledExtensionNames = kDeviceExts;
        if (vkCreateDevice(s.Physical, &dci, nullptr, &s.Device) != VK_SUCCESS) { error = "vkCreateDevice failed"; Shutdown(); return false; }
        volkLoadDevice(s.Device);
        vkGetDeviceQueue(s.Device, s.QueueFamily, 0, &s.Queue);

        VmaVulkanFunctions vf{};
        vf.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
        vf.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
        VmaAllocatorCreateInfo ai{};
        ai.physicalDevice = s.Physical;
        ai.device = s.Device;
        ai.instance = s.Instance;
        ai.vulkanApiVersion = VK_API_VERSION_1_3;
        ai.pVulkanFunctions = &vf;
        if (vmaCreateAllocator(&ai, &s.Alloc) != VK_SUCCESS) { error = "the memory allocator didn't start"; Shutdown(); return false; }

        // a depth + stencil format for Depth24S8 (AMD has no D24S8)
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(s.Physical, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) s.Depth24 = VK_FORMAT_D32_SFLOAT_S8_UINT;

        s.VSync = vsync;
        for (auto& f : s.Frames) MakeFrame(f);
        MakeFrame(s.Init);
        s.Cur = &s.Init;
        MakeAcquireSemaphores(s.Main);
        if (!MakeSwapchain(s.Main)) ENGINE_WARN("Vulkan: no swapchain yet (the window is minimized)");
        for (auto& g : s.Generic) g = glm::vec4(0, 0, 0, 1);
        InitResources();
        ENGINE_INFO("Vulkan device:   {} (Vulkan {}.{}.{}, driver {:x})", s.Props.deviceName, VK_API_VERSION_MAJOR(s.Props.apiVersion),
                    VK_API_VERSION_MINOR(s.Props.apiVersion), VK_API_VERSION_PATCH(s.Props.apiVersion), s.Props.driverVersion);
        return true;
    }

    void WaitIdle() { if (S().Device) vkDeviceWaitIdle(S().Device); }

    void Shutdown() {
        auto& s = S();
        if (s.Device) {
            vkDeviceWaitIdle(s.Device);
            FlushInit();
            for (auto& f : s.Frames) { s.Cur = &f; ResetFrame(f); }
            s.Cur = &s.Init;
            ShutdownPrograms();
            ShutdownResources();
            for (auto& f : s.Frames) ResetFrame(f);
            ResetFrame(s.Init);
            for (auto& t : s.Extra) if (t) DestroyTarget(*t);
            s.Extra.clear();
            DestroyTarget(s.Main);
            for (FrameData* f : { &s.Frames[0], &s.Frames[1], &s.Init }) {
                f->Uniforms.Destroy();
                f->Staging.Destroy();
                for (auto p : f->DescPools) vkDestroyDescriptorPool(s.Device, p, nullptr);
                vkDestroyCommandPool(s.Device, f->Pool, nullptr);
                vkDestroyFence(s.Device, f->Fence, nullptr);
            }
            if (s.Alloc) vmaDestroyAllocator(s.Alloc);
            vkDestroyDevice(s.Device, nullptr);
        }
        if (s.Messenger) vkDestroyDebugUtilsMessengerEXT(s.Instance, s.Messenger, nullptr);
        if (s.Instance) vkDestroyInstance(s.Instance, nullptr);
        s = State();
    }

    void SetVSync(bool on) { auto& s = S(); if (s.VSync != on) { s.VSync = on; s.Main.SwapDirty = true; for (auto& t : s.Extra) if (t) t->SwapDirty = true; } }

    void BeginFrame() {
        auto& s = S();
        if (!s.Device) return;
        FlushInit();
        FrameData& f = s.Frames[s.FrameNo % kFrames];
        if (f.Submitted) {
            vkWaitForFences(s.Device, 1, &f.Fence, VK_TRUE, UINT64_MAX);
            vkResetFences(s.Device, 1, &f.Fence);
        }
        s.Cur = &f;
        ResetFrame(f);
        s.InFrame = true;
        s.FrameStats = {};

        s.Waits.clear();
        s.Tgt = &s.Main;
        for (auto& t : s.Extra) if (t) t->HaveImage = false;
        Acquire(s.Main);
        Cmd();
        if (s.Main.HaveImage) SwapImageLayout(s.Main, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    }

    // ---- torn-off windows ----
    uint32_t CreateWindowTarget(GLFWwindow* window) {
        auto& s = S();
        auto t = std::make_unique<SwapTarget>();
        t->Window = window;
        if (glfwCreateWindowSurface(s.Instance, window, nullptr, &t->Surface) != VK_SUCCESS) { ENGINE_WARN("Vulkan: no surface for a new window"); return 0; }
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(s.Physical, s.QueueFamily, t->Surface, &present);
        if (!present) { vkDestroySurfaceKHR(s.Instance, t->Surface, nullptr); ENGINE_WARN("Vulkan: the queue can't present to a new window"); return 0; }
        MakeAcquireSemaphores(*t);
        for (size_t i = 0; i < s.Extra.size(); i++) if (!s.Extra[i]) { s.Extra[i] = std::move(t); return (uint32_t)i + 1; }
        s.Extra.push_back(std::move(t));
        return (uint32_t)s.Extra.size();
    }

    void DestroyWindowTarget(uint32_t id) {
        auto& s = S();
        if (id == 0 || id > s.Extra.size() || !s.Extra[id - 1]) return;
        EndPass();
        if (s.Tgt == s.Extra[id - 1].get()) s.Tgt = &s.Main;
        vkDeviceWaitIdle(s.Device);
        for (VkSemaphore a : s.Extra[id - 1]->Acquired)     // an image acquired this frame and not waited for yet
            s.Waits.erase(std::remove(s.Waits.begin(), s.Waits.end(), a), s.Waits.end());
        DestroyTarget(*s.Extra[id - 1]);
        s.Extra[id - 1].reset();
    }

    bool BeginWindowTarget(uint32_t id) {
        auto& s = S();
        if (!s.InFrame || id == 0 || id > s.Extra.size() || !s.Extra[id - 1]) return false;
        SwapTarget& t = *s.Extra[id - 1];
        EndPass();
        if (!t.HaveImage && !Acquire(t)) return false;
        SwapImageLayout(t, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        s.Tgt = &t;
        return true;
    }

    void EndWindowTarget() {
        auto& s = S();
        EndPass();
        s.Tgt = &s.Main;
    }

    void EndFrame() {
        auto& s = S();
        if (!s.Device || !s.InFrame) return;
        FrameData& f = *s.Cur;
        EndPass();
        s.Tgt = &s.Main;
        std::vector<SwapTarget*> shown;       // every window with an image this frame: presented together
        if (s.Main.HaveImage) shown.push_back(&s.Main);
        for (auto& t : s.Extra) if (t && t->HaveImage) shown.push_back(t.get());
        std::vector<VkSemaphore> done;
        std::vector<VkSwapchainKHR> chains;
        std::vector<uint32_t> indices;
        for (SwapTarget* t : shown) {
            SwapImageLayout(*t, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
            done.push_back(t->RenderDone[t->SwapIndex]);
            chains.push_back(t->Swapchain);
            indices.push_back(t->SwapIndex);
        }
        Cmd();   // there is always something to submit (the fence)
        Submit(f, done, f.Fence);
        f.Submitted = true;
        if (!shown.empty()) {
            std::vector<VkResult> results(shown.size(), VK_SUCCESS);
            VkPresentInfoKHR pi{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
            pi.waitSemaphoreCount = (uint32_t)done.size();
            pi.pWaitSemaphores = done.data();
            pi.swapchainCount = (uint32_t)chains.size();
            pi.pSwapchains = chains.data();
            pi.pImageIndices = indices.data();
            pi.pResults = results.data();
            vkQueuePresentKHR(s.Queue, &pi);
            for (size_t i = 0; i < shown.size(); i++)
                if (results[i] == VK_ERROR_OUT_OF_DATE_KHR || results[i] == VK_SUBOPTIMAL_KHR) shown[i]->SwapDirty = true;
        }
        for (SwapTarget* t : shown) t->HaveImage = false;
        s.LastStats = s.FrameStats;
        s.FrameNo++;
        s.InFrame = false;
        s.Cur = &s.Init;
    }

    std::string DeviceName() { return S().Props.deviceName; }
    uint64_t FrameNumber() { return S().FrameNo; }
    Stats LastFrameStats() { return S().LastStats; }

} // namespace Engine::Gfx::Vk
#endif
