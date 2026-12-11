#pragma once
// The render hardware interface (roadmap Phase 3 item 2): every GPU call of the engine is meant to go through here, with
// an OpenGL backend (RHI/Gfx.cpp: the same GL 4.5 calls the engine made before) and a Vulkan one (RHI/Vulkan). It is
// ported to pass by pass: code not ported yet still calls OpenGL directly, which does nothing on Vulkan (the GL entry
// points are stubs there, Gfx::InstallGLStubs), so such features are simply missing on Vulkan until they are ported.
//
// The model is OpenGL's, on purpose (so porting a pass is mostly renaming calls): objects are uint32 handles (on OpenGL
// the GL names themselves, so ported and unported code can share them), resources are bound to numbered slots
// (texture units, storage / uniform buffer bindings) and draw state is set and kept. What Vulkan needs on top (render
// passes, pipelines, descriptor sets, layouts, barriers) the Vulkan backend works out from that state:
//  - a pass starts at the first draw or clear after BindFramebuffer and ends at the next bind, copy, upload, dispatch
//    or read (the bound framebuffer stays bound across them, as in GL);
//  - shaders are the engine's GLSL 4.50, compiled by glslang with Vulkan's relaxed rules (loose uniforms become one
//    uniform block per program); bindings keep their GL numbers in separate ranges per kind (Vulkan/VkProgram.cpp);
//  - coordinates follow GL: depth -1..1 (VK_EXT_depth_clip_control), images stored bottom row first; only drawing
//    into the window (framebuffer 0) flips, so sampling a rendered texture reads it as OpenGL would.
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>
#include <string>
#include <vector>

struct GLFWwindow;

namespace Engine::Gfx {

    enum class Backend : uint8_t { OpenGL, Vulkan };
    Backend Active();
    inline bool IsVulkan() { return Active() == Backend::Vulkan; }
    inline bool IsGL() { return Active() == Backend::OpenGL; }
    const char* BackendName(Backend b);
    // Chosen once, before the window is made: --vulkan / --opengl on the command line, else MDB_RENDERER=vulkan|opengl,
    // else `fallback` (the app's preference: the Game's video setting "renderer"). Vulkan needs a desktop build with
    // MDB_VULKAN; falls back to OpenGL (logged) when it can't start.
    Backend ChooseBackend(int argc, char** argv, Backend fallback = Backend::OpenGL);
    void SetBackend(Backend b);
    bool VulkanBuilt();

    // ---- device ----
    // Window.cpp: OpenGL makes its context itself; Vulkan is started on the window here (instance, device, swapchain).
    // False = Vulkan couldn't start (the reason is logged): the caller falls back to OpenGL.
    bool InitVulkan(GLFWwindow* window, bool vsync, std::string& error);
    void Shutdown();
    void SetVSync(bool on);
    // Once a frame (Application): BeginFrame before anything draws, EndFrame after the UI (presents on Vulkan)
    void BeginFrame();
    void EndFrame();
    // Other OS windows (torn-off ImGui panels) on Vulkan: CreateWindowTarget(GLFWwindow*) -> id (0 = none / OpenGL, whose
    // windows have contexts of their own); between Begin and End this frame, framebuffer 0 is that window (presented at
    // EndFrame with the main one); Begin = false: nothing to draw into (minimized)
    uint32_t CreateWindowTarget(void* glfwWindow);
    void DestroyWindowTarget(uint32_t id);
    bool BeginWindowTarget(uint32_t id);
    void EndWindowTarget();
    void WaitIdle();
    std::string DeviceName();       // "NVIDIA GeForce RTX 2060" (logs, crash reports)
    // Every GL entry point (glad's pointers) becomes a call that does nothing (Vulkan: code not ported yet runs harmlessly)
    void InstallGLStubs();
    uint64_t FrameNumber();

    // ---- formats ----
    enum class Format : uint8_t {
        None, R8, RG8, RGBA8, SRGBA8, R16F, RG16F, RGBA16F, R32F, RG32F, RGBA32F, R32I, R32UI, RGBA32UI,
        Depth16, Depth24S8, Depth32F, BC7, BC7_SRGB, BC5,
        RGB8, RGB32F,   // upload data only (no RGB textures: they become RGBA)
    };
    bool IsDepth(Format f);
    bool IsCompressed(Format f);
    bool IsInteger(Format f);
    uint32_t BytesPerPixel(Format f);              // 0 for compressed formats (16 bytes a 4 x 4 block)

    enum class TextureType : uint8_t { Tex2D, Tex2DArray, Cube, CubeArray, Tex3D };
    struct TextureDesc {
        TextureType Type = TextureType::Tex2D;
        Format Fmt = Format::RGBA8;
        uint32_t Width = 1, Height = 1;
        uint32_t Layers = 1;     // array layers (cube: 6, cube array: 6 x n), or the depth of a 3D texture
        uint32_t Levels = 1;
    };
    enum class Filter : uint8_t { Nearest, Linear };
    enum class Wrap : uint8_t { Repeat, Clamp, Border, Mirror };
    enum class Compare : uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
    struct SamplerDesc {
        Filter Min = Filter::Linear, Mag = Filter::Linear, Mip = Filter::Linear;
        bool Mipmaps = true;                  // false = level 0 only (GL_LINEAR / GL_NEAREST minification)
        Wrap U = Wrap::Repeat, V = Wrap::Repeat, W = Wrap::Repeat;
        float Anisotropy = 1.0f;
        bool CompareOn = false;               // a depth texture read through sampler*Shadow
        Compare CompareOp = Compare::LessEqual;
        glm::vec4 Border{ 0.0f };
        float MinLod = -1000.0f, MaxLod = 1000.0f, LodBias = 0.0f;
    };

    uint32_t CreateTexture(const TextureDesc& desc);
    void DeleteTexture(uint32_t tex);
    TextureDesc DescribeTexture(uint32_t tex);
    void SetSampler(uint32_t tex, const SamplerDesc& s);            // the texture's own sampling (glTextureParameter)
    // Pixels into a region: layer = array layer (cube face = layer % 6) or 3D slice. `data` is in `dataFormat` (converted
    // when it isn't the texture's: RGB8 / RGB32F / RGBA32F into RGBA8 / RGBA16F ...). Compressed data: whole blocks.
    void UploadTexture(uint32_t tex, uint32_t level, uint32_t x, uint32_t y, uint32_t layer, uint32_t w, uint32_t h, uint32_t layers,
                       Format dataFormat, const void* data, size_t bytes);
    void GenerateMipmaps(uint32_t tex);
    // RGBA8 / float pixels of a level back on the CPU (waits for the GPU): rows bottom first, as GL
    bool ReadTexture(uint32_t tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Format outFormat, void* out, size_t bytes);
    // glCopyImageSubData: a region of one texture into another of the same format (depth too)
    void CopyTexture(uint32_t src, uint32_t srcLevel, uint32_t srcLayer, uint32_t dst, uint32_t dstLevel, uint32_t dstLayer,
                     uint32_t w, uint32_t h, uint32_t layers = 1);

    // ---- buffers ----
    enum BufferUse : uint32_t { BufferVertex = 1, BufferIndex = 2, BufferStorage = 4, BufferUniform = 8, BufferIndirect = 16 };
    uint32_t CreateBuffer(size_t bytes, const void* data = nullptr, uint32_t uses = BufferVertex | BufferIndex | BufferStorage | BufferUniform | BufferIndirect);
    void DeleteBuffer(uint32_t buf);
    void BufferData(uint32_t buf, size_t bytes, const void* data);  // new size (contents lost unless data)
    void BufferSubData(uint32_t buf, size_t offset, size_t bytes, const void* data);
    size_t BufferSize(uint32_t buf);
    bool ReadBuffer(uint32_t buf, size_t offset, size_t bytes, void* out);   // waits for the GPU
    void CopyBuffer(uint32_t src, size_t srcOffset, uint32_t dst, size_t dstOffset, size_t bytes);
    // A buffer the CPU reads without waiting: persistently mapped, the target of CopyBuffer. What a copy wrote is there
    // once the GPU has done it (read a few frames later; Vulkan: more than its 2 frames in flight). Not on the web (0).
    uint32_t CreateReadbackBuffer(size_t bytes);
    // A region of a texture level into a buffer (a read-back buffer: read a few frames later, no wait), packed rows as
    // `dataFormat` (the texture's own; GL: glGetTextureSubImage into a pixel-pack buffer). Not on the web
    void CopyTextureToBuffer(uint32_t tex, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Format dataFormat,
                             uint32_t buf, size_t offset);
    const void* MappedBuffer(uint32_t buf);                             // its contents (null: not a read-back buffer)

    // ---- vertex arrays ----
    enum class AttribType : uint8_t { Float, Float2, Float3, Float4, Int4, UByte4Norm };
    uint32_t CreateVertexArray();
    void DeleteVertexArray(uint32_t vao);
    void VertexArrayBuffer(uint32_t vao, uint32_t binding, uint32_t buf, uint32_t stride, size_t offset = 0);
    void VertexArrayAttrib(uint32_t vao, uint32_t location, uint32_t binding, AttribType type, uint32_t offset);
    void VertexArrayIndexBuffer(uint32_t vao, uint32_t buf);
    void BindVertexArray(uint32_t vao);
    // The value of an attribute no buffer feeds (GL's generic attribute): vertex colour white, bone indices 0, terrain morph
    void VertexAttrib(uint32_t location, const glm::vec4& v);
    void VertexAttribI(uint32_t location, const glm::ivec4& v);

    // ---- framebuffers and passes ----
    enum : uint32_t { DepthAttachment = 100 };
    uint32_t CreateFramebuffer();
    void DeleteFramebuffer(uint32_t fb);
    // attachment 0..7 = colour, DepthAttachment; layer -1 = every layer (layered rendering) or a plain 2D texture
    void FramebufferTexture(uint32_t fb, uint32_t attachment, uint32_t tex, uint32_t level = 0, int layer = -1);
    void FramebufferDrawBuffers(uint32_t fb, uint32_t mask);        // which colour attachments draws write (bit i)
    // Helpers for the common case: a render target texture (one or more levels, clamped, linear or nearest, no mip filtering)
    // and a framebuffer of one colour texture and / or a depth texture
    uint32_t CreateRenderTexture(Format f, uint32_t w, uint32_t h, bool linear = true, uint32_t levels = 1);
    uint32_t CreateFramebufferWith(uint32_t color0, uint32_t depth = 0);
    void BindFramebuffer(uint32_t fb);                               // 0 = the window
    uint32_t BoundFramebuffer();
    void ClearColor(uint32_t attachment, const glm::vec4& c);        // of the bound framebuffer, within the scissor when it is on (as GL)
    void ClearColorInt(uint32_t attachment, const glm::ivec4& c);
    void ClearDepth(float depth);
    void Viewport(int x, int y, int w, int h);
    void GetViewport(int out[4]);                                    // x, y, w, h (to put back after a pass of its own)
    void Scissor(bool on, int x = 0, int y = 0, int w = 0, int h = 0);
    // glBlitNamedFramebuffer of colour attachment 0 (or depth when depth = true)
    void BlitFramebuffer(uint32_t src, uint32_t dst, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1, bool linear, bool depth = false);

    // ---- draw state (kept until changed, like GL) ----
    enum class Cull : uint8_t { None, Back, Front };
    enum class BlendFactor : uint8_t { Zero, One, SrcColor, OneMinusSrcColor, DstColor, OneMinusDstColor, SrcAlpha, OneMinusSrcAlpha, DstAlpha, OneMinusDstAlpha };
    enum class BlendOp : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
    struct BlendState {
        bool On = false;
        BlendFactor Src = BlendFactor::One, Dst = BlendFactor::Zero, SrcA = BlendFactor::One, DstA = BlendFactor::Zero;
        BlendOp Op = BlendOp::Add, OpA = BlendOp::Add;
    };
    void SetDepthTest(bool on);
    void SetDepthWrite(bool on);
    void SetDepthFunc(Compare c);
    void SetCull(Cull c);
    bool DepthWrite();
    Cull CullMode();
    void SetBlend(int attachment, const BlendState& b);              // attachment -1 = every one
    void SetColorMask(int attachment, bool r, bool g, bool b, bool a);
    void SetPolygonOffset(bool on, float factor = 0.0f, float units = 0.0f);
    void SetWireframe(bool on);
    void SetLineWidth(float w);

    // ---- resources bound by number ----
    void BindTexture(uint32_t unit, uint32_t tex);                   // 0 = none
    void BindSampler(uint32_t unit, const SamplerDesc* s);           // overrides the texture's sampling on that unit (nullptr = its own)
    void BindStorageBuffer(uint32_t binding, uint32_t buf, size_t offset = 0, size_t bytes = 0);
    // One level of a 2D texture as a compute shader's storage image (glBindImageTexture, read and write); 0 = none. Not on the web
    void BindImage(uint32_t unit, uint32_t tex, uint32_t level, Format f);
    void BindUniformBuffer(uint32_t binding, uint32_t buf, size_t offset = 0, size_t bytes = 0);

    // ---- programs ----
    // GLSL sources (includes resolved, injections made: Renderer/Shader.cpp). Compute: only `compute` set.
    struct ProgramSource { std::string Vertex, Fragment, Compute, VertexPath, FragmentPath, ComputePath; };
    uint32_t CreateProgram(const ProgramSource& src, std::string& error);   // 0 + error on failure
    void DeleteProgram(uint32_t program);
    void UseProgram(uint32_t program);
    uint32_t CurrentProgram();
    // Uniforms by name ("u_Bones", "u_Splits[2]"). False = the program has no such uniform.
    enum class UniformType : uint8_t { Int, Float, Vec2, Vec3, Vec4, IVec4, Mat4 };
    bool HasUniform(uint32_t program, const std::string& name);
    bool SetUniform(uint32_t program, const std::string& name, UniformType type, const void* data, uint32_t count = 1);

    // ---- drawing ----
    enum class Primitive : uint8_t { Triangles, TriangleStrip, Lines, LineStrip, Points };
    void DrawArrays(Primitive p, uint32_t first, uint32_t count, uint32_t instances = 1);
    void DrawElements(Primitive p, uint32_t count, uint32_t firstIndex = 0, uint32_t instances = 1, int baseVertex = 0, uint32_t baseInstance = 0);
    void DrawElementsIndirect(Primitive p, uint32_t buffer, size_t offset, uint32_t drawCount = 1, uint32_t stride = 20);
    void DrawArraysIndirect(Primitive p, uint32_t buffer, size_t offset);
    void Dispatch(uint32_t x, uint32_t y, uint32_t z);
    void ComputeBarrier();                                           // compute writes visible to what follows

    // ---- frame statistics (the backend's own) ----
    struct Stats { uint32_t Draws = 0, Passes = 0, Pipelines = 0, DescriptorSets = 0, Uploads = 0; size_t UploadBytes = 0; };
    Stats LastFrameStats();

} // namespace Engine::Gfx
