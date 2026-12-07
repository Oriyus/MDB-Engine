#pragma once
// Impostors: a far-away model drawn as one camera-facing card. A model (with the materials of its parts) is drawn from
// Frames x Frames directions over the upper hemisphere (hemi-octahedral: the square of frames maps onto the dome, the
// horizon round its edge) into two atlases: albedo + alpha (sRGB) and the normal seen from that direction (x right,
// y up, z towards the viewer) + roughness. A drawn impostor is a quad turned to the frame nearest the direction to the
// viewer (in the object's own space, so turned objects pick the right view), its texture that frame.
//
// It is drawn through the shader-graph machinery (SGProgram / SGBinding with a vertex part): lit.vert / shadow.vert
// place the card (MDB_IMPOSTOR, the camera or light from inverse(view-projection): a position for perspective views,
// a direction for orthographic ones), lit.frag lights the atlas texel as a surface with a tangent-space normal, and the
// depth pre-pass and every shadow pass alpha-test it with the same programs (the card faces the light there).
// Baked on the GL thread the first time a part asks (Scene::BuildDrawList) (Get); kept while used.

#include <glm/glm.hpp>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class Renderable;
    class Texture2D;
    struct Material;
    struct SGBinding;

    struct ImpostorAtlas {
        int Frames = 8;                        // views per side of the square (Frames x Frames)
        int FrameSize = 160;                   // pixels per view
        glm::vec3 Center{ 0.0f };              // the geometry's bounding sphere (its own space)
        float Radius = 1.0f;
        std::shared_ptr<Texture2D> Albedo, Normal;
        std::shared_ptr<SGBinding> Binding;    // what draw batches carry (DrawBatch::Graph)
        float BakeMs = 0.0f;
        bool FromCache = false;                // read from Library/ImpostorCache instead of drawn
    };

    namespace Impostors {
        void SetShaderDir(const std::string& dir);        // where impostor_bake.* are (SceneRenderer sets it)
        // Disk cache of bakes (Library/ImpostorCache, set by ResourceLibrary; "" = off): an atlas is read from there (no
        // drawing; its empty texels are filled on the worker as usual) when the geometry has a CacheKey and its parts'
        // looks (colour, roughness, alpha, the albedo texture's contents) match; else baked and written there
        void SetCacheDir(const std::string& dir);
        int CacheLoads();                                  // atlases read from the cache since start
        // The atlas of a geometry drawn with these materials (one per submesh; empty = its own). Null while it is being
        // baked (asked the first time: drawn and read back now, on the GL thread, a few ms; its empty texels filled on a
        // worker thread; the textures made when that is done; one new bake a frame) or if it can't be (no shaders, an
        // empty geometry): the caller draws the object whole then.
        std::shared_ptr<const ImpostorAtlas> Get(const std::shared_ptr<Renderable>& geometry, const std::vector<const Material*>& materials);
        const std::shared_ptr<Renderable>& Quad();         // the card: corners -1..1 in X / Y
        size_t Count();                                    // atlases kept
        int Baked();                                       // atlases baked since start
        void Clear();                                      // forget them (baked again on use)
        void NewFrame();                                   // SceneRenderer, each frame: one new bake may start a frame
        bool Baking();                                     // a bake is under way (its objects are drawn whole meanwhile)
        // The vertex and surface code the programs are made from (also for the shader tests)
        const std::string& VertexCode();
        const std::string& SurfaceCode();
        // A hemi-octahedral frame's direction (cell 0..frames-1 on each axis), as the shaders work it out
        glm::vec3 FrameDirection(int x, int y, int frames);
    }
}
