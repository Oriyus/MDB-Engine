#pragma once
// The Vulkan backend's shared state (private to RHI/Vulkan/*.cpp).
//
// Simplifications of this first version (correct, not yet fast):
//  - every image lives in VK_IMAGE_LAYOUT_GENERAL from creation on (the window's images go to PRESENT_SRC to be shown),
//    so nothing tracks layouts;
//  - work is ordered by full memory barriers (all stages, all accesses) before a pass, copy, upload or dispatch that
//    follows a write, rather than barriers worked out per resource;
//  - descriptor sets come from a pool reset every frame and are written per draw (reused while a program's bindings
//    don't change); a program's loose uniforms are copied into a per-frame ring when they changed (a dynamic offset).
#include "RHI/Vulkan/VkBackend.h"
#include <volk.h>
#include <vk_mem_alloc.h>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine::Gfx::Vk {

    constexpr uint32_t kFrames = 2;            // frames in flight
    constexpr uint32_t kMaxUnits = 64;         // texture units
    constexpr uint32_t kMaxBuffers = 32;       // storage / uniform buffer bindings
    constexpr uint32_t kMaxAttribs = 16;
    // Descriptor binding numbers: each kind keeps its GL number in its own range (set 0)
    constexpr uint32_t kTextureBase = 0, kStorageBase = 64, kUniformBase = 96, kImageBase = 112, kDefaultBlock = 127;

    struct Buffer {
        VkBuffer B = VK_NULL_HANDLE;
        VmaAllocation A = nullptr;
        size_t Size = 0;
        uint32_t Uses = 0;
        uint32_t Generation = 0;     // changes when BufferData remakes it (descriptor sets cached on the old one)
        void* Mapped = nullptr;      // a read-back buffer (host memory, mapped for its life)
    };

    struct Image {
        VkImage I = VK_NULL_HANDLE;
        VmaAllocation A = nullptr;
        TextureDesc D;
        VkFormat F = VK_FORMAT_UNDEFINED;
        VkImageAspectFlags Aspect = 0;
        std::unordered_map<uint64_t, VkImageView> Views;
        SamplerDesc S;
        VkSampler Sampler = VK_NULL_HANDLE;
        uint32_t Generation = 1;
        bool Swapchain = false;
    };

    struct VertexArray {
        struct Bind { uint32_t Buf = 0; uint32_t Stride = 0; size_t Offset = 0; };
        struct Attr { bool On = false; uint32_t Binding = 0; AttribType Type = AttribType::Float4; uint32_t Offset = 0; };
        std::array<Bind, kMaxAttribs> Binds{};
        std::array<Attr, kMaxAttribs> Attrs{};
        uint32_t Index = 0;
    };

    struct Framebuffer {
        struct Att { uint32_t Tex = 0, Level = 0; int Layer = -1; };
        std::array<Att, 8> Color{};
        Att Depth;
        uint32_t DrawMask = 1;
    };

    // A compiled program: SPIR-V modules, the set layout worked out from reflection, the default uniform block
    struct Program {
        bool Compute = false;
        VkShaderModule Modules[2] = {};          // vertex + fragment, or compute
        VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
        VkPipelineLayout Layout = VK_NULL_HANDLE;
        VkPipeline ComputePipeline = VK_NULL_HANDLE;
        std::unordered_map<uint64_t, VkPipeline> Pipelines;   // by attachment formats + primitive class
        enum class Kind : uint8_t { Texture, Storage, Uniform, Block, Image };
        struct Res {
            uint32_t Binding = 0;      // descriptor binding
            Kind K = Kind::Texture;
            uint32_t Slot = 0;         // the GL number: texture unit / buffer binding / image unit
            VkImageViewType View = VK_IMAGE_VIEW_TYPE_2D;
            uint8_t Sampled = 0;       // 0 float, 1 int, 2 uint
            bool Shadow = false;
            uint32_t Count = 1;        // array of samplers: units Slot .. Slot + Count - 1
            std::string Name;
        };
        std::vector<Res> Resources;
        struct Uniform { uint32_t Offset = 0; int GLType = 0; uint32_t ArraySize = 1; uint32_t Stride = 0; int Res = -1; };   // Res: a sampler's resource
        std::unordered_map<std::string, Uniform> Uniforms;
        std::vector<uint8_t> Block;              // the default uniform block's bytes
        bool BlockDirty = true;
        uint64_t BlockFrame = ~0ull;             // frame its last copy was made in
        uint32_t BlockOffset = 0;                // that copy's offset in the frame's uniform ring
        VkBuffer BlockBuffer = VK_NULL_HANDLE;
        struct Input { uint32_t Location = 0; uint8_t Base = 0; };   // 0 float, 1 int, 2 uint
        std::vector<Input> Inputs;
        uint32_t ColorOutputs = 0;
        // descriptor set reuse: the last set written this frame and what it was written from
        VkDescriptorSet LastSet = VK_NULL_HANDLE;
        uint64_t LastSetFrame = ~0ull;
        std::vector<uint64_t> LastKey;
        std::string Name;
    };

    // Memory handed out in order within a frame (uniform copies, upload staging, constant vertex attributes)
    struct Ring {
        struct Chunk { VkBuffer B = VK_NULL_HANDLE; VmaAllocation A = nullptr; uint8_t* Ptr = nullptr; size_t Size = 0; };
        std::vector<Chunk> Chunks;
        size_t Current = 0, Offset = 0;
        VkBufferUsageFlags Usage = 0;
        size_t ChunkSize = 8u << 20;
        // `bytes` at `align`: buffer, offset, CPU pointer
        uint8_t* Alloc(size_t bytes, size_t align, VkBuffer& buffer, size_t& offset);
        void Reset() { Current = 0; Offset = 0; }
        void Destroy();
    };

    struct FrameData {
        VkCommandPool Pool = VK_NULL_HANDLE;
        std::vector<VkCommandBuffer> Cmds;
        uint32_t CmdIndex = 0;
        VkFence Fence = VK_NULL_HANDLE;
        std::vector<VkDescriptorPool> DescPools;
        uint32_t DescPool = 0;
        Ring Uniforms, Staging;
        std::vector<std::function<void()>> Deletes;
        bool Recording = false;
        bool Submitted = false;
    };

    // A window drawn into: the app's, or a torn-off ImGui panel's (framebuffer 0 = the one being drawn, `State::Tgt`)
    struct SwapTarget {
        GLFWwindow* Window = nullptr;
        VkSurfaceKHR Surface = VK_NULL_HANDLE;
        VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
        VkFormat SwapFormat = VK_FORMAT_B8G8R8A8_UNORM;
        VkExtent2D SwapExtent{};
        std::vector<VkImage> SwapImages;
        std::vector<uint32_t> SwapHandles;       // Image handles standing for them
        std::vector<VkSemaphore> RenderDone;     // per swapchain image
        std::array<VkSemaphore, kFrames> Acquired{};   // per frame in flight
        uint32_t SwapIndex = 0;
        bool SwapDirty = false, HaveImage = false;
    };

    struct State {
        // the device
        VkInstance Instance = VK_NULL_HANDLE;
        VkDebugUtilsMessengerEXT Messenger = VK_NULL_HANDLE;
        VkPhysicalDevice Physical = VK_NULL_HANDLE;
        VkPhysicalDeviceProperties Props{};
        VkDevice Device = VK_NULL_HANDLE;
        VkQueue Queue = VK_NULL_HANDLE;
        uint32_t QueueFamily = 0;
        VmaAllocator Alloc = nullptr;
        bool HasEDS3Blend = false;
        float MaxAnisotropy = 1.0f;
        VkFormat Depth24 = VK_FORMAT_D24_UNORM_S8_UINT;

        // the windows: the app's and torn-off panels' (Extra: by handle = index + 1; null = gone)
        SwapTarget Main;
        std::vector<std::unique_ptr<SwapTarget>> Extra;
        SwapTarget* Tgt = &Main;                 // framebuffer 0
        std::vector<VkSemaphore> Waits;          // images acquired and not yet waited for by a submit
        bool VSync = true;

        // frames
        std::array<FrameData, kFrames> Frames;
        FrameData Init;                          // commands outside a frame (loading before the first one)
        FrameData* Cur = nullptr;
        uint64_t FrameNo = 0;
        bool InFrame = false;
        Stats FrameStats, LastStats;

        // objects by handle (index + 1)
        std::vector<std::unique_ptr<Buffer>> Buffers;
        std::vector<std::unique_ptr<Image>> Images;
        std::vector<std::unique_ptr<VertexArray>> VAOs;
        std::vector<std::unique_ptr<Framebuffer>> FBs;
        std::vector<std::unique_ptr<Program>> Programs;
        std::unordered_map<uint64_t, VkSampler> Samplers;

        // bound state
        uint32_t FB = 0, Program = 0, VAO = 0;
        std::array<uint32_t, kMaxUnits> Units{};
        std::array<SamplerDesc, kMaxUnits> UnitSampler{};
        std::array<bool, kMaxUnits> UnitSamplerOn{};
        struct ImgBind { uint32_t Tex = 0, Level = 0; };
        std::array<ImgBind, 8> ImageBinds{};          // storage images (Gfx::BindImage)
        struct BufBind { uint32_t Buf = 0; size_t Offset = 0, Bytes = 0; };
        std::array<BufBind, kMaxBuffers> Storage{}, UniformBufs{};
        std::array<glm::vec4, kMaxAttribs> Generic{};
        std::array<bool, kMaxAttribs> GenericInt{};

        // fixed-function state
        bool DepthTest = false, DepthWrite = true, PolyOffset = false, Wireframe = false, ScissorOn = false;
        Compare DepthFunc = Compare::Less;
        Cull CullFace = Cull::None;
        float OffsetFactor = 0, OffsetUnits = 0, LineWidth = 1;
        std::array<BlendState, 8> Blend{};
        std::array<uint8_t, 8> Mask{ 15, 15, 15, 15, 15, 15, 15, 15 };
        VkViewport View{};
        int ViewX = 0, ViewY = 0, ViewW = 1, ViewH = 1;
        int ScX = 0, ScY = 0, ScW = 0, ScH = 0;
        bool StateDirty = true;

        // the pass being recorded
        bool Rendering = false;
        uint32_t PassW = 0, PassH = 0;
        uint32_t PassColorCount = 0;
        std::array<VkFormat, 8> PassColor{};
        std::array<bool, 8> PassColorInt{};
        VkFormat PassDepth = VK_FORMAT_UNDEFINED;
        bool PassToWindow = false;
        VkPipeline BoundPipeline = VK_NULL_HANDLE;
        bool NeedBarrier = false;

        // stand-ins for what isn't bound
        uint32_t DummyBuffer = 0;
        std::unordered_map<uint32_t, uint32_t> DummyTextures;   // (view type, sampled kind, shadow) -> texture
    };

    State& S();

    template <class T> T* Get(std::vector<std::unique_ptr<T>>& v, uint32_t h) { return (h && h <= v.size()) ? v[h - 1].get() : nullptr; }
    template <class T> uint32_t Add(std::vector<std::unique_ptr<T>>& v, std::unique_ptr<T> o) {
        for (size_t i = 0; i < v.size(); i++) if (!v[i]) { v[i] = std::move(o); return uint32_t(i + 1); }
        v.push_back(std::move(o));
        return (uint32_t)v.size();
    }

    // VkDevice.cpp
    VkCommandBuffer Cmd();                       // the command buffer being recorded (begun if needed)
    void Barrier();                              // a full barrier if anything was written since the last one
    void EndPass();                              // end dynamic rendering if it is on
    void Defer(std::function<void()> f);         // run once the GPU is done with this frame
    void SubmitAndWait();                        // run what is recorded now (reads back); recording goes on after
    VkDescriptorSet AllocSet(VkDescriptorSetLayout layout);
    void Check(VkResult r, const char* what);

    // VkResources.cpp
    VkFormat ToVk(Format f);
    VkImageView ViewOf(Image& img, VkImageViewType type, uint32_t level, uint32_t levels, uint32_t layer, uint32_t layers);
    VkImageView SampledView(Image& img, VkImageViewType wanted);
    VkSampler SamplerFor(const SamplerDesc& s);
    void DestroyImage(Image& img);
    uint32_t DummyTexture(VkImageViewType type, uint8_t sampled, bool shadow);
    void ImageToGeneral(VkImage image, VkImageAspectFlags aspect, uint32_t levels, uint32_t layers);
    void InitResources();
    void ShutdownResources();

    // VkProgram.cpp
    void BeginPassIfNeeded();
    void ShutdownPrograms();

} // namespace Engine::Gfx::Vk
