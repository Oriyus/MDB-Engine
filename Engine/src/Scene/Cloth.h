#pragma once
#include "Scene/Components.h"
#include "Renderer/Mesh.h"
#include <cstdint>
#include <vector>

namespace Engine {

    // A cloth's shape at rest in its entity's space (ClothComponent; shared by the scene, which draws it outside Play,
    // and Physics/Cloth, which simulates it): welded vertices (a ball's seam shares its vertices: the soft body needs
    // one particle per point), triangles, and which vertices are pinned to the entity.
    struct ClothRest {
        std::vector<Vertex> Vertices;
        std::vector<uint32_t> Indices;
        std::vector<uint8_t> Pinned;
    };
    void BuildClothRest(const ClothComponent& c, ClothRest& out);
    // The settings the shape is made from (a change rebuilds the rest mesh and the soft body)
    uint64_t ClothShapeHash(const ClothComponent& c);
    // Normals of vertices from their triangles (area-weighted), into v[i].Normal
    void ClothNormals(std::vector<Vertex>& v, const std::vector<uint32_t>& indices);

    const char* ClothShapeName(ClothShape s);
    const char* ClothPinName(ClothPin p);
    bool ClothShapeFromName(const std::string& n, ClothShape& out);
    bool ClothPinFromName(const std::string& n, ClothPin& out);

} // namespace Engine
