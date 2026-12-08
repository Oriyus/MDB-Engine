#include "Navigation/NavMesh.h"
#include "Physics/PhysicsWorld.h"
#include "Core/Parallel.h"
#include "Core/Profiler.h"
#include "Core/Log.h"

#include <Recast.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <DetourCommon.h>

#include <algorithm>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <random>
#include <unordered_map>

namespace Engine {

    namespace {
        // Polygon areas and flags
        constexpr unsigned char kAreaGround = 0;
        constexpr unsigned char kAreaLink = 1;
        constexpr unsigned short kFlagWalk = 1;      // ground polygons
        constexpr unsigned short kFlagLink = 2;      // nav links (off-mesh connections)
        constexpr unsigned short kFlagClosed = 4;    // a closed door link
        constexpr float kLinkRadius = 1.0f;          // a link's end snaps to a polygon within this
        constexpr int kMaxPathPolys = 4096;
        constexpr int kMaxStraight = 1024;
        constexpr int kMaxTiles = 1 << 18;

        thread_local std::mt19937* t_Rng = nullptr;
        float Frand() { return t_Rng ? std::uniform_real_distribution<float>(0.0f, 1.0f)(*t_Rng) : 0.5f; }

        double NowMs() {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        struct TileResult {
            int X = 0, Z = 0;
            unsigned char* Data = nullptr;
            int Size = 0;
        };
    }


    // Prices a nav link by its own cost (0 = its length), plus the extra for a closed door; ground by distance
    class LinkFilter final : public dtQueryFilter {
    public:
        const NavMesh::Impl* M = nullptr;
        float ClosedCost = 2.0f;
        float getCost(const float* pa, const float* pb, const dtPolyRef prevRef, const dtMeshTile* prevTile, const dtPoly* prevPoly,
            const dtPolyRef curRef, const dtMeshTile* curTile, const dtPoly* curPoly,
            const dtPolyRef nextRef, const dtMeshTile* nextTile, const dtPoly* nextPoly) const override;
    };

    struct NavMesh::Impl {
        NavMeshSettings S;
        dtNavMesh* Mesh = nullptr;
        dtNavMeshQuery* Query = nullptr;
        const PhysicsWorld* Physics = nullptr;
        glm::vec3 Min{ 0.0f }, Max{ 0.0f };
        int TilesX = 0, TilesZ = 0;
        float TileWorld = 0.0f;
        float BakeMs = 0.0f, RebakeMs = 0.0f;
        uint32_t RebakeCount = 0, BakeCount = 0;
        int LastBuilt = 0;
        mutable std::mt19937 Rng{ 0x4d44424eu };

        std::vector<NavLinkDef> Links;
        uint64_t LinksHash = 0, LinksShape = 0;
        std::unordered_map<dtPolyRef, int> LinkOfPoly;   // off-mesh polygon -> Links index
        std::vector<dtPolyRef> LinkPoly;                 // per link: its polygon (0 = not in the mesh)
        std::vector<uint8_t> LinkEnds;                   // per link: both ends connected

        ~Impl() { Free(); }
        void Free() {
            if (Query) { dtFreeNavMeshQuery(Query); Query = nullptr; }
            if (Mesh) { dtFreeNavMesh(Mesh); Mesh = nullptr; }
            LinkOfPoly.clear();
            LinkPoly.assign(Links.size(), 0);
            LinkEnds.assign(Links.size(), 0);
        }

        static uint64_t ShapeHash(const std::vector<NavLinkDef>& links) {
            uint64_t h = 1469598103934665603ull;
            auto mix = [&](const void* p, size_t n) {
                const uint8_t* b = (const uint8_t*)p;
                for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
            };
            for (const auto& l : links) { mix(&l.A, sizeof l.A); mix(&l.B, sizeof l.B); mix(&l.Both, 1); }
            const size_t n = links.size();
            mix(&n, sizeof n);
            return h;
        }

        // ---- building one tile (any thread)
        unsigned char* BuildTile(const PhysicsWorld& physics, int tx, int tz, int& outSize) const {
            outSize = 0;
            rcConfig cfg{};
            cfg.cs = S.CellSize;
            cfg.ch = S.CellHeight;
            cfg.walkableSlopeAngle = S.MaxSlope;
            cfg.walkableHeight = std::max(3, (int)std::ceil(S.AgentHeight / cfg.ch));
            cfg.walkableClimb = std::max(0, (int)std::floor(S.MaxClimb / cfg.ch));
            cfg.walkableRadius = std::max(0, (int)std::ceil(S.AgentRadius / cfg.cs));
            cfg.maxEdgeLen = (int)(S.MaxEdgeLength / cfg.cs);
            cfg.maxSimplificationError = S.MaxEdgeError;
            cfg.minRegionArea = (int)(S.MinRegion / (cfg.cs * cfg.cs));
            cfg.mergeRegionArea = (int)(S.MergeRegion / (cfg.cs * cfg.cs));
            cfg.maxVertsPerPoly = DT_VERTS_PER_POLYGON;
            cfg.tileSize = S.TileSize;
            cfg.borderSize = cfg.walkableRadius + 3;
            cfg.width = cfg.tileSize + cfg.borderSize * 2;
            cfg.height = cfg.tileSize + cfg.borderSize * 2;
            cfg.detailSampleDist = S.DetailDistance < 0.9f * cfg.cs ? 0.0f : S.DetailDistance;
            cfg.detailSampleMaxError = S.DetailError;
            cfg.bmin[0] = Min.x + tx * TileWorld - cfg.borderSize * cfg.cs;
            cfg.bmin[1] = Min.y;
            cfg.bmin[2] = Min.z + tz * TileWorld - cfg.borderSize * cfg.cs;
            cfg.bmax[0] = Min.x + (tx + 1) * TileWorld + cfg.borderSize * cfg.cs;
            cfg.bmax[1] = Max.y;
            cfg.bmax[2] = Min.z + (tz + 1) * TileWorld + cfg.borderSize * cfg.cs;

            std::vector<glm::vec3> tri;
            physics.CollectNavTriangles(glm::vec3(cfg.bmin[0], cfg.bmin[1], cfg.bmin[2]),
                glm::vec3(cfg.bmax[0], cfg.bmax[1], cfg.bmax[2]), tri);
            const int nt = (int)(tri.size() / 3);
            if (nt == 0) return nullptr;
            std::vector<int> idx(tri.size());
            for (size_t i = 0; i < idx.size(); i++) idx[i] = (int)i;
            const float* verts = &tri[0].x;
            const int nv = (int)tri.size();

            rcContext ctx(false);
            struct Free {
                void operator()(rcHeightfield* p) const { rcFreeHeightField(p); }
                void operator()(rcCompactHeightfield* p) const { rcFreeCompactHeightfield(p); }
                void operator()(rcContourSet* p) const { rcFreeContourSet(p); }
                void operator()(rcPolyMesh* p) const { rcFreePolyMesh(p); }
                void operator()(rcPolyMeshDetail* p) const { rcFreePolyMeshDetail(p); }
            };
            std::unique_ptr<rcHeightfield, Free> hf(rcAllocHeightfield());
            if (!hf || !rcCreateHeightfield(&ctx, *hf, cfg.width, cfg.height, cfg.bmin, cfg.bmax, cfg.cs, cfg.ch)) return nullptr;
            std::vector<unsigned char> areas((size_t)nt, 0);
            rcMarkWalkableTriangles(&ctx, cfg.walkableSlopeAngle, verts, nv, idx.data(), nt, areas.data());
            if (!rcRasterizeTriangles(&ctx, verts, nv, idx.data(), areas.data(), nt, *hf, cfg.walkableClimb)) return nullptr;
            rcFilterLowHangingWalkableObstacles(&ctx, cfg.walkableClimb, *hf);
            rcFilterLedgeSpans(&ctx, cfg.walkableHeight, cfg.walkableClimb, *hf);
            rcFilterWalkableLowHeightSpans(&ctx, cfg.walkableHeight, *hf);

            std::unique_ptr<rcCompactHeightfield, Free> chf(rcAllocCompactHeightfield());
            if (!chf || !rcBuildCompactHeightfield(&ctx, cfg.walkableHeight, cfg.walkableClimb, *hf, *chf)) return nullptr;
            hf.reset();
            if (!rcErodeWalkableArea(&ctx, cfg.walkableRadius, *chf)) return nullptr;
            if (!rcBuildDistanceField(&ctx, *chf)) return nullptr;
            if (!rcBuildRegions(&ctx, *chf, cfg.borderSize, cfg.minRegionArea, cfg.mergeRegionArea)) return nullptr;

            std::unique_ptr<rcContourSet, Free> cset(rcAllocContourSet());
            if (!cset || !rcBuildContours(&ctx, *chf, cfg.maxSimplificationError, cfg.maxEdgeLen, *cset)) return nullptr;
            if (cset->nconts == 0) return nullptr;
            std::unique_ptr<rcPolyMesh, Free> pmesh(rcAllocPolyMesh());
            if (!pmesh || !rcBuildPolyMesh(&ctx, *cset, cfg.maxVertsPerPoly, *pmesh)) return nullptr;
            std::unique_ptr<rcPolyMeshDetail, Free> dmesh(rcAllocPolyMeshDetail());
            if (!dmesh || !rcBuildPolyMeshDetail(&ctx, *pmesh, *chf, cfg.detailSampleDist, cfg.detailSampleMaxError, *dmesh)) return nullptr;
            if (pmesh->npolys == 0) return nullptr;
            for (int i = 0; i < pmesh->npolys; i++) {
                pmesh->areas[i] = kAreaGround;
                pmesh->flags[i] = kFlagWalk;
            }

            // nav links starting in this tile (Detour keeps the ones whose start is inside it)
            std::vector<float> conVerts, conRad;
            std::vector<unsigned char> conDir, conArea;
            std::vector<unsigned short> conFlags;
            std::vector<unsigned int> conId;
            const float x0 = Min.x + tx * TileWorld, z0 = Min.z + tz * TileWorld;
            for (size_t i = 0; i < Links.size(); i++) {
                const NavLinkDef& l = Links[i];
                if (l.A.x < x0 || l.A.x >= x0 + TileWorld || l.A.z < z0 || l.A.z >= z0 + TileWorld) continue;
                conVerts.insert(conVerts.end(), { l.A.x, l.A.y, l.A.z, l.B.x, l.B.y, l.B.z });
                conRad.push_back(kLinkRadius);
                conDir.push_back(l.Both ? DT_OFFMESH_CON_BIDIR : 0);
                conArea.push_back(kAreaLink);
                conFlags.push_back((unsigned short)(kFlagLink | (l.Open ? 0 : kFlagClosed)));
                conId.push_back((unsigned int)i);
            }

            dtNavMeshCreateParams p{};
            p.verts = pmesh->verts;
            p.vertCount = pmesh->nverts;
            p.polys = pmesh->polys;
            p.polyAreas = pmesh->areas;
            p.polyFlags = pmesh->flags;
            p.polyCount = pmesh->npolys;
            p.nvp = pmesh->nvp;
            p.detailMeshes = dmesh->meshes;
            p.detailVerts = dmesh->verts;
            p.detailVertsCount = dmesh->nverts;
            p.detailTris = dmesh->tris;
            p.detailTriCount = dmesh->ntris;
            if (!conId.empty()) {
                p.offMeshConVerts = conVerts.data();
                p.offMeshConRad = conRad.data();
                p.offMeshConDir = conDir.data();
                p.offMeshConAreas = conArea.data();
                p.offMeshConFlags = conFlags.data();
                p.offMeshConUserID = conId.data();
                p.offMeshConCount = (int)conId.size();
            }
            p.walkableHeight = S.AgentHeight;
            p.walkableRadius = S.AgentRadius;
            p.walkableClimb = S.MaxClimb;
            p.tileX = tx;
            p.tileY = tz;
            p.tileLayer = 0;
            rcVcopy(p.bmin, pmesh->bmin);
            rcVcopy(p.bmax, pmesh->bmax);
            p.cs = cfg.cs;
            p.ch = cfg.ch;
            p.buildBvTree = true;
            unsigned char* data = nullptr;
            if (!dtCreateNavMeshData(&p, &data, &outSize)) return nullptr;
            return data;
        }

        // Build the listed tiles (in parallel) and swap them into the mesh
        int BuildTiles(const PhysicsWorld& physics, const std::vector<std::pair<int, int>>& tiles) {
            std::vector<TileResult> out(tiles.size());
            ParallelFor(tiles.size(), ParallelParts(tiles.size(), 2), [&](size_t, size_t b, size_t e) {
                for (size_t i = b; i < e; i++) {
                    out[i].X = tiles[i].first;
                    out[i].Z = tiles[i].second;
                    out[i].Data = BuildTile(physics, out[i].X, out[i].Z, out[i].Size);
                }
            });
            int built = 0;
            for (TileResult& r : out) {
                if (const dtTileRef old = Mesh->getTileRefAt(r.X, r.Z, 0)) Mesh->removeTile(old, nullptr, nullptr);
                if (!r.Data) continue;
                if (dtStatusFailed(Mesh->addTile(r.Data, r.Size, DT_TILE_FREE_DATA, 0, nullptr))) { dtFree(r.Data); continue; }
                built++;
            }
            MapLinks();
            BakeCount++;
            return built;
        }

        // Which polygon is each nav link, and are both its ends joined to the mesh
        void MapLinks() {
            LinkOfPoly.clear();
            LinkPoly.assign(Links.size(), 0);
            LinkEnds.assign(Links.size(), 0);
            if (!Mesh) return;
            const dtNavMesh* mesh = Mesh;
            for (int t = 0; t < mesh->getMaxTiles(); t++) {
                const dtMeshTile* tile = mesh->getTile(t);
                if (!tile || !tile->header) continue;
                const dtPolyRef base = mesh->getPolyRefBase(tile);
                for (int i = 0; i < tile->header->offMeshConCount; i++) {
                    const dtOffMeshConnection& con = tile->offMeshCons[i];
                    if (con.userId >= Links.size()) continue;
                    const dtPolyRef ref = base | (dtPolyRef)con.poly;
                    LinkOfPoly[ref] = (int)con.userId;
                    LinkPoly[con.userId] = ref;
                    const dtPoly& poly = tile->polys[con.poly];
                    bool start = false, end = false;
                    for (unsigned int k = poly.firstLink; k != DT_NULL_LINK; k = tile->links[k].next) {
                        if (tile->links[k].edge == 0) start = true;
                        if (tile->links[k].edge == 1) end = true;
                    }
                    LinkEnds[con.userId] = start && end;
                }
            }
        }

        void TilesInBox(glm::vec3 mn, glm::vec3 mx, std::vector<std::pair<int, int>>& tiles) const {
            const int x0 = std::max(0, (int)std::floor((mn.x - Min.x) / TileWorld));
            const int z0 = std::max(0, (int)std::floor((mn.z - Min.z) / TileWorld));
            const int x1 = std::min(TilesX - 1, (int)std::floor((mx.x - Min.x) / TileWorld));
            const int z1 = std::min(TilesZ - 1, (int)std::floor((mx.z - Min.z) / TileWorld));
            for (int z = z0; z <= z1; z++)
                for (int x = x0; x <= x1; x++)
                    if (std::find(tiles.begin(), tiles.end(), std::make_pair(x, z)) == tiles.end()) tiles.push_back({ x, z });
        }

        void Filter(LinkFilter& f, const NavPathOptions& o) const {
            f.M = this;
            f.ClosedCost = o.ClosedCost;
            f.setIncludeFlags((unsigned short)(kFlagWalk | (o.Links ? kFlagLink : 0)));
            f.setExcludeFlags(o.ClosedLinks ? 0 : kFlagClosed);
        }

        glm::vec3 Extents() const {
            const float r = std::max(1.0f, S.AgentRadius * 4.0f);
            return { r, std::max(S.AgentHeight, S.MaxClimb * 2.0f), r };
        }
    };

    float LinkFilter::getCost(const float* pa, const float* pb, const dtPolyRef, const dtMeshTile*, const dtPoly*,
        const dtPolyRef curRef, const dtMeshTile*, const dtPoly* curPoly, const dtPolyRef, const dtMeshTile*, const dtPoly*) const {
        const float d = dtVdist(pa, pb);
        if (curPoly->getType() == DT_POLYTYPE_OFFMESH_CONNECTION && M) {
            auto it = M->LinkOfPoly.find(curRef);
            if (it != M->LinkOfPoly.end()) {
                const NavLinkDef& l = M->Links[it->second];
                return (l.Cost > 0.0f ? l.Cost : d) + (l.Open ? 0.0f : ClosedCost);
            }
        }
        return d * getAreaCost(curPoly->getArea());
    }

    NavMesh::NavMesh() : m_Impl(std::make_unique<Impl>()) {}
    NavMesh::~NavMesh() = default;

    bool NavMesh::IsBaked() const { return m_Impl->Mesh != nullptr; }
    const NavMeshSettings& NavMesh::Settings() const { return m_Impl->S; }
    void NavMesh::Clear() { m_Impl->Free(); m_Impl->Physics = nullptr; m_Impl->BakeCount++; }

    bool NavMesh::Bake(const PhysicsWorld& physics, const NavMeshSettings& settings) {
        PROFILE_SCOPE("Bake navigation mesh");
        Impl& M = *m_Impl;
        const double t0 = NowMs();
        M.Free();
        M.S = settings;
        M.S.CellSize = std::max(M.S.CellSize, 0.02f);
        M.S.CellHeight = std::max(M.S.CellHeight, 0.01f);
        M.S.TileSize = std::clamp(M.S.TileSize, 16, 256);
        M.S.MaxSlope = std::clamp(M.S.MaxSlope, 0.0f, 89.0f);
        M.Physics = &physics;
        M.RebakeCount = 0;
        M.Rng.seed(0x4d44424eu);

        glm::vec3 mn = M.S.BoundsMin, mx = M.S.BoundsMax;
        if (M.S.AutoBounds && !physics.StaticBounds(mn, mx)) { ENGINE_WARN("Navigation mesh: no static bodies to bake from"); return false; }
        if (mx.x <= mn.x || mx.z <= mn.z) { ENGINE_WARN("Navigation mesh: empty bounds"); return false; }
        M.Min = mn - glm::vec3(0.0f, M.S.CellHeight * 2.0f, 0.0f);
        M.Max = mx + glm::vec3(0.0f, M.S.AgentHeight, 0.0f);
        M.TileWorld = M.S.TileSize * M.S.CellSize;
        M.TilesX = std::max(1, (int)std::ceil((M.Max.x - M.Min.x) / M.TileWorld));
        M.TilesZ = std::max(1, (int)std::ceil((M.Max.z - M.Min.z) / M.TileWorld));
        if ((int64_t)M.TilesX * M.TilesZ > kMaxTiles) {
            ENGINE_WARN("Navigation mesh: {} x {} tiles is too many (cell size {} m, tile {} cells)", M.TilesX, M.TilesZ, M.S.CellSize, M.S.TileSize);
            return false;
        }

        M.Mesh = dtAllocNavMesh();
        dtNavMeshParams params{};
        params.orig[0] = M.Min.x; params.orig[1] = M.Min.y; params.orig[2] = M.Min.z;
        params.tileWidth = M.TileWorld;
        params.tileHeight = M.TileWorld;
        params.maxTiles = M.TilesX * M.TilesZ;
        params.maxPolys = 1 << 16;
        if (!M.Mesh || dtStatusFailed(M.Mesh->init(&params))) { ENGINE_ERROR("Navigation mesh: init failed"); M.Free(); return false; }
        M.Query = dtAllocNavMeshQuery();
        if (!M.Query || dtStatusFailed(M.Query->init(M.Mesh, 4096))) { ENGINE_ERROR("Navigation mesh: query init failed"); M.Free(); return false; }

        std::vector<std::pair<int, int>> tiles;
        tiles.reserve((size_t)M.TilesX * M.TilesZ);
        for (int z = 0; z < M.TilesZ; z++)
            for (int x = 0; x < M.TilesX; x++) tiles.push_back({ x, z });
        M.LastBuilt = M.BuildTiles(physics, tiles);
        M.BakeMs = (float)(NowMs() - t0);
        ENGINE_INFO("Navigation mesh baked: {} tiles of {} ({} x {}), {} polygons, in {:.1f} ms",
            M.LastBuilt, tiles.size(), M.TilesX, M.TilesZ, PolygonCount(), M.BakeMs);
        return true;
    }

    bool NavMesh::Rebake(const PhysicsWorld& physics, const glm::vec3& boxMin, const glm::vec3& boxMax) {
        Impl& M = *m_Impl;
        if (!M.Mesh) return false;
        PROFILE_SCOPE("Rebake navigation mesh");
        const double t0 = NowMs();
        const float grow = (std::ceil(M.S.AgentRadius / M.S.CellSize) + 3.0f) * M.S.CellSize;
        std::vector<std::pair<int, int>> tiles;
        M.TilesInBox(boxMin - glm::vec3(grow), boxMax + glm::vec3(grow), tiles);
        if (tiles.empty()) return false;
        if (boxMax.y + M.S.AgentHeight > M.Max.y) M.Max.y = boxMax.y + M.S.AgentHeight;   // something taller than the bake
        M.LastBuilt = M.BuildTiles(physics, tiles);
        M.RebakeCount++;
        M.RebakeMs = (float)(NowMs() - t0);
        return true;
    }

    void NavMesh::SetLinks(const PhysicsWorld* physics, std::vector<NavLinkDef> links, uint64_t hash) {
        Impl& M = *m_Impl;
        M.LinksHash = hash;
        const uint64_t shape = Impl::ShapeHash(links);
        std::vector<NavLinkDef> old = std::move(M.Links);
        M.Links = std::move(links);
        if (!M.Mesh) { M.LinksShape = shape; return; }
        if (shape == M.LinksShape) {                     // the same places: only doors opened / closed, costs, kinds
            for (size_t i = 0; i < M.Links.size() && i < M.LinkPoly.size(); i++)
                if (M.LinkPoly[i])
                    M.Mesh->setPolyFlags(M.LinkPoly[i], (unsigned short)(kFlagLink | (M.Links[i].Open ? 0 : kFlagClosed)));
            return;
        }
        M.LinksShape = shape;
        std::vector<std::pair<int, int>> tiles;          // the tiles the old and the new links start in
        for (const auto* list : { &old, &M.Links })
            for (const NavLinkDef& l : *list) M.TilesInBox(l.A, l.A, tiles);
        const PhysicsWorld* p = physics ? physics : M.Physics;
        if (p && !tiles.empty()) M.LastBuilt = M.BuildTiles(*p, tiles);
        else M.MapLinks();
    }

    uint64_t NavMesh::LinksHash() const { return m_Impl->LinksHash; }
    const std::vector<NavLinkDef>& NavMesh::Links() const { return m_Impl->Links; }
    bool NavMesh::LinkConnected(int link) const {
        return link >= 0 && link < (int)m_Impl->LinkEnds.size() && m_Impl->LinkEnds[link];
    }

    bool NavMesh::FindPath(const glm::vec3& from, const glm::vec3& to, const NavPathOptions& o, NavPath& path) const {
        const Impl& M = *m_Impl;
        path = NavPath();
        if (!M.Query) return false;
        LinkFilter filter;
        M.Filter(filter, o);
        const glm::vec3 ext = M.Extents();
        dtPolyRef startRef = 0, endRef = 0;
        float startPt[3], endPt[3];
        M.Query->findNearestPoly(&from.x, &ext.x, &filter, &startRef, startPt);
        if (!startRef) return false;
        M.Query->findNearestPoly(&to.x, &ext.x, &filter, &endRef, endPt);
        if (!endRef) {
            if (!o.Closest) return false;
            const glm::vec3 wide = ext * glm::vec3(8.0f, 2.0f, 8.0f);   // a goal off the mesh: the nearest place on it
            M.Query->findNearestPoly(&to.x, &wide.x, &filter, &endRef, endPt);
            if (!endRef) return false;
        }
        std::vector<dtPolyRef> polys(kMaxPathPolys);
        int npolys = 0;
        const dtStatus st = M.Query->findPath(startRef, endRef, startPt, endPt, &filter, polys.data(), &npolys, kMaxPathPolys);
        if (dtStatusFailed(st) || npolys == 0) return false;
        bool complete = !dtStatusDetail(st, DT_PARTIAL_RESULT) && polys[npolys - 1] == endRef;
        if (endRef && glm::length(glm::vec2(endPt[0] - to.x, endPt[2] - to.z)) > std::max(M.S.AgentRadius, M.S.CellSize * 2.0f))
            complete = false;                            // the goal itself is off the mesh
        float goal[3] = { endPt[0], endPt[1], endPt[2] };
        if (polys[npolys - 1] != endRef) {
            if (!o.Closest) return false;
            M.Query->closestPointOnPoly(polys[npolys - 1], endPt, goal, nullptr);
        }
        if (!complete && !o.Closest) return false;

        std::vector<float> straight(kMaxStraight * 3);
        std::vector<unsigned char> flags(kMaxStraight);
        std::vector<dtPolyRef> refs(kMaxStraight);
        int ns = 0;
        if (dtStatusFailed(M.Query->findStraightPath(startPt, goal, polys.data(), npolys, straight.data(), flags.data(),
            refs.data(), &ns, kMaxStraight, 0)) || ns == 0) return false;

        path.Complete = complete;
        float cost = 0.0f;
        for (int i = 0; i < ns; i++) {
            const glm::vec3 p(straight[i * 3], straight[i * 3 + 1], straight[i * 3 + 2]);
            if (i > 0) {
                const glm::vec3& prev = path.Points.back();
                float step = glm::length(p - prev);
                bool overLink = false;
                if (!path.Links.empty() && path.Links.back().Point == i - 1) {   // this segment crosses a link
                    const NavLinkDef& l = M.Links[path.Links.back().Link];
                    step = (l.Cost > 0.0f ? l.Cost : step) + (l.Open ? 0.0f : o.ClosedCost);
                    overLink = true;
                }
                if (o.MaxCost > 0.0f && cost + step > o.MaxCost) {             // cut where the budget runs out
                    if (overLink) { path.Links.pop_back(); break; }            // (never halfway over a link)
                    const float f = (o.MaxCost - cost) / std::max(step, 1e-6f);
                    path.Points.push_back(glm::mix(prev, p, f));
                    cost = o.MaxCost;
                    path.Costs.push_back(cost);
                    path.Complete = false;
                    break;
                }
                cost += step;
            }
            path.Points.push_back(p);
            path.Costs.push_back(cost);
            if ((flags[i] & DT_STRAIGHTPATH_OFFMESH_CONNECTION) && i + 1 < ns) {
                auto it = M.LinkOfPoly.find(refs[i]);
                if (it != M.LinkOfPoly.end()) {
                    const NavLinkDef& l = M.Links[it->second];
                    NavPathLink pl;
                    pl.Point = i;
                    pl.Link = it->second;
                    pl.Reverse = glm::length(p - l.B) < glm::length(p - l.A);
                    path.Links.push_back(pl);
                }
            }
        }
        if (!path.Links.empty() && path.Links.back().Point + 1 >= (int)path.Points.size()) path.Links.pop_back();
        path.Cost = cost;
        return path.Points.size() >= 1;
    }

    bool NavMesh::Nearest(const glm::vec3& p, float radius, glm::vec3& out) const {
        const Impl& M = *m_Impl;
        if (!M.Query) return false;
        LinkFilter filter;
        M.Filter(filter, NavPathOptions{});
        const glm::vec3 ext(std::max(radius, 0.01f), std::max(radius, M.S.AgentHeight), std::max(radius, 0.01f));
        dtPolyRef ref = 0;
        float pt[3];
        M.Query->findNearestPoly(&p.x, &ext.x, &filter, &ref, pt);
        if (!ref) return false;
        out = glm::vec3(pt[0], pt[1], pt[2]);
        return glm::length(glm::vec2(out.x - p.x, out.z - p.z)) <= radius + 1e-4f;
    }

    bool NavMesh::Raycast(const glm::vec3& a, const glm::vec3& b, glm::vec3* hit, glm::vec3* normal) const {
        const Impl& M = *m_Impl;
        if (!M.Query) return false;
        LinkFilter filter;
        M.Filter(filter, NavPathOptions{});
        const glm::vec3 ext = M.Extents();
        dtPolyRef ref = 0;
        float start[3];
        M.Query->findNearestPoly(&a.x, &ext.x, &filter, &ref, start);
        if (!ref) { if (hit) *hit = a; if (normal) *normal = glm::vec3(0.0f); return false; }
        float t = 0.0f, n[3] = { 0, 0, 0 };
        dtPolyRef visited[256];
        int nv = 0;
        M.Query->raycast(ref, start, &b.x, &filter, &t, n, visited, &nv, 256);
        if (t == FLT_MAX) { if (hit) *hit = b; if (normal) *normal = glm::vec3(0.0f); return true; }
        const glm::vec3 s(start[0], start[1], start[2]);
        if (hit) {
            *hit = s + (b - s) * t;
            float h = hit->y;
            if (nv > 0 && dtStatusSucceed(M.Query->getPolyHeight(visited[nv - 1], &hit->x, &h))) hit->y = h;
        }
        if (normal) *normal = glm::vec3(n[0], n[1], n[2]);
        return false;
    }

    bool NavMesh::RandomPoint(const glm::vec3& center, float radius, glm::vec3& out) const {
        const Impl& M = *m_Impl;
        if (!M.Query) return false;
        LinkFilter filter;
        M.Filter(filter, NavPathOptions{});
        t_Rng = &M.Rng;
        dtPolyRef ref = 0;
        float pt[3];
        dtStatus st;
        if (radius > 0.0f) {
            const glm::vec3 ext = M.Extents();
            dtPolyRef startRef = 0;
            float start[3];
            M.Query->findNearestPoly(&center.x, &ext.x, &filter, &startRef, start);
            if (!startRef) { t_Rng = nullptr; return false; }
            // Detour picks a polygon reaching into the circle and a point anywhere in it: try again until it is inside
            st = DT_FAILURE;
            for (int tries = 0; tries < 32; tries++) {
                dtPolyRef r = 0;
                float q[3];
                if (dtStatusFailed(M.Query->findRandomPointAroundCircle(startRef, start, radius, &filter, Frand, &r, q)) || !r) continue;
                const float dx = q[0] - start[0], dz = q[2] - start[2];
                if (dx * dx + dz * dz > radius * radius) continue;
                ref = r; dtVcopy(pt, q); st = DT_SUCCESS;
                break;
            }
            if (dtStatusFailed(st)) { ref = startRef; dtVcopy(pt, start); st = DT_SUCCESS; }   // (the centre itself)
        }
        else st = M.Query->findRandomPoint(&filter, Frand, &ref, pt);
        t_Rng = nullptr;
        if (dtStatusFailed(st) || !ref) return false;
        out = glm::vec3(pt[0], pt[1], pt[2]);
        return true;
    }

    int NavMesh::TileCount() const {
        const dtNavMesh* mesh = m_Impl->Mesh;
        if (!mesh) return 0;
        int n = 0;
        for (int t = 0; t < mesh->getMaxTiles(); t++)
            if (const dtMeshTile* tile = mesh->getTile(t); tile && tile->header) n++;
        return n;
    }

    int NavMesh::PolygonCount() const {
        const dtNavMesh* mesh = m_Impl->Mesh;
        if (!mesh) return 0;
        int n = 0;
        for (int t = 0; t < mesh->getMaxTiles(); t++)
            if (const dtMeshTile* tile = mesh->getTile(t); tile && tile->header)
                n += tile->header->polyCount - tile->header->offMeshConCount;
        return n;
    }

    int NavMesh::TriangleCount() const {
        const dtNavMesh* mesh = m_Impl->Mesh;
        if (!mesh) return 0;
        int n = 0;
        for (int t = 0; t < mesh->getMaxTiles(); t++)
            if (const dtMeshTile* tile = mesh->getTile(t); tile && tile->header) n += tile->header->detailTriCount;
        return n;
    }

    float NavMesh::LastBakeMs() const { return m_Impl->BakeMs; }
    float NavMesh::LastRebakeMs() const { return m_Impl->RebakeMs; }
    uint32_t NavMesh::RebakeCount() const { return m_Impl->RebakeCount; }
    int NavMesh::LastTilesBuilt() const { return m_Impl->LastBuilt; }
    uint32_t NavMesh::BakeCount() const { return m_Impl->BakeCount; }
    glm::vec3 NavMesh::BoundsMin() const { return m_Impl->Min; }
    glm::vec3 NavMesh::BoundsMax() const { return m_Impl->Max; }

    void NavMesh::DebugGeometry(std::vector<glm::vec3>& triangles, std::vector<glm::vec3>& edges) const {
        triangles.clear();
        edges.clear();
        const dtNavMesh* mesh = m_Impl->Mesh;
        if (!mesh) return;
        for (int t = 0; t < mesh->getMaxTiles(); t++) {
            const dtMeshTile* tile = mesh->getTile(t);
            if (!tile || !tile->header) continue;
            for (int i = 0; i < tile->header->polyCount; i++) {
                const dtPoly& p = tile->polys[i];
                if (p.getType() == DT_POLYTYPE_OFFMESH_CONNECTION) continue;
                const dtPolyDetail& pd = tile->detailMeshes[i];
                for (int j = 0; j < pd.triCount; j++) {
                    const unsigned char* tri = &tile->detailTris[(pd.triBase + j) * 4];
                    for (int k = 0; k < 3; k++) {
                        const float* v = tri[k] < p.vertCount ? &tile->verts[p.verts[tri[k]] * 3]
                                                              : &tile->detailVerts[(pd.vertBase + tri[k] - p.vertCount) * 3];
                        triangles.emplace_back(v[0], v[1], v[2]);
                    }
                }
                for (int j = 0; j < p.vertCount; j++) {
                    if (p.neis[j] != 0) continue;           // a neighbour (inside the tile or across its edge): no wall
                    const float* a = &tile->verts[p.verts[j] * 3];
                    const float* b = &tile->verts[p.verts[(j + 1) % p.vertCount] * 3];
                    edges.emplace_back(a[0], a[1], a[2]);
                    edges.emplace_back(b[0], b[1], b[2]);
                }
            }
        }
    }

} // namespace Engine
