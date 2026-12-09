#include "Renderer/Buffer.h"
#include "RHI/Gfx.h"

namespace Engine {

    VertexBuffer::VertexBuffer(const float* data, uint32_t sizeBytes) {
        m_ID = Gfx::CreateBuffer(sizeBytes, data, Gfx::BufferVertex | Gfx::BufferStorage);   // vertex data (and read by compute)
    }

    void VertexBuffer::SetData(const void* data, uint32_t sizeBytes, uint32_t offset) {
        Gfx::BufferSubData(m_ID, offset, sizeBytes, data);
    }

    VertexBuffer::~VertexBuffer() {
        Gfx::DeleteBuffer(m_ID);
    }

    IndexBuffer::IndexBuffer(const uint32_t* indices, uint32_t count) : m_Count(count) {
        m_ID = Gfx::CreateBuffer(size_t(count) * sizeof(uint32_t), indices, Gfx::BufferIndex);
    }

    IndexBuffer::~IndexBuffer() {
        Gfx::DeleteBuffer(m_ID);
    }

} // namespace Engine
