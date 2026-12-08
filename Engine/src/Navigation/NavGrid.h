#pragma once
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace Engine {

    class PhysicsWorld;

    struct NavSettings {
        float CellSize = 1.0f;          // metres per cell (square, in X and Z)
        float AgentRadius = 0.3f;       // a cell is walkable only if no wall is this close to its centre
        float AgentHeight = 1.8f;       // free space needed above a cell (less under a bridge = not walkable there)
        float MaxStep = 0.4f;           // the largest height difference between two linked cells (stairs, ramps)
        float MaxSlope = 40.0f;         // degrees: steeper surfaces are not walkable
        bool AutoBounds = true;         // bake over the bounds of every static body
        glm::vec3 BoundsMin{ -50.0f }, BoundsMax{ 50.0f };   // used when AutoBounds is off
        // GameSession: when level geometry changes after the bake (a static body added, removed or moved, or a body marked
        // NavObstacle moving: doors, pushed crates), re-bake the columns round it, at most every RebakeInterval seconds
        bool AutoRebake = true;
        float RebakeInterval = 0.2f;
    };

    struct NavPathOptions {
        float Diagonal = 1.41421356f;   // the cost of a diagonal step (1 orthogonal step costs 1)
        bool Grid = false;              // combat: keep cell centres, start and end on cells, no smoothing
        bool Closest = true;            // goal unreachable: go to the reachable cell nearest to it
        float MaxCost = -1.0f;          // > 0: stop the path where its cost would go over this
        bool Links = true;              // use nav links (jumps, ladders, teleports)
        // Unit avoidance: these cells (other units standing there: NavGrid::CellsNear) cost AvoidCost more to enter, or
        // can't be entered at all when AvoidCost <= 0. The start cell never counts; a blocked goal with Closest ends nearest it.
        const std::vector<int>* AvoidCells = nullptr;
        float AvoidCost = 4.0f;
        // Closed door links (NavLinkDef::Open false): left out, unless ClosedLinks; then they cost ClosedCost more (a
        // walker waits at them: the BT move_to does)
        bool ClosedLinks = false;
        float ClosedCost = 2.0f;
    };

    // A nav link: a way between two places the grid doesn't connect (a jump across a gap, a ladder, a drop, a teleport).
    // From NavLinkComponents (start = the entity, end = its End point) or scripts. Each end snaps to the cell under it or
    // the nearest within 1.5 cells.
    struct NavLinkDef {
        glm::vec3 A{ 0.0f }, B{ 0.0f };   // world points
        bool Both = true;               // usable from B to A too
        float Cost = 0.0f;              // in steps; 0 = the distance in cells
        std::string Kind = "jump";      // what scripts play to cross it
        uint32_t Entity = 0xffffffffu;  // the owner (entt integral), for scripts
        bool Open = true;               // a closed door: FindPath uses it only with NavPathOptions::ClosedLinks
    };

    struct NavPathLink {
        int Point = 0;                  // Points[Point] = where the link starts, Points[Point + 1] = where it lands
        int Link = 0;                   // NavGrid::Links() index
        bool Reverse = false;           // crossed from B to A
    };

    struct NavPath {
        std::vector<glm::vec3> Points;  // where to walk, start first
        std::vector<int> Cells;         // the cells the path crosses (grid order, before smoothing)
        std::vector<float> Costs;       // Grid paths: cost up to each point (Points[0] = 0)
        float Cost = 0.0f;              // total cost (in steps)
        bool Complete = true;           // false: the goal could not be reached, this ends nearest to it
        std::vector<NavPathLink> Links; // the nav links it crosses, in order
    };

    struct NavReach {
        int Cell = -1;
        float Cost = 0.0f;
        int Previous = -1;              // the cell it is reached from (-1 for the start)
    };

    // A layered walkability grid, baked from the static physics bodies: columns of cell size in X/Z,
    // each holding every walkable height found there (ground under a bridge and the bridge deck are two
    // cells of one column). Cells link to their 8 neighbours when the height difference is a step and
    // no wall stands between them; diagonals also need both orthogonal neighbours (no corner cutting).
    //
    // Exploration paths are A* on these cells, then string-pulled into straight lines wherever the grid
    // allows (so movement looks free). Grid paths keep the cell centres and count steps (combat).
    // Blocked cells (units standing there, closed doors) are set by the game and never baked.
    class NavGrid {
    public:
        bool Bake(const PhysicsWorld& physics, const NavSettings& settings);
        // Bake again only the columns a world box touches (grown by the agent radius) and relink round them. Cell numbers
        // after them shift when a column gains or loses cells; blocked marks stay on their cells. False if not baked or
        // the box misses the grid. Bodies the bake sees: static ones and NavObstacle ones (PhysicsWorld, staticOnly).
        bool Rebake(const PhysicsWorld& physics, const glm::vec3& boxMin, const glm::vec3& boxMax);
        void Clear();
        bool IsBaked() const { return m_Baked; }
        const NavSettings& Settings() const { return m_Settings; }

        int CellCount() const { return (int)m_Cells.size(); }
        glm::vec3 CellPosition(int cell) const;                 // the centre of the cell's walkable surface
        int CellLayer(int cell) const;                          // 0 = lowest cell of its column
        int Neighbor(int cell, int dir) const;                  // dir 0..7 (+X, -X, +Z, -Z, then diagonals), -1 = none

        // The cell standing under `p` (p at most MaxStep below the surface, at most AgentHeight above), -1 if none
        int CellAt(const glm::vec3& p) const;
        // The nearest walkable cell within maxDistance (in X/Z), ignoring blocked ones if asked; -1 if none
        int Nearest(const glm::vec3& p, float maxDistance, bool skipBlocked) const;

        void SetBlocked(int cell, bool blocked);
        bool IsBlocked(int cell) const;
        void ClearBlocked();

        bool FindPath(const glm::vec3& from, const glm::vec3& to, const NavPathOptions& options, NavPath& path) const;
        // Every cell reachable from `start` within `budget` (cost), the start included, cheapest first (links included,
        // avoid cells as in NavPathOptions)
        void Reachable(int start, float budget, float diagonal, std::vector<NavReach>& out,
            const std::vector<int>* avoidCells = nullptr, float avoidCost = 4.0f, bool links = true) const;

        // ---- nav links (kept across bakes: their ends snap to cells again after every bake / re-bake)
        struct Link {
            NavLinkDef Def;
            int CellA = -1, CellB = -1;   // -1: an end found no cell (not used)
            float Cost = 1.0f;            // the cost used
        };
        void SetLinks(std::vector<NavLinkDef> links, uint64_t hash);
        uint64_t LinksHash() const { return m_LinksHash; }
        const std::vector<Link>& Links() const { return m_Links; }
        // Cells a unit at p with this radius stands on (its own cell at least): unit avoidance
        void CellsNear(const glm::vec3& p, float radius, std::vector<int>& out) const;
        // Can an agent walk straight from a to b (both on the grid)? Blocked cells stop it.
        bool LineClear(const glm::vec3& a, const glm::vec3& b) const;

        // ---- line of sight and cover, against the static level (the same bodies the grid was baked from)
        enum class Cover { None = 0, Half = 1, Full = 2 };
        struct SightOptions {
            float EyeHeight = 1.5f;            // above `from` (the looker's eyes)
            float TargetHeight = 1.0f;         // above `to` (the target's chest)
        };
        // Nothing static between the two points (at those heights). hit receives where the view is blocked.
        bool LineOfSight(const PhysicsWorld& physics, const glm::vec3& from, const glm::vec3& to,
            const SightOptions& o, glm::vec3* hit = nullptr) const;
        // How well something standing at `at` is covered from an attacker at `from`: an obstacle within
        // about a cell towards the attacker that blocks waist height (CoverLow) is Half, one that also
        // blocks head height (CoverHigh) is Full. Probed at three points across the body (AgentRadius apart).
        Cover CoverAt(const PhysicsWorld& physics, const glm::vec3& at, const glm::vec3& from) const;
        // Every cell within `range` (metres, flat) that `from` can see
        void VisibleCells(const PhysicsWorld& physics, const glm::vec3& from, float range, const SightOptions& o,
            std::vector<int>& out) const;
        float CoverLow = 0.6f, CoverHigh = 1.5f;   // heights above the ground probed for cover

        float LastBakeMs() const { return m_BakeMs; }
        float LastRebakeMs() const { return m_RebakeMs; }
        uint32_t RebakeCount() const { return m_RebakeCount; }   // partial bakes since the last full one

        // ---- the column layout (fog of war and debug views work per column)
        int GridWidth() const { return m_W; }
        int GridDepth() const { return m_D; }
        glm::vec2 GridOrigin() const { return m_Origin; }
        void ColumnCells(int ix, int iz, int& first, int& end) const {   // cells [first, end) of a column, bottom to top
            const int c = iz * m_W + ix;
            first = m_ColumnStart[c]; end = m_ColumnStart[c + 1];
        }
        uint32_t BakeCount() const { return m_BakeCount; }   // changes with every bake (caches built on the grid)

    private:
        struct Cell {
            glm::vec3 Pos{ 0.0f };
            int Column = 0;
            int Link[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
        };

        bool ColumnOf(float x, float z, int& ix, int& iz) const;
        int CellInColumn(int ix, int iz, float y) const;
        int StartCell(const glm::vec3& p) const;
        void ColumnHeights(const PhysicsWorld& physics, int ix, int iz, std::vector<float>& heights) const;
        int LinkTo(const PhysicsWorld& physics, int cell, int nx, int nz) const;
        void LinkCells(const PhysicsWorld& physics, const std::vector<int>& cells, const std::vector<int>& check);
        // avoided: the last search's unit-avoidance cells stop the line too (string pulling round units)
        bool LineClearFrom(int startCell, const glm::vec3& a, const glm::vec3& b, int goalCell, bool avoided = false) const;
        void ResolveLinks();

        NavSettings m_Settings;
        bool m_Baked = false;
        float m_BakeMs = 0.0f;
        float m_RebakeMs = 0.0f;
        uint32_t m_RebakeCount = 0;
        float m_Top = 0.0f, m_Span = 0.0f;   // the bake's downward rays: start height and length
        uint32_t m_BakeCount = 0;
        glm::vec2 m_Origin{ 0.0f };          // X/Z corner of column (0, 0)
        int m_W = 0, m_D = 0;                // columns along X and Z
        std::vector<int> m_ColumnStart;      // m_W * m_D + 1 prefix sums into m_Cells (each column bottom to top)
        std::vector<Cell> m_Cells;
        std::vector<uint8_t> m_Blocked;
        std::vector<Link> m_Links;
        std::vector<uint8_t> m_HasLink;      // per cell: some usable link starts here
        float m_LinkFactor = 1.0f;           // the A* heuristic x this: a link costing less than the way it spans keeps it admissible
        uint64_t m_LinksHash = 0;
    };

} // namespace Engine
