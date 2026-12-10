#pragma once
#include <glm/glm.hpp>
#include <cstdint>
#include <vector>

namespace Engine {

    class Camera;
    class Shader;
    class Texture2D;

    // One particle as the GPU reads it (std430, storage buffer binding 2; GpuParticles writes the same layout)
    struct ParticleInstance {
        glm::vec4 PositionSize{ 0.0f };   // xyz world position, w size (metres)
        glm::vec4 Color{ 1.0f };          // linear rgb (emission included), alpha
        glm::vec4 Extra{ 0.0f };          // x rotation (radians), y sprite-sheet frame
        glm::vec4 Prev{ 0.0f };           // xyz: its world position last frame (motion vectors)
        glm::vec4 Velocity{ 0.0f };       // xyz world velocity, w stretch (seconds: the quad grows along its motion by speed x w)
    };
    static_assert(sizeof(ParticleInstance) == 80, "must match particle.vert and particle_sim.comp");

    // One ribbon vertex (trails; storage buffer binding 2, two per point: left then right edge)
    struct RibbonVertex {
        glm::vec4 PositionU{ 0.0f };      // xyz world, w = u along the trail (head 0 .. tail 1)
        glm::vec4 Color{ 1.0f };          // linear rgb (emission included), alpha
        glm::vec4 Misc{ 0.0f };           // x = v across (0 left, 1 right)
    };
    static_assert(sizeof(RibbonVertex) == 48, "must match ribbon.vert");

    // Everything one emitter (or one trail) draws this frame, built by Scene::GatherParticles / GpuParticles
    struct ParticleDraw {
        std::vector<ParticleInstance> Instances;   // alpha-blended ones already back to front
        std::vector<RibbonVertex> Ribbon;          // a trail instead: pairs of edge vertices, head first
        uint32_t GpuInstances = 0;                 // a GPU emitter instead: its instance buffer and indirect draw command
        uint32_t GpuIndirect = 0;
        uint32_t GpuCount = 0;                     // its live particles as last read back (stats)
        const Texture2D* Texture = nullptr;        // none: a soft round dot (a ribbon: plain)
        bool Additive = false;
        float Softness = 0.0f;                     // metres: fade near the scene behind (0 = hard edges)
        glm::ivec2 Sheet{ 1, 1 };                  // the texture's frames: columns, rows
        float Lit = 0.0f;                          // CPU instances lit in particle.vert (GPU ones are lit when simulated)
        bool PerPixel = false;                     // lit per pixel (particle.frag's MDB_PARTICLE_PIXEL variant; desktop)
        bool CastShadows = false;                  // drawn into the sun's cascades (ParticleRenderer::RenderShadows)
        float ShadowDensity = 1.0f;
        float Distance = 0.0f;                     // emitter to camera, for ordering emitters
        bool Empty() const { return Instances.empty() && Ribbon.size() < 4 && !GpuIndirect; }
    };

    // Draws camera-facing particle quads (one instanced call per emitter; GPU emitters by an indirect call) and trail
    // ribbons after the see-through pass: depth tested but not written, premultiplied blending (additive or over).
    // Soft particles read a copy of the scene depth and fade where they near it (ParticleDraw::Softness).
    class ParticleRenderer {
    public:
        ParticleRenderer();
        ~ParticleRenderer();
        ParticleRenderer(const ParticleRenderer&) = delete;
        ParticleRenderer& operator=(const ParticleRenderer&) = delete;

        // draws: sorted here (farthest first). The HDR framebuffer must be bound. depthTex: a copy of the scene depth
        // (not the attached one), or 0 to draw every particle with hard edges.
        // motion: write motion vectors (the HDR target's draw buffer 2 must be on) from last frame's unjittered
        // view-projection, where a particle is solid enough (alpha over 0.35) to be what TAA should follow
        // pixelShader: particle.vert / .frag with MDB_PARTICLE_PIXEL, given the lighting uniforms (null: those draws
        // are lit per particle instead)
        void Render(std::vector<ParticleDraw>& draws, const Camera& camera, Shader& shader, Shader& ribbonShader,
                    uint32_t depthTex = 0, bool motion = false, const glm::mat4& prevViewProj = glm::mat4(1.0f),
                    Shader* pixelShader = nullptr);

        // The draws with CastShadows into the bound shadow layer (depth only): quads facing the light, which travels
        // along lightDir; viewProj = the cascade's. shader: particle.vert + particle_shadow.frag. Returns how many drew.
        uint32_t RenderShadows(const std::vector<ParticleDraw>& draws, const glm::mat4& viewProj, const glm::vec3& lightDir,
                               const glm::vec3& center, Shader& shader, uint32_t frame);

    private:
        // every CPU-side draw's data packed into m_Buffer (or only those include marks), each at an aligned offset; bytes used
        size_t Pack(const std::vector<ParticleDraw>& draws, const std::vector<char>* include, bool shadows, std::vector<size_t>& offsets);
        // a draw's data at binding 2: its packed range (desktop), or uploaded on its own (web)
        void BindData(size_t offset, const void* data, size_t bytes);

        uint32_t m_Buffer = 0, m_VAO = 0;
        size_t m_Capacity = 0;
        std::vector<uint8_t> m_Staging;
    };

} // namespace Engine
