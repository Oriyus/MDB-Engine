// The RHI's front: picks the backend and sends each call to it. The OpenGL backend is written out here (thin: the GL 4.5
// DSA calls the engine made before the RHI); Vulkan's is in RHI/Vulkan (namespace Gfx::Vk).
#include "RHI/Gfx.h"
#include "Core/Log.h"
#include <glad/glad.h>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#if MDB_VULKAN
#include "RHI/Vulkan/VkBackend.h"
#define MDB_VK(call) do { if (IsVulkan()) { return Vk::call; } } while (0)
#else
#define MDB_VK(call) do {} while (0)
#endif

namespace Engine::Gfx {

    static Backend g_Backend = Backend::OpenGL;
    Backend Active() { return g_Backend; }
    void SetBackend(Backend b) { g_Backend = b; }
    const char* BackendName(Backend b) { return b == Backend::Vulkan ? "Vulkan" : "OpenGL"; }
    bool VulkanBuilt() {
#if MDB_VULKAN
        return true;
#else
        return false;
#endif
    }

    Backend ChooseBackend(int argc, char** argv, Backend fallback) {
        Backend b = fallback;
        bool asked = false;
        if (const char* env = std::getenv("MDB_RENDERER")) {
            if (!std::strcmp(env, "vulkan")) { b = Backend::Vulkan; asked = true; }
            else if (!std::strcmp(env, "opengl")) b = Backend::OpenGL;
        }
        for (int i = 1; i < argc; i++) {
            if (!std::strcmp(argv[i], "--vulkan")) { b = Backend::Vulkan; asked = true; }
            else if (!std::strcmp(argv[i], "--opengl")) b = Backend::OpenGL;
        }
        if (b == Backend::Vulkan && !VulkanBuilt()) {
            if (asked) ENGINE_WARN("Vulkan was asked for, but this build has no Vulkan backend: OpenGL");
            b = Backend::OpenGL;
        }
        return b;
    }

    // ---- device ----
    bool InitVulkan(GLFWwindow* window, bool vsync, std::string& error) {
#if MDB_VULKAN
        return Vk::Init(window, vsync, error);
#else
        (void)window; (void)vsync; error = "not built with Vulkan"; return false;
#endif
    }
    void Shutdown() { MDB_VK(Shutdown()); }
    void SetVSync(bool on) { MDB_VK(SetVSync(on)); (void)on; }
    void BeginFrame() { MDB_VK(BeginFrame()); }
    void EndFrame() { MDB_VK(EndFrame()); }
    uint32_t CreateWindowTarget(void* w) { MDB_VK(CreateWindowTarget((GLFWwindow*)w)); (void)w; return 0; }
    void DestroyWindowTarget(uint32_t id) { MDB_VK(DestroyWindowTarget(id)); (void)id; }
    bool BeginWindowTarget(uint32_t id) { MDB_VK(BeginWindowTarget(id)); (void)id; return false; }
    void EndWindowTarget() { MDB_VK(EndWindowTarget()); }
    void WaitIdle() { MDB_VK(WaitIdle()); glFinish(); }
    std::string DeviceName() {
        MDB_VK(DeviceName());
        const char* r = (const char*)glGetString(GL_RENDERER);
        return r ? r : "";
    }
    static uint64_t g_GLFrame = 0;
    uint64_t FrameNumber() { MDB_VK(FrameNumber()); return g_GLFrame; }

    // ---- formats ----
    bool IsDepth(Format f) { return f == Format::Depth16 || f == Format::Depth24S8 || f == Format::Depth32F; }
    bool IsCompressed(Format f) { return f == Format::BC7 || f == Format::BC7_SRGB || f == Format::BC5; }
    bool IsInteger(Format f) { return f == Format::R32I || f == Format::R32UI || f == Format::RGBA32UI; }
    uint32_t BytesPerPixel(Format f) {
        switch (f) {
        case Format::R8: return 1;
        case Format::RG8: case Format::R16F: case Format::Depth16: return 2;
        case Format::RGB8: return 3;
        case Format::RGBA8: case Format::SRGBA8: case Format::RG16F: case Format::R32F: case Format::R32I: case Format::R32UI:
        case Format::Depth24S8: case Format::Depth32F: return 4;
        case Format::RGBA16F: case Format::RG32F: return 8;
        case Format::RGB32F: return 12;
        case Format::RGBA32F: case Format::RGBA32UI: return 16;
        default: return 0;
        }
    }

    // ---- the OpenGL backend ----
    static GLenum GLInternal(Format f) {
        switch (f) {
        case Format::R8: return GL_R8; case Format::RG8: return GL_RG8; case Format::RGBA8: return GL_RGBA8;
        case Format::SRGBA8: return GL_SRGB8_ALPHA8; case Format::R16F: return GL_R16F; case Format::RG16F: return GL_RG16F;
        case Format::RGBA16F: return GL_RGBA16F; case Format::R32F: return GL_R32F; case Format::RG32F: return GL_RG32F;
        case Format::RGBA32F: return GL_RGBA32F; case Format::R32I: return GL_R32I; case Format::R32UI: return GL_R32UI;
        case Format::RGBA32UI: return GL_RGBA32UI; case Format::Depth16: return GL_DEPTH_COMPONENT16;
        case Format::Depth24S8: return GL_DEPTH24_STENCIL8; case Format::Depth32F: return GL_DEPTH_COMPONENT32F;
        case Format::BC7: return 0x8E8C; case Format::BC7_SRGB: return 0x8E8D; case Format::BC5: return 0x8DBD;
        case Format::RGB8: return GL_RGB8; case Format::RGB32F: return GL_RGB32F;
        default: return GL_RGBA8;
        }
    }
    static void GLData(Format f, GLenum& format, GLenum& type) {
        switch (f) {
        case Format::R8: format = GL_RED; type = GL_UNSIGNED_BYTE; return;
        case Format::RG8: format = GL_RG; type = GL_UNSIGNED_BYTE; return;
        case Format::RGB8: format = GL_RGB; type = GL_UNSIGNED_BYTE; return;
        // 16F data = half floats (as Vulkan takes them: the same bytes), 32F = floats
        case Format::R16F: format = GL_RED; type = GL_HALF_FLOAT; return;
        case Format::R32F: format = GL_RED; type = GL_FLOAT; return;
        case Format::RG16F: format = GL_RG; type = GL_HALF_FLOAT; return;
        case Format::RG32F: format = GL_RG; type = GL_FLOAT; return;
        case Format::RGB32F: format = GL_RGB; type = GL_FLOAT; return;
        case Format::RGBA16F: format = GL_RGBA; type = GL_HALF_FLOAT; return;
        case Format::RGBA32F: format = GL_RGBA; type = GL_FLOAT; return;
        case Format::R32I: format = GL_RED_INTEGER; type = GL_INT; return;
        case Format::R32UI: format = GL_RED_INTEGER; type = GL_UNSIGNED_INT; return;
        case Format::RGBA32UI: format = GL_RGBA_INTEGER; type = GL_UNSIGNED_INT; return;
        case Format::Depth16: case Format::Depth32F: format = GL_DEPTH_COMPONENT; type = GL_FLOAT; return;
        case Format::Depth24S8: format = GL_DEPTH_STENCIL; type = GL_UNSIGNED_INT_24_8; return;
        default: format = GL_RGBA; type = GL_UNSIGNED_BYTE; return;
        }
    }
    static GLenum GLTarget(TextureType t) {
        switch (t) {
        case TextureType::Tex2DArray: return GL_TEXTURE_2D_ARRAY; case TextureType::Cube: return GL_TEXTURE_CUBE_MAP;
#ifdef GL_TEXTURE_CUBE_MAP_ARRAY
        case TextureType::CubeArray: return GL_TEXTURE_CUBE_MAP_ARRAY;
#endif
        case TextureType::Tex3D: return GL_TEXTURE_3D;
        default: return GL_TEXTURE_2D;
        }
    }
    static GLenum GLCompare(Compare c) {
        static const GLenum k[] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
        return k[(int)c];
    }
    static GLenum GLWrap(Wrap w) {
        switch (w) { case Wrap::Clamp: return GL_CLAMP_TO_EDGE; case Wrap::Border: return GL_CLAMP_TO_BORDER; case Wrap::Mirror: return GL_MIRRORED_REPEAT; default: return GL_REPEAT; }
    }
    static std::unordered_map<uint32_t, TextureDesc> g_GLTextures;   // what each texture was made as (DescribeTexture)

    uint32_t CreateTexture(const TextureDesc& d) {
        MDB_VK(CreateTexture(d));
        GLuint id = 0;
        glCreateTextures(GLTarget(d.Type), 1, &id);
        const GLenum f = GLInternal(d.Fmt);
        if (d.Type == TextureType::Tex2D || d.Type == TextureType::Cube) glTextureStorage2D(id, (GLsizei)d.Levels, f, (GLsizei)d.Width, (GLsizei)d.Height);
        else glTextureStorage3D(id, (GLsizei)d.Levels, f, (GLsizei)d.Width, (GLsizei)d.Height, (GLsizei)d.Layers);
        g_GLTextures[id] = d;
        return id;
    }
    void DeleteTexture(uint32_t tex) {
        MDB_VK(DeleteTexture(tex));
        if (!tex) return;
        g_GLTextures.erase(tex);
        glDeleteTextures(1, &tex);
    }
    TextureDesc DescribeTexture(uint32_t tex) {
        MDB_VK(DescribeTexture(tex));
        auto it = g_GLTextures.find(tex);
        return it == g_GLTextures.end() ? TextureDesc{} : it->second;
    }
    void SetSampler(uint32_t tex, const SamplerDesc& s) {
        MDB_VK(SetSampler(tex, s));
        GLenum min = s.Min == Filter::Linear ? GL_LINEAR : GL_NEAREST;
        if (s.Mipmaps) {
            if (s.Min == Filter::Linear) min = s.Mip == Filter::Linear ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST;
            else min = s.Mip == Filter::Linear ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST;
        }
        glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, (GLint)min);
        glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, s.Mag == Filter::Linear ? GL_LINEAR : GL_NEAREST);
        glTextureParameteri(tex, GL_TEXTURE_WRAP_S, (GLint)GLWrap(s.U));
        glTextureParameteri(tex, GL_TEXTURE_WRAP_T, (GLint)GLWrap(s.V));
        glTextureParameteri(tex, GL_TEXTURE_WRAP_R, (GLint)GLWrap(s.W));
        if (s.U == Wrap::Border || s.V == Wrap::Border || s.W == Wrap::Border) glTextureParameterfv(tex, GL_TEXTURE_BORDER_COLOR, &s.Border.x);
        if (s.CompareOn) {
            glTextureParameteri(tex, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
            glTextureParameteri(tex, GL_TEXTURE_COMPARE_FUNC, (GLint)GLCompare(s.CompareOp));
        }
        else glTextureParameteri(tex, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        if (s.Anisotropy > 1.0f) glTextureParameterf(tex, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, s.Anisotropy);
#ifndef __EMSCRIPTEN__                                 // (no LOD bias parameter in WebGL2)
        if (s.LodBias != 0.0f) glTextureParameterf(tex, GL_TEXTURE_LOD_BIAS, s.LodBias);
#endif
        if (s.MinLod != -1000.0f) glTextureParameterf(tex, GL_TEXTURE_MIN_LOD, s.MinLod);
        if (s.MaxLod != 1000.0f) glTextureParameterf(tex, GL_TEXTURE_MAX_LOD, s.MaxLod);
    }
    void UploadTexture(uint32_t tex, uint32_t level, uint32_t x, uint32_t y, uint32_t layer, uint32_t w, uint32_t h, uint32_t layers,
                       Format dataFormat, const void* data, size_t bytes) {
        MDB_VK(UploadTexture(tex, level, x, y, layer, w, h, layers, dataFormat, data, bytes));
        const TextureDesc d = DescribeTexture(tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (IsCompressed(dataFormat)) {
            if (d.Type == TextureType::Tex2D) glCompressedTextureSubImage2D(tex, (GLint)level, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, GLInternal(dataFormat), (GLsizei)bytes, data);
#ifndef __EMSCRIPTEN__                             // (the web shim has 2D compressed uploads only)
            else glCompressedTextureSubImage3D(tex, (GLint)level, (GLint)x, (GLint)y, (GLint)layer, (GLsizei)w, (GLsizei)h, (GLsizei)layers, GLInternal(dataFormat), (GLsizei)bytes, data);
#endif
        }
        else {
            GLenum format, type;
            GLData(dataFormat, format, type);
            if (d.Type == TextureType::Tex2D) glTextureSubImage2D(tex, (GLint)level, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, format, type, data);
            else glTextureSubImage3D(tex, (GLint)level, (GLint)x, (GLint)y, (GLint)layer, (GLsizei)w, (GLsizei)h, (GLsizei)layers, format, type, data);
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }
    void GenerateMipmaps(uint32_t tex) { MDB_VK(GenerateMipmaps(tex)); glGenerateTextureMipmap(tex); }
    bool ReadTexture(uint32_t tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Format outFormat, void* out, size_t bytes) {
        MDB_VK(ReadTexture(tex, level, layer, x, y, w, h, outFormat, out, bytes));
#ifdef __EMSCRIPTEN__                                  // (no texture read-back in WebGL2: callers read framebuffers there)
        (void)tex; (void)level; (void)layer; (void)x; (void)y; (void)w; (void)h; (void)outFormat; (void)out; (void)bytes;
        return false;
#else
        GLenum format, type;
        GLData(outFormat, format, type);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTextureSubImage(tex, (GLint)level, (GLint)x, (GLint)y, (GLint)layer, (GLsizei)w, (GLsizei)h, 1, format, type, (GLsizei)bytes, out);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        return true;
#endif
    }
    void CopyTexture(uint32_t src, uint32_t srcLevel, uint32_t srcLayer, uint32_t dst, uint32_t dstLevel, uint32_t dstLayer, uint32_t w, uint32_t h, uint32_t layers) {
        MDB_VK(CopyTexture(src, srcLevel, srcLayer, dst, dstLevel, dstLayer, w, h, layers));
        const TextureDesc s = DescribeTexture(src), d = DescribeTexture(dst);
        glCopyImageSubData(src, GLTarget(s.Type), (GLint)srcLevel, 0, 0, (GLint)srcLayer, dst, GLTarget(d.Type), (GLint)dstLevel, 0, 0, (GLint)dstLayer,
                           (GLsizei)w, (GLsizei)h, (GLsizei)layers);
    }

    // ---- buffers ----
    static std::unordered_map<uint32_t, size_t> g_GLBufferSize;
    uint32_t CreateBuffer(size_t bytes, const void* data, uint32_t uses) {
        MDB_VK(CreateBuffer(bytes, data, uses));
        GLuint id = 0;
        glCreateBuffers(1, &id);
#ifdef __EMSCRIPTEN__
        if (uses & BufferVertex) mdbgl_MarkBuffer(id, GL_ARRAY_BUFFER);
        else if (uses & BufferIndex) mdbgl_MarkBuffer(id, GL_ELEMENT_ARRAY_BUFFER);
#else
        (void)uses;
#endif
        if (bytes) glNamedBufferData(id, (GLsizeiptr)bytes, data, GL_DYNAMIC_DRAW);
        g_GLBufferSize[id] = bytes;
        return id;
    }
    static std::unordered_map<uint32_t, void*> g_GLMapped;   // read-back buffers' persistent mappings
    void DeleteBuffer(uint32_t buf) {
        MDB_VK(DeleteBuffer(buf));
        if (!buf) return;
        g_GLBufferSize.erase(buf);
#ifndef __EMSCRIPTEN__
        if (g_GLMapped.erase(buf)) glUnmapNamedBuffer(buf);
#endif
        glDeleteBuffers(1, &buf);
    }
    void BufferData(uint32_t buf, size_t bytes, const void* data) { MDB_VK(BufferData(buf, bytes, data)); glNamedBufferData(buf, (GLsizeiptr)bytes, data, GL_DYNAMIC_DRAW); g_GLBufferSize[buf] = bytes; }
    void BufferSubData(uint32_t buf, size_t offset, size_t bytes, const void* data) { MDB_VK(BufferSubData(buf, offset, bytes, data)); if (bytes) glNamedBufferSubData(buf, (GLintptr)offset, (GLsizeiptr)bytes, data); }
    void CopyBuffer(uint32_t src, size_t srcOffset, uint32_t dst, size_t dstOffset, size_t bytes) {
        MDB_VK(CopyBuffer(src, srcOffset, dst, dstOffset, bytes));
        if (bytes) glCopyNamedBufferSubData(src, dst, (GLintptr)srcOffset, (GLintptr)dstOffset, (GLsizeiptr)bytes);
    }
    void CopyTextureToBuffer(uint32_t tex, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Format dataFormat,
                             uint32_t buf, size_t offset) {
        MDB_VK(CopyTextureToBuffer(tex, level, x, y, w, h, dataFormat, buf, offset));
#ifndef __EMSCRIPTEN__
        GLenum format = 0, type = 0;
        GLData(dataFormat, format, type);
        const size_t bytes = size_t(w) * h * BytesPerPixel(dataFormat);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, buf);
        glGetTextureSubImage(tex, (GLint)level, (GLint)x, (GLint)y, 0, (GLsizei)w, (GLsizei)h, 1, format, type, (GLsizei)bytes,
                             (void*)(intptr_t)offset);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
#else
        (void)tex; (void)level; (void)x; (void)y; (void)w; (void)h; (void)dataFormat; (void)buf; (void)offset;
#endif
    }
    uint32_t CreateReadbackBuffer(size_t bytes) {
        MDB_VK(CreateReadbackBuffer(bytes));
#ifdef __EMSCRIPTEN__
        (void)bytes;
        return 0;
#else
        GLuint id = 0;
        glCreateBuffers(1, &id);
        const GLbitfield f = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        glNamedBufferStorage(id, (GLsizeiptr)bytes, nullptr, f | GL_CLIENT_STORAGE_BIT);
        g_GLMapped[id] = glMapNamedBufferRange(id, 0, (GLsizeiptr)bytes, f);
        g_GLBufferSize[id] = bytes;
        return id;
#endif
    }
    const void* MappedBuffer(uint32_t buf) {
        MDB_VK(MappedBuffer(buf));
        auto it = g_GLMapped.find(buf);
        return it == g_GLMapped.end() ? nullptr : it->second;
    }
    size_t BufferSize(uint32_t buf) { MDB_VK(BufferSize(buf)); auto it = g_GLBufferSize.find(buf); return it == g_GLBufferSize.end() ? 0 : it->second; }
    bool ReadBuffer(uint32_t buf, size_t offset, size_t bytes, void* out) {
        MDB_VK(ReadBuffer(buf, offset, bytes, out));
#ifdef __EMSCRIPTEN__
        (void)buf; (void)offset; (void)bytes; (void)out;
        return false;
#else
        glGetNamedBufferSubData(buf, (GLintptr)offset, (GLsizeiptr)bytes, out);
        return true;
#endif
    }

    // ---- vertex arrays ----
    uint32_t CreateVertexArray() { MDB_VK(CreateVertexArray()); GLuint id = 0; glCreateVertexArrays(1, &id); return id; }
    void DeleteVertexArray(uint32_t vao) { MDB_VK(DeleteVertexArray(vao)); if (vao) glDeleteVertexArrays(1, &vao); }
    void VertexArrayBuffer(uint32_t vao, uint32_t binding, uint32_t buf, uint32_t stride, size_t offset) {
        MDB_VK(VertexArrayBuffer(vao, binding, buf, stride, offset));
        glVertexArrayVertexBuffer(vao, binding, buf, (GLintptr)offset, (GLsizei)stride);
    }
    void VertexArrayAttrib(uint32_t vao, uint32_t at, uint32_t binding, AttribType type, uint32_t offset) {
        MDB_VK(VertexArrayAttrib(vao, at, binding, type, offset));
        glEnableVertexArrayAttrib(vao, at);
        switch (type) {
        case AttribType::Int4: glVertexArrayAttribIFormat(vao, at, 4, GL_INT, offset); break;
        case AttribType::UByte4Norm: glVertexArrayAttribFormat(vao, at, 4, GL_UNSIGNED_BYTE, GL_TRUE, offset); break;
        default: glVertexArrayAttribFormat(vao, at, (GLint)type + 1, GL_FLOAT, GL_FALSE, offset); break;
        }
        glVertexArrayAttribBinding(vao, at, binding);
    }
    void VertexArrayIndexBuffer(uint32_t vao, uint32_t buf) { MDB_VK(VertexArrayIndexBuffer(vao, buf)); glVertexArrayElementBuffer(vao, buf); }
    void BindVertexArray(uint32_t vao) { MDB_VK(BindVertexArray(vao)); glBindVertexArray(vao); }
    void VertexAttrib(uint32_t location, const glm::vec4& v) { MDB_VK(VertexAttrib(location, v)); glVertexAttrib4f(location, v.x, v.y, v.z, v.w); }
    void VertexAttribI(uint32_t location, const glm::ivec4& v) { MDB_VK(VertexAttribI(location, v)); glVertexAttribI4i(location, v.x, v.y, v.z, v.w); }

    // ---- framebuffers ----
    static uint32_t g_GLBoundFB = 0;
    uint32_t CreateFramebuffer() { MDB_VK(CreateFramebuffer()); GLuint id = 0; glCreateFramebuffers(1, &id); return id; }
    void DeleteFramebuffer(uint32_t fb) { MDB_VK(DeleteFramebuffer(fb)); if (fb) glDeleteFramebuffers(1, &fb); }
    void FramebufferTexture(uint32_t fb, uint32_t attachment, uint32_t tex, uint32_t level, int layer) {
        MDB_VK(FramebufferTexture(fb, attachment, tex, level, layer));
        GLenum at = GL_COLOR_ATTACHMENT0 + attachment;
        if (attachment == DepthAttachment) at = DescribeTexture(tex).Fmt == Format::Depth24S8 ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
        if (layer < 0) glNamedFramebufferTexture(fb, at, tex, (GLint)level);
        else glNamedFramebufferTextureLayer(fb, at, tex, (GLint)level, layer);
    }
    void FramebufferDrawBuffers(uint32_t fb, uint32_t mask) {
        MDB_VK(FramebufferDrawBuffers(fb, mask));
        GLenum bufs[8]; int n = 0, last = -1;
        for (int i = 0; i < 8; i++) if (mask & (1u << i)) last = i;
        for (int i = 0; i <= last; i++) bufs[n++] = (mask & (1u << i)) ? GL_COLOR_ATTACHMENT0 + i : GL_NONE;
        if (n == 0) glNamedFramebufferDrawBuffer(fb, GL_NONE);
        else glNamedFramebufferDrawBuffers(fb, n, bufs);
    }
    void BindFramebuffer(uint32_t fb) { MDB_VK(BindFramebuffer(fb)); glBindFramebuffer(GL_FRAMEBUFFER, fb); g_GLBoundFB = fb; }
    uint32_t BoundFramebuffer() { MDB_VK(BoundFramebuffer()); return g_GLBoundFB; }
    void ClearColor(uint32_t attachment, const glm::vec4& c) { MDB_VK(ClearColor(attachment, c)); glClearNamedFramebufferfv(g_GLBoundFB, GL_COLOR, (GLint)attachment, &c.x); }
    void ClearColorInt(uint32_t attachment, const glm::ivec4& c) { MDB_VK(ClearColorInt(attachment, c)); glClearNamedFramebufferiv(g_GLBoundFB, GL_COLOR, (GLint)attachment, &c.x); }
    void ClearDepth(float depth) {
        MDB_VK(ClearDepth(depth));
        GLboolean mask = GL_TRUE; glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
        glDepthMask(GL_TRUE);
        glClearNamedFramebufferfv(g_GLBoundFB, GL_DEPTH, 0, &depth);
        glDepthMask(mask);
    }
    void Viewport(int x, int y, int w, int h) { MDB_VK(Viewport(x, y, w, h)); glViewport(x, y, w, h); }
    void GetViewport(int out[4]) { MDB_VK(GetViewport(out)); glGetIntegerv(GL_VIEWPORT, out); }
    void Scissor(bool on, int x, int y, int w, int h) {
        MDB_VK(Scissor(on, x, y, w, h));
        if (on) { glEnable(GL_SCISSOR_TEST); glScissor(x, y, w, h); } else glDisable(GL_SCISSOR_TEST);
    }
    void BlitFramebuffer(uint32_t src, uint32_t dst, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1, bool linear, bool depth) {
        MDB_VK(BlitFramebuffer(src, dst, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, linear, depth));
        glBlitNamedFramebuffer(src, dst, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT, linear ? GL_LINEAR : GL_NEAREST);
    }

    // ---- state ----
    static bool g_GLDepthWrite = true;
    static Cull g_GLCull = Cull::Back;
    void SetDepthTest(bool on) { MDB_VK(SetDepthTest(on)); if (on) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST); }
    void SetDepthWrite(bool on) { MDB_VK(SetDepthWrite(on)); g_GLDepthWrite = on; glDepthMask(on ? GL_TRUE : GL_FALSE); }
    bool DepthWrite() {   // (GL: asked, since code not ported yet sets it directly)
        MDB_VK(DepthWrite());
        GLboolean m = GL_TRUE; glGetBooleanv(GL_DEPTH_WRITEMASK, &m);
        return g_GLDepthWrite = m == GL_TRUE;
    }
    void SetDepthFunc(Compare c) { MDB_VK(SetDepthFunc(c)); glDepthFunc(GLCompare(c)); }
    void SetCull(Cull c) {
        MDB_VK(SetCull(c));
        g_GLCull = c;
        if (c == Cull::None) glDisable(GL_CULL_FACE);
        else { glEnable(GL_CULL_FACE); glCullFace(c == Cull::Back ? GL_BACK : GL_FRONT); }
    }
    Cull CullMode() {
        MDB_VK(CullMode());
        if (!glIsEnabled(GL_CULL_FACE)) return Cull::None;
        GLint m = GL_BACK; glGetIntegerv(GL_CULL_FACE_MODE, &m);
        return g_GLCull = m == GL_FRONT ? Cull::Front : Cull::Back;
    }
    static GLenum GLFactor(BlendFactor f) {
        static const GLenum k[] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
                                    GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
        return k[(int)f];
    }
    static GLenum GLOp(BlendOp o) {
        static const GLenum k[] = { GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX };
        return k[(int)o];
    }
    void SetBlend(int i, const BlendState& b) {
        MDB_VK(SetBlend(i, b));
#ifdef __EMSCRIPTEN__
        // WebGL2 + OES_draw_buffers_indexed: blending is on or off for every attachment, and only the plain factors per
        // attachment (the other attachments there are integer IDs or velocity, which the web never writes blended)
        if (b.On) glEnable(GL_BLEND); else if (i <= 0) glDisable(GL_BLEND);
        if (i <= 0) {
            glBlendFuncSeparate(GLFactor(b.Src), GLFactor(b.Dst), GLFactor(b.SrcA), GLFactor(b.DstA));
            glBlendEquationSeparate(GLOp(b.Op), GLOp(b.OpA));
        }
        else glBlendFunci((GLuint)i, GLFactor(b.Src), GLFactor(b.Dst));
#else
        if (i < 0) {
            if (b.On) glEnable(GL_BLEND); else glDisable(GL_BLEND);
            glBlendFuncSeparate(GLFactor(b.Src), GLFactor(b.Dst), GLFactor(b.SrcA), GLFactor(b.DstA));
            glBlendEquationSeparate(GLOp(b.Op), GLOp(b.OpA));
        }
        else {
            if (b.On) glEnablei(GL_BLEND, (GLuint)i); else glDisablei(GL_BLEND, (GLuint)i);
            glBlendFuncSeparatei((GLuint)i, GLFactor(b.Src), GLFactor(b.Dst), GLFactor(b.SrcA), GLFactor(b.DstA));
            glBlendEquationSeparatei((GLuint)i, GLOp(b.Op), GLOp(b.OpA));
        }
#endif
    }
    void SetColorMask(int i, bool r, bool g, bool b, bool a) {
        MDB_VK(SetColorMask(i, r, g, b, a));
        if (i < 0) glColorMask(r, g, b, a); else glColorMaski((GLuint)i, r, g, b, a);
    }
    void SetPolygonOffset(bool on, float factor, float units) {
        MDB_VK(SetPolygonOffset(on, factor, units));
        if (on) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(factor, units); } else glDisable(GL_POLYGON_OFFSET_FILL);
#ifndef __EMSCRIPTEN__                                 // (lines too, as on Vulkan: the wireframe's edges over their own faces)
        if (on) glEnable(GL_POLYGON_OFFSET_LINE); else glDisable(GL_POLYGON_OFFSET_LINE);
#endif
    }
    void SetWireframe(bool on) {
        MDB_VK(SetWireframe(on));
#ifndef __EMSCRIPTEN__
        glPolygonMode(GL_FRONT_AND_BACK, on ? GL_LINE : GL_FILL);
#else
        (void)on;
#endif
    }
    void SetLineWidth(float w) { MDB_VK(SetLineWidth(w)); glLineWidth(w); }

    // ---- bindings ----
    static GLuint g_GLSamplers[64] = {};
    void BindTexture(uint32_t unit, uint32_t tex) { MDB_VK(BindTexture(unit, tex)); glBindTextureUnit(unit, tex); }
    void BindImage(uint32_t unit, uint32_t tex, uint32_t level, Format f) {
        MDB_VK(BindImage(unit, tex, level, f));
#ifndef __EMSCRIPTEN__
        glBindImageTexture(unit, tex, (GLint)level, GL_FALSE, 0, GL_READ_WRITE, GLInternal(f));
#else
        (void)unit; (void)tex; (void)level; (void)f;
#endif
    }
    void BindSampler(uint32_t unit, const SamplerDesc* s) {
        MDB_VK(BindSampler(unit, s));
        if (unit >= 64) return;
        if (!s) { glBindSampler(unit, 0); return; }
        if (!g_GLSamplers[unit]) glCreateSamplers(1, &g_GLSamplers[unit]);
        const GLuint id = g_GLSamplers[unit];
        glSamplerParameteri(id, GL_TEXTURE_MIN_FILTER, s->Mipmaps ? (s->Min == Filter::Linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST) : (s->Min == Filter::Linear ? GL_LINEAR : GL_NEAREST));
        glSamplerParameteri(id, GL_TEXTURE_MAG_FILTER, s->Mag == Filter::Linear ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(id, GL_TEXTURE_WRAP_S, (GLint)GLWrap(s->U));
        glSamplerParameteri(id, GL_TEXTURE_WRAP_T, (GLint)GLWrap(s->V));
        glSamplerParameteri(id, GL_TEXTURE_COMPARE_MODE, s->CompareOn ? GL_COMPARE_REF_TO_TEXTURE : GL_NONE);
        glBindSampler(unit, id);
    }
    void BindStorageBuffer(uint32_t binding, uint32_t buf, size_t offset, size_t bytes) {
        MDB_VK(BindStorageBuffer(binding, buf, offset, bytes));
        if (bytes) glBindBufferRange(GL_SHADER_STORAGE_BUFFER, binding, buf, (GLintptr)offset, (GLsizeiptr)bytes);
        else glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, buf);
    }
    void BindUniformBuffer(uint32_t binding, uint32_t buf, size_t offset, size_t bytes) {
        MDB_VK(BindUniformBuffer(binding, buf, offset, bytes));
        if (bytes) glBindBufferRange(GL_UNIFORM_BUFFER, binding, buf, (GLintptr)offset, (GLsizeiptr)bytes);
        else glBindBufferBase(GL_UNIFORM_BUFFER, binding, buf);
    }

    // ---- programs: on OpenGL Renderer/Shader.cpp compiles and sets uniforms itself; these are Vulkan's ----
    uint32_t CreateProgram(const ProgramSource& src, std::string& error) { MDB_VK(CreateProgram(src, error)); (void)src; error = "OpenGL programs are made by Shader.cpp"; return 0; }
    void DeleteProgram(uint32_t program) { MDB_VK(DeleteProgram(program)); glDeleteProgram(program); }
    static uint32_t g_GLProgram = 0;
    void UseProgram(uint32_t program) { MDB_VK(UseProgram(program)); g_GLProgram = program; glUseProgram(program); }
    uint32_t CurrentProgram() { MDB_VK(CurrentProgram()); return g_GLProgram; }
    bool HasUniform(uint32_t program, const std::string& name) { MDB_VK(HasUniform(program, name)); return glGetUniformLocation(program, name.c_str()) >= 0; }
    bool SetUniform(uint32_t program, const std::string& name, UniformType type, const void* data, uint32_t count) {
        MDB_VK(SetUniform(program, name, type, data, count));
        (void)program; (void)name; (void)type; (void)data; (void)count;
        return false;   // OpenGL: Shader.cpp sets uniforms with glProgramUniform* by location
    }

    // ---- drawing ----
    static GLenum GLPrim(Primitive p) {
        switch (p) { case Primitive::TriangleStrip: return GL_TRIANGLE_STRIP; case Primitive::Lines: return GL_LINES; case Primitive::LineStrip: return GL_LINE_STRIP; case Primitive::Points: return GL_POINTS; default: return GL_TRIANGLES; }
    }
    void DrawArrays(Primitive p, uint32_t first, uint32_t count, uint32_t instances) {
        MDB_VK(DrawArrays(p, first, count, instances));
        if (instances == 1) glDrawArrays(GLPrim(p), (GLint)first, (GLsizei)count);
        else glDrawArraysInstanced(GLPrim(p), (GLint)first, (GLsizei)count, (GLsizei)instances);
    }
    void DrawElements(Primitive p, uint32_t count, uint32_t firstIndex, uint32_t instances, int baseVertex, uint32_t baseInstance) {
        MDB_VK(DrawElements(p, count, firstIndex, instances, baseVertex, baseInstance));
        const void* offset = (const void*)(uintptr_t)(size_t(firstIndex) * 4);
#ifndef __EMSCRIPTEN__
        if (baseVertex || baseInstance) { glDrawElementsInstancedBaseVertexBaseInstance(GLPrim(p), (GLsizei)count, GL_UNSIGNED_INT, offset, (GLsizei)instances, baseVertex, baseInstance); return; }
#endif
        if (instances == 1) glDrawElements(GLPrim(p), (GLsizei)count, GL_UNSIGNED_INT, offset);
        else glDrawElementsInstanced(GLPrim(p), (GLsizei)count, GL_UNSIGNED_INT, offset, (GLsizei)instances);
    }
    void DrawElementsIndirect(Primitive p, uint32_t buffer, size_t offset, uint32_t drawCount, uint32_t stride) {
        MDB_VK(DrawElementsIndirect(p, buffer, offset, drawCount, stride));
#ifdef __EMSCRIPTEN__                                  // (WebGL2: no indirect draws or compute; callers check first)
        (void)p; (void)buffer; (void)offset; (void)drawCount; (void)stride;
#else
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffer);
        if (drawCount > 1) { glMultiDrawElementsIndirect(GLPrim(p), GL_UNSIGNED_INT, (const void*)(uintptr_t)offset, (GLsizei)drawCount, (GLsizei)stride); return; }
        glDrawElementsIndirect(GLPrim(p), GL_UNSIGNED_INT, (const void*)(uintptr_t)offset);
#endif
    }
    void DrawArraysIndirect(Primitive p, uint32_t buffer, size_t offset) {
        MDB_VK(DrawArraysIndirect(p, buffer, offset));
#ifdef __EMSCRIPTEN__
        (void)p; (void)buffer; (void)offset;
#else
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffer);
        glDrawArraysIndirect(GLPrim(p), (const void*)(uintptr_t)offset);
#endif
    }
#ifdef __EMSCRIPTEN__
    void Dispatch(uint32_t, uint32_t, uint32_t) {}
    void ComputeBarrier() {}
#else
    void Dispatch(uint32_t x, uint32_t y, uint32_t z) { MDB_VK(Dispatch(x, y, z)); glDispatchCompute(x, y, z); }
    void ComputeBarrier() { MDB_VK(ComputeBarrier()); glMemoryBarrier(GL_ALL_BARRIER_BITS); }
#endif

    Stats LastFrameStats() { MDB_VK(LastFrameStats()); return {}; }

#ifndef __EMSCRIPTEN__
    // ---- GL stubs for the Vulkan backend ----
    // glad calls through function pointers; on Vulkan there is no GL context, so every pointer gets a stand-in. The
    // engine's unported GL calls then do nothing (each returns 0; on x64 the caller cleans up its own arguments, so one
    // function taking none fits every signature). A few that hand back data get real ones (strings, integers).
    static uint64_t StubZero() { return 0; }
    static const GLubyte* APIENTRY StubGetString(GLenum) { return (const GLubyte*)"4.5 (no context: Vulkan)"; }
    static void APIENTRY StubGetIntegerv(GLenum, GLint* v) { if (v) *v = 0; }
    static void APIENTRY StubGetFloatv(GLenum, GLfloat* v) { if (v) *v = 0.0f; }
    static void APIENTRY StubGetBooleanv(GLenum, GLboolean* v) { if (v) *v = 0; }
    static void APIENTRY StubGen(GLsizei n, GLuint* ids) { for (GLsizei i = 0; ids && i < n; i++) ids[i] = 0; }
    static void APIENTRY StubCreateTex(GLenum, GLsizei n, GLuint* ids) { for (GLsizei i = 0; ids && i < n; i++) ids[i] = 0; }
    static GLenum APIENTRY StubComplete(GLuint, GLenum) { return GL_FRAMEBUFFER_COMPLETE; }   // (no "incomplete" errors from unported passes)
    static void* StubLoader(const char* name) {
        if (!std::strcmp(name, "glGetString")) return (void*)&StubGetString;
        if (!std::strcmp(name, "glGetIntegerv")) return (void*)&StubGetIntegerv;
        if (!std::strcmp(name, "glGetFloatv")) return (void*)&StubGetFloatv;
        if (!std::strcmp(name, "glGetBooleanv")) return (void*)&StubGetBooleanv;
        if (!std::strcmp(name, "glCreateTextures")) return (void*)&StubCreateTex;
        if (!std::strcmp(name, "glCreateQueries")) return (void*)&StubCreateTex;   // (target, n, ids) too
        if (!std::strcmp(name, "glCheckNamedFramebufferStatus") || !std::strcmp(name, "glCheckFramebufferStatus")) return (void*)&StubComplete;
        if (!std::strncmp(name, "glCreate", 8) && std::strncmp(name, "glCreateShader", 14) && std::strcmp(name, "glCreateProgram")) return (void*)&StubGen;
        if (!std::strncmp(name, "glGen", 5) && std::strncmp(name, "glGenerate", 10)) return (void*)&StubGen;   // (not glGenerateMipmap)
        return (void*)&StubZero;
    }
    void InstallGLStubs() { gladLoadGLLoader((GLADloadproc)&StubLoader); }
#else
    void InstallGLStubs() {}
#endif

} // namespace Engine::Gfx

namespace Engine::Gfx {
    uint32_t CreateRenderTexture(Format f, uint32_t w, uint32_t h, bool linear, uint32_t levels) {
        TextureDesc d;
        d.Fmt = f;
        d.Width = w; d.Height = h;
        d.Levels = levels;
        const uint32_t tex = CreateTexture(d);
        SamplerDesc s;
        s.Min = s.Mag = linear ? Filter::Linear : Filter::Nearest;
        s.Mip = Filter::Nearest;
        s.Mipmaps = levels > 1;
        s.U = s.V = Wrap::Clamp;
        SetSampler(tex, s);
        return tex;
    }
    uint32_t CreateFramebufferWith(uint32_t color0, uint32_t depth) {
        const uint32_t fb = CreateFramebuffer();
        if (color0) FramebufferTexture(fb, 0, color0);
        if (depth) FramebufferTexture(fb, DepthAttachment, depth);
        FramebufferDrawBuffers(fb, color0 ? 1u : 0u);
        return fb;
    }
}
