#pragma once
// The Vulkan backend of the RHI (RHI/Gfx.h): the same calls, sent here by Gfx.cpp when Vulkan is active. Defaults of
// the declarations in Gfx.h aren't repeated: Gfx.cpp always passes every argument.
#include "RHI/Gfx.h"

struct GLFWwindow;

namespace Engine::Gfx::Vk {

    bool Init(GLFWwindow* window, bool vsync, std::string& error);
    void UploadTexture(uint32_t tex, uint32_t level, uint32_t x, uint32_t y, uint32_t layer, uint32_t w, uint32_t h, uint32_t layers,
                       Format dataFormat, const void* data, size_t bytes);
    void CopyTexture(uint32_t src, uint32_t srcLevel, uint32_t srcLayer, uint32_t dst, uint32_t dstLevel, uint32_t dstLayer,
                     uint32_t w, uint32_t h, uint32_t layers);
    void Shutdown();
    void SetVSync(bool on);
    void BeginFrame();
    void EndFrame();
    uint32_t CreateWindowTarget(GLFWwindow* window);
    void DestroyWindowTarget(uint32_t id);
    bool BeginWindowTarget(uint32_t id);
    void EndWindowTarget();
    void WaitIdle();
    std::string DeviceName();
    uint64_t FrameNumber();
    uint32_t CreateTexture(const TextureDesc& desc);
    void DeleteTexture(uint32_t tex);
    TextureDesc DescribeTexture(uint32_t tex);
    void SetSampler(uint32_t tex, const SamplerDesc& s);
    void GenerateMipmaps(uint32_t tex);
    bool ReadTexture(uint32_t tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Format outFormat, void* out, size_t bytes);
    uint32_t CreateBuffer(size_t bytes, const void* data, uint32_t uses);
    void DeleteBuffer(uint32_t buf);
    void BufferData(uint32_t buf, size_t bytes, const void* data);
    void BufferSubData(uint32_t buf, size_t offset, size_t bytes, const void* data);
    size_t BufferSize(uint32_t buf);
    bool ReadBuffer(uint32_t buf, size_t offset, size_t bytes, void* out);
    void CopyBuffer(uint32_t src, size_t srcOffset, uint32_t dst, size_t dstOffset, size_t bytes);
    uint32_t CreateReadbackBuffer(size_t bytes);
    const void* MappedBuffer(uint32_t buf);
    uint32_t CreateVertexArray();
    void DeleteVertexArray(uint32_t vao);
    void VertexArrayBuffer(uint32_t vao, uint32_t binding, uint32_t buf, uint32_t stride, size_t offset);
    void VertexArrayAttrib(uint32_t vao, uint32_t location, uint32_t binding, AttribType type, uint32_t offset);
    void VertexArrayIndexBuffer(uint32_t vao, uint32_t buf);
    void BindVertexArray(uint32_t vao);
    void VertexAttrib(uint32_t location, const glm::vec4& v);
    void VertexAttribI(uint32_t location, const glm::ivec4& v);
    uint32_t CreateFramebuffer();
    void DeleteFramebuffer(uint32_t fb);
    void FramebufferTexture(uint32_t fb, uint32_t attachment, uint32_t tex, uint32_t level, int layer);
    void FramebufferDrawBuffers(uint32_t fb, uint32_t mask);
    void BindFramebuffer(uint32_t fb);
    uint32_t BoundFramebuffer();
    void ClearColor(uint32_t attachment, const glm::vec4& c);
    void ClearColorInt(uint32_t attachment, const glm::ivec4& c);
    void ClearDepth(float depth);
    void Viewport(int x, int y, int w, int h);
    void GetViewport(int out[4]);
    void Scissor(bool on, int x, int y, int w, int h);
    void BlitFramebuffer(uint32_t src, uint32_t dst, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1, bool linear, bool depth);
    void SetDepthTest(bool on);
    void SetDepthWrite(bool on);
    void SetDepthFunc(Compare c);
    void SetCull(Cull c);
    bool DepthWrite();
    Cull CullMode();
    void SetBlend(int attachment, const BlendState& b);
    void SetColorMask(int attachment, bool r, bool g, bool b, bool a);
    void SetPolygonOffset(bool on, float factor, float units);
    void SetWireframe(bool on);
    void SetLineWidth(float w);
    void BindTexture(uint32_t unit, uint32_t tex);
    void BindImage(uint32_t unit, uint32_t tex, uint32_t level, Format f);
    void CopyTextureToBuffer(uint32_t tex, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Format dataFormat,
                             uint32_t buf, size_t offset);
    void BindSampler(uint32_t unit, const SamplerDesc* s);
    void BindStorageBuffer(uint32_t binding, uint32_t buf, size_t offset, size_t bytes);
    void BindUniformBuffer(uint32_t binding, uint32_t buf, size_t offset, size_t bytes);
    uint32_t CreateProgram(const ProgramSource& src, std::string& error);
    void DeleteProgram(uint32_t program);
    void UseProgram(uint32_t program);
    uint32_t CurrentProgram();
    bool HasUniform(uint32_t program, const std::string& name);
    bool SetUniform(uint32_t program, const std::string& name, UniformType type, const void* data, uint32_t count);
    void DrawArrays(Primitive p, uint32_t first, uint32_t count, uint32_t instances);
    void DrawElements(Primitive p, uint32_t count, uint32_t firstIndex, uint32_t instances, int baseVertex, uint32_t baseInstance);
    void DrawElementsIndirect(Primitive p, uint32_t buffer, size_t offset, uint32_t drawCount, uint32_t stride);
    void DrawArraysIndirect(Primitive p, uint32_t buffer, size_t offset);
    void Dispatch(uint32_t x, uint32_t y, uint32_t z);
    void ComputeBarrier();
    Stats LastFrameStats();

} // namespace Engine::Gfx::Vk
