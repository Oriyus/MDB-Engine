#include "Renderer/VertexArray.h"
#include "Core/Log.h"
#include "RHI/Gfx.h"

namespace Engine {

    VertexArray::VertexArray() {
        m_ID = Gfx::CreateVertexArray();
        // A buffer without vertex colours (location 5) reads the generic value, which is context state and starts
        // at (0, 0, 0, 1): make it white once, so lit.vert's multiply changes nothing for those meshes
        static bool whiteDefault = false;
        // Bone indices (location 3) are integers: their generic value must be one too, or WebGL refuses every draw of a
        // mesh without bones (it checks the type even with the array off)
        if (!whiteDefault) { Gfx::VertexAttrib(5, glm::vec4(1.0f)); Gfx::VertexAttribI(3, glm::ivec4(0)); whiteDefault = true; }
    }
    VertexArray::~VertexArray() { Gfx::DeleteVertexArray(m_ID); }

    void VertexArray::Bind() const { Gfx::BindVertexArray(m_ID); }
    void VertexArray::Unbind() { Gfx::BindVertexArray(0); }

    void VertexArray::AddVertexBuffer(std::shared_ptr<VertexBuffer> vb) {
        const auto& layout = vb->GetLayout();
        if (layout.GetElements().empty()) {
            ENGINE_ERROR("VertexBuffer has no layout! Call SetLayout() before AddVertexBuffer()");
            return;
        }

        Gfx::VertexArrayBuffer(m_ID, m_BindingIndex, vb->GetID(), layout.GetStride());

        for (const auto& e : layout.GetElements()) {
            const uint32_t at = e.Location >= 0 ? (uint32_t)e.Location : m_AttribIndex;
            Gfx::AttribType type = Gfx::AttribType::Float4;
            switch (e.Type) {
            case ShaderDataType::Float: type = Gfx::AttribType::Float; break;
            case ShaderDataType::Float2: type = Gfx::AttribType::Float2; break;
            case ShaderDataType::Float3: type = Gfx::AttribType::Float3; break;
            case ShaderDataType::Int4: type = Gfx::AttribType::Int4; break;          // integers reach the shader as ivec4
            case ShaderDataType::UByte4Norm: type = Gfx::AttribType::UByte4Norm; break;
            default: break;
            }
            Gfx::VertexArrayAttrib(m_ID, at, m_BindingIndex, type, e.Offset);
            if (e.Location < 0) m_AttribIndex++;
        }

        m_BindingIndex++;
        m_VertexBuffers.push_back(std::move(vb));
    }

    void VertexArray::SetIndexBuffer(std::shared_ptr<IndexBuffer> ib) {
        Gfx::VertexArrayIndexBuffer(m_ID, ib->GetID());
        m_IndexBuffer = std::move(ib);
    }

} // namespace Engine
