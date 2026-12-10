#pragma once
// Breaking meshes into pieces (roadmap Phase 3 item 7): Voronoi cells cut out of the mesh itself. Each cell is the
// mesh clipped by the planes halfway between its seed and every other seed; every cut is closed with a cap (the cut
// faces, an inner material of their own), so a closed mesh gives closed pieces. Used by FractureComponent's runtime
// (Scripting/ScriptFracture.cpp) and by tests (fracture.geometry).
#include "Renderer/Mesh.h"
#include <glm/glm.hpp>
#include <memory>
#include <vector>

namespace Engine {

    struct Material;

    // What to break: triangles in one space (the entity's, LocalOffset applied), each tagged with its source part
    struct FractureSource {
        std::vector<Vertex> Vertices;
        std::vector<uint32_t> Indices;
        std::vector<uint32_t> PartOf;     // per triangle: the part (submesh) it came from
        uint32_t Parts = 1;
    };

    struct FractureOptions {
        int Pieces = 8;                   // cells (2..64); empty or tiny ones are dropped, so there may be fewer
        uint32_t Seed = 1;
        glm::vec3 Focus{ 0.0f };          // where it was hit (the source's space)
        float Concentrate = 0.0f;         // 0..1: cells gathered towards Focus (smaller pieces where it was hit)
        float InnerUVScale = 1.0f;        // the cut faces' UVs: repeats per unit of the source's space
        float MinShare = 0.002f;          // pieces under this share of the whole volume are dropped (slivers)
    };

    struct FracturePiece {
        std::vector<Vertex> Vertices;     // relative to Center
        std::vector<std::vector<uint32_t>> PartIndices;   // per source part, then the cut faces (Parts + 1 lists)
        glm::vec3 Center{ 0.0f };         // the piece's middle (volume centroid) in the source's space
        glm::vec3 Min{ 0.0f }, Max{ 0.0f };   // bounds, relative to Center
        float Volume = 0.0f;              // in the source's space (closed pieces: exact; open ones: their box)
        bool Closed = true;               // every cut was capped (false: the source mesh has holes)
    };

    // The pieces, in the order of their seeds. Seeds are put inside the mesh when it is closed (ray parity), spread
    // over its box, pulled towards Focus by Concentrate. Deterministic for the same source and options.
    std::vector<FracturePiece> FractureGeometry(const FractureSource& src, const FractureOptions& opt);

    // A drawable piece: a Mesh with one part per source part plus the cut faces (Mesh::SetParts). materials: the
    // source model's own materials per part (+ the cut faces'), or null when the slots give them.
    std::shared_ptr<Mesh> MakePieceMesh(const FracturePiece& piece, const std::vector<Material>* materials);

} // namespace Engine
