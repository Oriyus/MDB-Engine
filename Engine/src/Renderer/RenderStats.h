#pragma once
#include <cstdint>

namespace Engine {

    // Counters for the frame being drawn. Reset() runs at the start of every frame and keeps the
    // finished frame's numbers in LastFrame (what scripts and the game read).
    // The finished frame's numbers (RenderStats::LastFrame). Outside RenderStats: clang won't use a nested type's
    // default member initializers in a static member of the enclosing class
    struct RenderCounts { uint32_t DrawCalls = 0, Triangles = 0, Instances = 0, Culled = 0, ShadowSkipped = 0, StaticBatches = 0, StaticMerged = 0, Particles = 0, Decals = 0, Foliage = 0, LodReduced = 0, LodCulled = 0, TerrainLodReduced = 0, Lights = 0, LightsVisible = 0, LightsPerCluster = 0, ShadowedLights = 0, AtlasLights = 0, AtlasSmallest = 0, AtlasLargest = 0, AtlasUsed = 0, SunCascades = 0, SunCascadesDrawn = 0, Probes = 0, ProbeBakes = 0, ProbeCacheLoads = 0, OcclusionTested = 0, OcclusionCulled = 0, OcclusionPhase0 = 0, OcclusionPhase1 = 0, ShadowCastersTested = 0, ShadowCastersCulled = 0, ScreenReflections = 0, ParticleMotion = 0, SceneColorCopies = 0, AtlasLightsHidden = 0, AtlasLightsStill = 0, AtlasLightsDrawn = 0, TerrainLodMorphing = 0, GpuSceneParts = 0, GpuSceneDrawn = 0, GpuSceneCasters = 0, DecalsOnGlass = 0, LightVolumes = 0, LightVolumePoints = 0, SkyBakes = 0, GpuParticles = 0, Trails = 0, ParallaxParts = 0, Clouds = 0, CloudShadows = 0, TerrainGraphLayers = 0, CausticVolumes = 0, Impostors = 0, SortedEmitters = 0, LitParticles = 0, LightmappedParts = 0, DepthOfField = 0, MotionBlur = 0, OITLayers = 0, ParticleShadows = 0, ProbeFaces = 0; };

    struct RenderStats {
        using Counts = RenderCounts;

        static inline uint32_t DrawCalls = 0;
        static inline uint32_t Triangles = 0;
        static inline uint32_t Instances = 0;     // objects drawn by instanced calls (camera + shadow passes)
        static inline uint32_t Culled = 0;        // objects outside the camera view, not drawn by it
        static inline uint32_t ShadowSkipped = 0; // (caster, shadow view) pairs skipped: outside that light's view or reach
        static inline uint32_t StaticBatches = 0; // merged static meshes drawn this frame (Scene::BuildStaticBatches)
        static inline uint32_t StaticMerged = 0;  // objects they replace
        static inline uint32_t Particles = 0;     // particles drawn this frame
        static inline uint32_t Decals = 0;        // decals drawn this frame
        static inline uint32_t DecalsOnGlass = 0; // of them, also drawn onto see-through surfaces
        static inline uint32_t ParticleMotion = 0; // particles drawn with motion vectors that moved since last frame
        static inline uint32_t SceneColorCopies = 0; // copies of the picture for Scene Color nodes (one per view that needs it)
        static inline uint32_t OITLayers = 0;        // see-through batches drawn order-independently (PostSettings::OIT)
        static inline uint32_t ParticleShadows = 0;  // emitters drawn into sun shadow cascades (once per cascade)
        static inline uint32_t ProbeFaces = 0;       // cube faces captured this frame for realtime reflection probes
        static inline uint32_t Foliage = 0;       // grass / flower clumps drawn this frame (FoliageRenderer)
        static inline uint32_t LodReduced = 0;    // mesh renderers drawn at a coarser level of detail
        static inline uint32_t LodCulled = 0;     // mesh renderers beyond their cull distance
        static inline uint32_t TerrainLodReduced = 0;   // terrain chunks drawn at a coarser level of detail
        static inline uint32_t TerrainGraphLayers = 0;  // terrain layers drawn by shader graphs (visible terrains whose layer program built)
        static inline uint32_t Lights = 0;        // point lights (LightClusters)
        static inline uint32_t LightsVisible = 0; // ... whose reach the camera sees (in at least one cluster)
        static inline uint32_t LightsPerCluster = 0;   // the most in one cluster
        static inline uint32_t ShadowedLights = 0;   // lights with shadows (sharp cubes + atlas)
        static inline uint32_t AtlasLights = 0;      // lights with squares in the shadow atlas
        static inline uint32_t TerrainLodMorphing = 0; // terrain chunks sliding between levels this frame
        static inline uint32_t AtlasLightsHidden = 0; // of them, not redrawn because nothing seen is within their reach
        static inline uint32_t AtlasLightsStill = 0;  // of them, still and with nothing changed in reach: not redrawn (PointStaticInterval)
        static inline uint32_t AtlasLightsDrawn = 0;  // atlas lights whose squares were drawn this frame
        static inline uint32_t AtlasSmallest = 0, AtlasLargest = 0;   // their squares, texels across
        static inline uint32_t AtlasUsed = 0;        // share of the atlas handed out, per mille
        static inline uint32_t SunCascades = 0, SunCascadesDrawn = 0;   // sun cascades in use, and redrawn (the rest were cached)
        static inline uint32_t Probes = 0, ProbeBakes = 0;   // reflection probes the camera uses, and probes captured this frame
        static inline uint32_t ProbeCacheLoads = 0;          // probes taken from saved captures this frame
        static inline uint32_t CausticVolumes = 0;   // waters casting caustics in the camera's view
        static inline uint32_t LightVolumes = 0, LightVolumePoints = 0;   // light probe volumes the camera uses, points baked this frame
        static inline uint32_t Clouds = 0;           // volumetric clouds marched this frame (1 / 0)
        static inline uint32_t CloudShadows = 0;     // the cloud shadow map made this frame (1 / 0)
        static inline uint32_t SkyBakes = 0;         // physical sky bakes this frame (the ambient light from the atmosphere)
        static inline uint32_t GpuParticles = 0;     // particles drawn this frame by GPU emitters (as last read back)
        static inline uint32_t Trails = 0;           // trail ribbons drawn this frame
        static inline uint32_t SortedEmitters = 0;   // GPU emitters sorted back to front this frame
        static inline uint32_t LitParticles = 0;     // particles drawn lit by the scene (GPU ones as last read back)
        static inline uint32_t ParallaxParts = 0;    // mesh parts with parallax occlusion in this frame's draw list (not GPU-scene members)
        static inline uint32_t LightmappedParts = 0; // mesh parts drawn with a lightmap this frame (not GPU-scene members)
        static inline uint32_t Impostors = 0;        // objects drawn as their impostor card this frame (Renderer/Impostor)
        // GPU occlusion culling (Renderer/OcclusionCulling; counts from a few frames ago, read back without waiting): opaque
        // parts tested, left out of the lit pass, drawn into the pre-pass by phase 0 and found by phase 1
        static inline uint32_t OcclusionTested = 0, OcclusionCulled = 0, OcclusionPhase0 = 0, OcclusionPhase1 = 0;
        // The GPU scene (Renderer/GpuScene): its parts, those the lit pass drew and part x shadow view pairs drawn (a few frames late)
        static inline uint32_t GpuSceneParts = 0, GpuSceneDrawn = 0, GpuSceneCasters = 0;
        // Sun shadow caster culling (OcclusionCulling::CullShadows; a few frames ago): (caster, cascade) pairs tested / left out
        static inline uint32_t ShadowCastersTested = 0, ShadowCastersCulled = 0;
        static inline uint32_t ScreenReflections = 0;        // 1 = the lit pass traced screen-space reflections this frame
        static inline uint32_t DepthOfField = 0;             // 1 = depth of field ran this frame (CameraEffects)
        static inline uint32_t MotionBlur = 0;               // 1 = motion blur ran this frame
        // Render scale (SceneRenderer::RenderScale / Dynamic) of the latest Rendered frame: kept, not reset per frame
        static inline float RenderScale = 1.0f;
        static inline uint32_t RenderWidth = 0, RenderHeight = 0, OutputWidth = 0, OutputHeight = 0;
        static inline float GpuFrameMs = 0.0f;               // its measured GPU time (0 = not known)
        static inline Counts LastFrame;

        // Everything counted so far this frame (and the kept render scale figures), to put back after a draw that
        // shouldn't count: the editor's second view (SceneRenderer::Secondary)
        struct Saved { Counts C; float Scale = 1.0f, Gpu = 0.0f; uint32_t RW = 0, RH = 0, OW = 0, OH = 0; };
        static Saved Save() {
            Saved s;
            s.C = {DrawCalls, Triangles, Instances, Culled, ShadowSkipped, StaticBatches, StaticMerged, Particles, Decals, Foliage, LodReduced, LodCulled, TerrainLodReduced, Lights, LightsVisible, LightsPerCluster, ShadowedLights, AtlasLights, AtlasSmallest, AtlasLargest, AtlasUsed, SunCascades, SunCascadesDrawn, Probes, ProbeBakes, ProbeCacheLoads, OcclusionTested, OcclusionCulled, OcclusionPhase0, OcclusionPhase1, ShadowCastersTested, ShadowCastersCulled, ScreenReflections, ParticleMotion, SceneColorCopies, AtlasLightsHidden, AtlasLightsStill, AtlasLightsDrawn, TerrainLodMorphing, GpuSceneParts, GpuSceneDrawn, GpuSceneCasters, DecalsOnGlass, LightVolumes, LightVolumePoints, SkyBakes, GpuParticles, Trails, ParallaxParts, Clouds, CloudShadows, TerrainGraphLayers, CausticVolumes, Impostors, SortedEmitters, LitParticles, LightmappedParts, DepthOfField, MotionBlur, OITLayers, ParticleShadows, ProbeFaces };
            s.Scale = RenderScale; s.Gpu = GpuFrameMs; s.RW = RenderWidth; s.RH = RenderHeight; s.OW = OutputWidth; s.OH = OutputHeight;
            return s;
        }
        static void Restore(const Saved& s) {
            const Counts& c = s.C;
            DrawCalls = c.DrawCalls; Triangles = c.Triangles; Instances = c.Instances; Culled = c.Culled; ShadowSkipped = c.ShadowSkipped; StaticBatches = c.StaticBatches; StaticMerged = c.StaticMerged; Particles = c.Particles; Decals = c.Decals; Foliage = c.Foliage; LodReduced = c.LodReduced; LodCulled = c.LodCulled; TerrainLodReduced = c.TerrainLodReduced; Lights = c.Lights; LightsVisible = c.LightsVisible; LightsPerCluster = c.LightsPerCluster; ShadowedLights = c.ShadowedLights; AtlasLights = c.AtlasLights; AtlasSmallest = c.AtlasSmallest; AtlasLargest = c.AtlasLargest; AtlasUsed = c.AtlasUsed; SunCascades = c.SunCascades; SunCascadesDrawn = c.SunCascadesDrawn; Probes = c.Probes; ProbeBakes = c.ProbeBakes; ProbeCacheLoads = c.ProbeCacheLoads; OcclusionTested = c.OcclusionTested; OcclusionCulled = c.OcclusionCulled; OcclusionPhase0 = c.OcclusionPhase0; OcclusionPhase1 = c.OcclusionPhase1; ShadowCastersTested = c.ShadowCastersTested; ShadowCastersCulled = c.ShadowCastersCulled; ScreenReflections = c.ScreenReflections; ParticleMotion = c.ParticleMotion; SceneColorCopies = c.SceneColorCopies; AtlasLightsHidden = c.AtlasLightsHidden; AtlasLightsStill = c.AtlasLightsStill; AtlasLightsDrawn = c.AtlasLightsDrawn; TerrainLodMorphing = c.TerrainLodMorphing; GpuSceneParts = c.GpuSceneParts; GpuSceneDrawn = c.GpuSceneDrawn; GpuSceneCasters = c.GpuSceneCasters; DecalsOnGlass = c.DecalsOnGlass; LightVolumes = c.LightVolumes; LightVolumePoints = c.LightVolumePoints; SkyBakes = c.SkyBakes; GpuParticles = c.GpuParticles; Trails = c.Trails; ParallaxParts = c.ParallaxParts; Clouds = c.Clouds; CloudShadows = c.CloudShadows; TerrainGraphLayers = c.TerrainGraphLayers; CausticVolumes = c.CausticVolumes; Impostors = c.Impostors; SortedEmitters = c.SortedEmitters; LitParticles = c.LitParticles; LightmappedParts = c.LightmappedParts; DepthOfField = c.DepthOfField; MotionBlur = c.MotionBlur; OITLayers = c.OITLayers; ParticleShadows = c.ParticleShadows; ProbeFaces = c.ProbeFaces;
            RenderScale = s.Scale; GpuFrameMs = s.Gpu; RenderWidth = s.RW; RenderHeight = s.RH; OutputWidth = s.OW; OutputHeight = s.OH;
        }

        static void Reset() {
            LastFrame = { DrawCalls, Triangles, Instances, Culled, ShadowSkipped, StaticBatches, StaticMerged, Particles, Decals, Foliage, LodReduced, LodCulled, TerrainLodReduced, Lights, LightsVisible, LightsPerCluster, ShadowedLights, AtlasLights, AtlasSmallest, AtlasLargest, AtlasUsed, SunCascades, SunCascadesDrawn, Probes, ProbeBakes, ProbeCacheLoads, OcclusionTested, OcclusionCulled, OcclusionPhase0, OcclusionPhase1, ShadowCastersTested, ShadowCastersCulled, ScreenReflections, ParticleMotion, SceneColorCopies, AtlasLightsHidden, AtlasLightsStill, AtlasLightsDrawn, TerrainLodMorphing, GpuSceneParts, GpuSceneDrawn, GpuSceneCasters, DecalsOnGlass, LightVolumes, LightVolumePoints, SkyBakes, GpuParticles, Trails, ParallaxParts, Clouds, CloudShadows, TerrainGraphLayers, CausticVolumes, Impostors, SortedEmitters, LitParticles, LightmappedParts, DepthOfField, MotionBlur, OITLayers, ParticleShadows, ProbeFaces };
            DrawCalls = 0; Triangles = 0; Instances = 0; Culled = 0; ShadowSkipped = 0; StaticBatches = 0; StaticMerged = 0; Particles = 0; Decals = 0; DecalsOnGlass = 0; Foliage = 0; LodReduced = 0; LodCulled = 0; TerrainLodReduced = 0; Lights = 0; LightsVisible = 0; LightsPerCluster = 0;
            ShadowedLights = 0; AtlasLights = 0; AtlasSmallest = 0; AtlasLargest = 0; AtlasUsed = 0; SunCascades = 0; SunCascadesDrawn = 0; Probes = 0; ProbeBakes = 0; ProbeCacheLoads = 0; OcclusionTested = 0; OcclusionCulled = 0; OcclusionPhase0 = 0; OcclusionPhase1 = 0; ShadowCastersTested = 0; ShadowCastersCulled = 0; ScreenReflections = 0; ParticleMotion = 0; SceneColorCopies = 0; AtlasLightsHidden = 0; AtlasLightsStill = 0; AtlasLightsDrawn = 0; TerrainLodMorphing = 0; GpuSceneParts = 0; GpuSceneDrawn = 0; GpuSceneCasters = 0; LightVolumes = 0; LightVolumePoints = 0; SkyBakes = 0; GpuParticles = 0; Trails = 0; ParallaxParts = 0; Clouds = 0; CloudShadows = 0; TerrainGraphLayers = 0; CausticVolumes = 0; Impostors = 0; SortedEmitters = 0; LitParticles = 0; LightmappedParts = 0; DepthOfField = 0; MotionBlur = 0; OITLayers = 0; ParticleShadows = 0; ProbeFaces = 0;
        }
    };

} // namespace Engine
