#pragma once
#include "Navigation/NavGrid.h"      // NavLinkDef, NavPath, NavPathOptions (shared with the grid)
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace Engine {

    class PhysicsWorld;

    // How the navigation mesh is baked (Recast). Lengths in metres; voxels are CellSize across and CellHeight tall.
    struct NavMeshSettings {
        float CellSize = 0.2f;              // voxel size in X / Z (smaller = tighter fit round walls, slower bakes)
        float CellHeight = 0.1f;            // voxel height
        float AgentRadius = 0.3f;           // walls are kept this far from the mesh's edge
        float AgentHeight = 1.8f;           // free space needed above a walkable surface
        float MaxClimb = 0.4f;              // the highest step walked up (stairs, kerbs)
        float MaxSlope = 45.0f;             // degrees: steeper surfaces are not walkable
        int TileSize = 48;                  // voxels a tile side (16..256): re-bakes rebuild whole tiles
        float MinRegion = 1.0f;             // m^2: smaller walkable islands are dropped (table tops, crate lids)
        float MergeRegion = 8.0f;           // m^2: smaller regions are merged into a neighbour
        float MaxEdgeLength = 12.0f;        // the longest polygon edge along a wall
        float MaxEdgeError = 1.3f;          // voxels a simplified wall outline may stray
        float DetailDistance = 1.2f;        // metres between height samples on the surface (0 = polygon corners only)
        float DetailError = 0.1f;           // how far the detail surface may be from the real one
        bool AutoBounds = true;             // over the bounds of every static body
        glm::vec3 BoundsMin{ -50.0f }, BoundsMax{ 50.0f };   // used when AutoBounds is off
        // GameSession: tiles where level geometry changed (as for the grid) are rebuilt, at most every RebakeInterval s
        bool AutoRebake = true;
        float RebakeInterval = 0.2f;
        bool operator==(const NavMeshSettings&) const = default;
    };

    // A navigation mesh beside the grid (Navigation/NavGrid): polygons over every walkable surface, baked in tiles by
    // Recast from the same bodies the grid sees (static and NavObstacle ones, PhysicsWorld::CollectNavTriangles) and
    // searched by Detour. For large and many-storied worlds, where a grid's cells would be too many or too coarse; the grid
    // stays for turn-based games (cells, costs, cover).
    //
    // Paths are A* over polygons, then string-pulled. Nav links (NavLinkDef, the same list as the grid's) are Detour
    // off-mesh connections: each end snaps to a polygon within 1 m; a closed door (Open false) is a polygon flag, so
    // opening and closing never rebuilds a tile. Moving a link's ends rebuilds the tiles they start in.
    class NavMesh {
    public:
        NavMesh();
        ~NavMesh();
        NavMesh(const NavMesh&) = delete;
        NavMesh& operator=(const NavMesh&) = delete;

        bool Bake(const PhysicsWorld& physics, const NavMeshSettings& settings);
        // Rebuild the tiles a world box touches (grown by the agent radius and Recast's border). False if not baked or
        // the box misses every tile. The physics world must be the one baked from.
        bool Rebake(const PhysicsWorld& physics, const glm::vec3& boxMin, const glm::vec3& boxMax);
        void Clear();
        bool IsBaked() const;
        const NavMeshSettings& Settings() const;

        // ---- nav links (kept across bakes)
        void SetLinks(const PhysicsWorld* physics, std::vector<NavLinkDef> links, uint64_t hash);
        uint64_t LinksHash() const;
        const std::vector<NavLinkDef>& Links() const;
        bool LinkConnected(int link) const;   // both ends found a polygon

        // Uses Closest, MaxCost (metres), Links, ClosedLinks / ClosedCost of the options (grid-only ones are ignored).
        // Points start on the mesh under `from` and end on it under `to` (or nearest to it, Complete false); Cost and
        // Costs are metres along the way, a link counting its Cost (0 = its length) plus ClosedCost when closed.
        bool FindPath(const glm::vec3& from, const glm::vec3& to, const NavPathOptions& options, NavPath& path) const;
        // The nearest point on the mesh within `radius` (horizontal; vertically within the agent height). False if none.
        bool Nearest(const glm::vec3& p, float radius, glm::vec3& out) const;
        // Walk straight from a towards b along the mesh: true if it gets there; else hit = where an edge stops it and
        // normal = that edge's normal (horizontal)
        bool Raycast(const glm::vec3& a, const glm::vec3& b, glm::vec3* hit = nullptr, glm::vec3* normal = nullptr) const;
        // A random point on the mesh (radius <= 0: anywhere; else within radius of center, reachable from it).
        // Deterministic: the generator restarts at every bake.
        bool RandomPoint(const glm::vec3& center, float radius, glm::vec3& out) const;

        // ---- statistics and drawing
        int TileCount() const;
        int PolygonCount() const;
        int TriangleCount() const;                 // detail triangles (what DebugTriangles gives)
        float LastBakeMs() const;
        float LastRebakeMs() const;
        uint32_t RebakeCount() const;              // partial bakes since the last full one
        int LastTilesBuilt() const;                // tiles built by the last bake or re-bake
        uint32_t BakeCount() const;                // changes with every bake and re-bake
        glm::vec3 BoundsMin() const;
        glm::vec3 BoundsMax() const;
        // Every polygon's surface as triangles (3 points each) and its outer edges (2 points each: walls, ledges)
        void DebugGeometry(std::vector<glm::vec3>& triangles, std::vector<glm::vec3>& edges) const;

        struct Impl;                        // (public only so the query filter in NavMesh.cpp can name it)
    private:
        std::unique_ptr<Impl> m_Impl;
    };

} // namespace Engine
