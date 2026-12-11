// Lua bindings: scene.*, prefab.*, lightmaps.*, queries (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindSceneApi() {
        sol::state& lua = *Lua;
        (void)lua;
        // ---- scene
        sol::table scene = lua.create_named_table("scene");
        scene.set_function("find", [this](const std::string& name) -> sol::optional<ScriptEntity> {
            auto& reg = ActiveScene->Registry();
            for (auto h : reg.view<TagComponent>())
                if (reg.get<TagComponent>(h).Tag == name) return Wrap(h);
            return sol::nullopt;
        });
        scene.set_function("find_all", [this](const std::string& name) {
            auto& reg = ActiveScene->Registry();
            sol::table out = Lua->create_table();
            int n = 1;
            for (auto h : reg.view<TagComponent>())
                if (reg.get<TagComponent>(h).Tag == name) out[n++] = Wrap(h);
            return out;
        });
        scene.set_function("spawn", [this](sol::optional<std::string> name, sol::optional<glm::vec3> pos) {
            Entity e = ActiveScene->CreateEntity(name.value_or("Entity"));
            if (pos) e.Get<TransformComponent>().Position = *pos;
            return Wrap(e.GetHandle());
        });
        // A one-shot effect: an entity with a preset emitter that bursts `count` particles and removes itself
        // when they are gone. scene.spawn_particles(pos, "Sparks") or (pos, { preset = "Sparks", count = 30 })
        scene.set_function("spawn_particles", [this](const glm::vec3& pos, sol::object opts) {
            std::string preset = "Sparks";
            int count = -1;
            if (opts.is<std::string>()) preset = opts.as<std::string>();
            else if (opts.is<sol::table>()) {
                sol::table t = opts.as<sol::table>();
                preset = t.get<sol::optional<std::string>>("preset").value_or(preset);
                count = t.get<sol::optional<int>>("count").value_or(count);
            }
            Entity e = ActiveScene->CreateEntity(preset + " burst");
            e.Get<TransformComponent>().Position = pos;
            auto& pe = e.Add<ParticleEmitterComponent>();
            if (!ApplyParticlePreset(pe, preset)) throw std::runtime_error("unknown particle preset \"" + preset + "\"");
            pe.Emitting = false;
            pe.Burst = count >= 0 ? count : (pe.Burst > 0 ? pe.Burst : 30);
            pe.DestroyWhenDone = true;
            e.Add<TransientComponent>();        // an effect: never saved
            return Wrap(e.GetHandle());
        });
        // A prefab instance ("coin" or "Prefabs/coin.json"). nil (and a warning) if the prefab is missing.
        scene.set_function("spawn_prefab", [this](const std::string& name, sol::optional<glm::vec3> pos) -> sol::optional<ScriptEntity> {
            if (!Prefabs) return sol::nullopt;
            Entity e = Prefabs->Instantiate(*ActiveScene, PrefabLibrary::Resolve(name));
            if (!e) return sol::nullopt;
            if (pos) e.Get<TransformComponent>().Position = *pos;
            return Wrap(e.GetHandle());
        });
        // Prefab links and files (Scene/Prefab.h): editor tools and tests. prefab.info(e) = { path, node, nested =
        // { prefab, ref, inner } } or nil; save writes e and its children as a prefab (nesting instances of other
        // prefabs) and links them; apply writes e's instance back and updates the others (returns how many)
        sol::table prefabT = lua.create_named_table("prefab");
        auto live = [](const ScriptEntity& se) {
            if (!se.Valid()) throw std::runtime_error("entity no longer exists");
            return Entity(se.Handle, se.Owner);
        };
        prefabT.set_function("info", [this, live](const ScriptEntity& se) -> sol::object {
            Entity e = live(se);
            if (!Prefabs || !e.Has<PrefabComponent>()) return sol::make_object(*Lua, sol::lua_nil);
            nlohmann::json j = { { "path", e.Get<PrefabComponent>().Path }, { "node", std::to_string(e.Get<PrefabComponent>().Node) },
                                 { "modified", Prefabs->IsModified(e) }, { "overrides", Prefabs->ListOverrides(e) } };
            const nlohmann::json n = Prefabs->NestedInfo(e);
            if (n.is_object()) j["nested"] = { { "prefab", n.value("prefab", std::string()) },
                                               { "ref", std::to_string(n.value("ref", uint64_t(0))) },
                                               { "inner", std::to_string(n.value("inner", uint64_t(0))) } };
            return FromJson(j);
        });
        prefabT.set_function("save", [this, live](const ScriptEntity& se, const std::string& name) {
            return Prefabs && Prefabs->Save(live(se), PrefabLibrary::Resolve(name));
        });
        prefabT.set_function("apply", [this, live](const ScriptEntity& se) {
            return Prefabs ? Prefabs->Apply(*ActiveScene, live(se)) : -1;
        });
        prefabT.set_function("revert", [this, live](const ScriptEntity& se) { return Prefabs && Prefabs->Revert(live(se)); });
        prefabT.set_function("nests", [this](const std::string& a, const std::string& b) {
            return Prefabs && Prefabs->DependsOn(PrefabLibrary::Resolve(a), PrefabLibrary::Resolve(b));
        });
        scene.set_function("time", [this]() { return Time; });
        // A ripple ring spreading from pos over water whose shader graph has a Ripple Rings node (strength 1 = normal)
        scene.set_function("ripple", [this](const glm::vec3& pos, sol::optional<float> strength) {
            ActiveScene->AddRipple(pos, std::max(strength.value_or(1.0f), 0.0f));
        });
        scene.set_function("real_time", [this]() { return RealTime; });
        scene.set_function("real_dt", [this]() { return RealDt; });
        scene.set_function("time_scale", [this](sol::optional<float> v) {
            if (v) TimeScale = std::clamp(*v, 0.0f, 10.0f);
            return TimeScale;
        });
        // A freeze-frame: the game runs at `scale` for `seconds` of real time (the longer and slower of overlapping ones)
        scene.set_function("hitstop", [this](float seconds, sol::optional<float> scale) {
            const float s = std::clamp(scale.value_or(0.05f), 0.0f, 1.0f);
            if (seconds <= 0.0f) return;
            if (HitStopLeft <= 0.0f) HitStopScale = s;
            else HitStopScale = std::min(HitStopScale, s);
            HitStopLeft = std::max(HitStopLeft, seconds);
        });
        scene.set_function("restart", [this]() { RestartRequested = true; });   // the app does Stop + Play next frame
        scene.set_function("quit", [this]() { QuitRequested = true; });         // the app closes (editor: stops Play)
        // "windows", "linux", "macos" or "web" (the web build lacks a few desktop features: compute, Scene Color, particle
        // motion vectors; Linux / macOS: no minidumps, no IME composition, no XInput rumble)
#if defined(__EMSCRIPTEN__)
        scene.set_function("platform", []() { return std::string("web"); });
#elif defined(_WIN32)
        scene.set_function("platform", []() { return std::string("windows"); });
#elif defined(__APPLE__)
        scene.set_function("platform", []() { return std::string("macos"); });
#else
        scene.set_function("platform", []() { return std::string("linux"); });
#endif
        // the last finished frame: { draw_calls, triangles, instances, culled }
        // Capture every reflection probe again next frame (after changing the time of day, opening a door...)
        scene.set_function("bake_probes", [this]() {
            if (!ActiveScene) return;
            for (auto [e, p] : ActiveScene->Registry().view<ReflectionProbeComponent>().each()) p.BakeRequest++;
        });
        // ---- Baked lighting (Renderer/Lightmap): lightmaps.bake{ file, texels_per_metre, samples, bounces, page_size }
        // starts a bake (the renderer runs it on a worker; file default Lightmaps/<level>.lightmap), baking() / progress()
        // / cancel(), info(), enabled([on]), load(file | ""), has(e), at(e, u, v) = the light at u, v (0..1) of the
        // entity's unwrap (nil without a lightmap)
        {
            sol::table lm = Lua->create_named_table("lightmaps");
            lm.set_function("bake", [this](sol::optional<sol::table> opts) {
                if (!ActiveScene) return;
                Scene& s = *ActiveScene;
                std::string file;
                if (opts) {
                    static const std::set<std::string> known = { "file", "texels_per_metre", "samples", "bounces", "page_size", "shadowmask", "directional" };
                    for (auto& [k, v] : *opts)
                        if (!k.is<std::string>() || !known.count(k.as<std::string>()))
                            throw std::runtime_error("lightmaps.bake: unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
                    file = opts->get<sol::optional<std::string>>("file").value_or("");
                    s.Lightmap.TexelsPerMetre = std::clamp(opts->get<sol::optional<float>>("texels_per_metre").value_or(s.Lightmap.TexelsPerMetre), 0.25f, 128.0f);
                    s.Lightmap.Samples = std::clamp(opts->get<sol::optional<int>>("samples").value_or(s.Lightmap.Samples), 1, 8192);
                    s.Lightmap.Bounces = std::clamp(opts->get<sol::optional<int>>("bounces").value_or(s.Lightmap.Bounces), 0, 8);
                    s.Lightmap.PageSize = std::clamp(opts->get<sol::optional<int>>("page_size").value_or(s.Lightmap.PageSize), 128, 4096);
                    s.Lightmap.Shadowmask = opts->get<sol::optional<bool>>("shadowmask").value_or(s.Lightmap.Shadowmask);
                    s.Lightmap.Directional = opts->get<sol::optional<bool>>("directional").value_or(s.Lightmap.Directional);
                }
                if (file.empty()) {
                    std::string level = Host ? Host->CurrentLevel() : std::string();
                    level = std::filesystem::path(level).stem().string();
                    file = "Lightmaps/" + (level.empty() ? std::string("scene") : level) + ".lightmap";
                }
                s.LightmapBake.Out = file;
                s.LightmapBake.Request++;
                s.LightmapBake.Running = true;          // (until the renderer has looked: baking() is true at once)
                s.LightmapBake.Progress = 0.0f;
            });
            lm.set_function("baking", [this]() { return ActiveScene && ActiveScene->LightmapBake.Running; });
            lm.set_function("progress", [this]() { return ActiveScene ? ActiveScene->LightmapBake.Progress : 0.0f; });
            lm.set_function("cancel", [this]() { if (ActiveScene) ActiveScene->LightmapBake.Cancel++; });
            lm.set_function("enabled", [this](sol::optional<bool> on) {
                if (!ActiveScene) return false;
                if (on) ActiveScene->Lightmap.Enabled = *on;
                return ActiveScene->Lightmap.Enabled;
            });
            // Use the bake's light directions on normal maps (and bake them next time); returns the setting
            lm.set_function("directional", [this](sol::optional<bool> on) {
                if (!ActiveScene) return false;
                if (on) ActiveScene->Lightmap.Directional = *on;
                return ActiveScene->Lightmap.Directional;
            });
            lm.set_function("load", [this](const std::string& file) { if (ActiveScene) ActiveScene->Lightmap.File = file; });
            lm.set_function("info", [this](sol::this_state ts) {
                sol::state_view L(ts);
                sol::table t = L.create_table();
                if (!ActiveScene) return t;
                const Scene& s = *ActiveScene;
                t["file"] = s.Lightmap.File;
                t["enabled"] = s.Lightmap.Enabled;
                t["texels_per_metre"] = s.Lightmap.TexelsPerMetre;
                t["samples"] = s.Lightmap.Samples;
                t["bounces"] = s.Lightmap.Bounces;
                t["page_size"] = s.Lightmap.PageSize;
                t["shadowmask"] = s.Lightmap.Shadowmask;
                t["directional"] = s.Lightmap.Directional;
                t["loaded"] = (bool)s.Lightmaps;
                t["error"] = s.LightmapError;
                t["bake_error"] = s.LightmapBake.Error;
                t["bakes"] = s.LightmapBake.Finished;
                t["status"] = s.LightmapBake.Status;
                if (s.Lightmaps) {
                    t["pages"] = s.Lightmaps->PageCount;
                    t["objects"] = (int)s.Lightmaps->Entries.size();
                    t["geometries"] = (int)s.Lightmaps->Unwraps.size();
                    t["seconds"] = s.Lightmaps->Seconds;
                    t["baked_texels_per_metre"] = s.Lightmaps->TexelsPerMetre;
                    t["sun_mask"] = s.Lightmaps->SunMask;
                    t["mask_lights"] = (int)s.Lightmaps->MaskLamps.size();
                    t["directions"] = s.Lightmaps->DirLayer() > 0;
                }
                return t;
            });
            // the mean light over the entity's square (nil without one)
            lm.set_function("mean", [this](const ScriptEntity& e) -> sol::optional<glm::vec3> {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Lightmaps) return sol::nullopt;
                const auto* id = ActiveScene->Registry().try_get<IDComponent>(e.Handle);
                if (!id) return sol::nullopt;
                const LightmapSet& set = *ActiveScene->Lightmaps;
                const auto it = set.Entries.find(id->ID);
                if (it == set.Entries.end()) return sol::nullopt;
                const glm::vec4 r = it->second.Rect * (float)set.PageSize;
                glm::vec3 sum(0.0f); int n = 0;
                for (int y = (int)r.w; y < (int)(r.w + r.y); y++)
                    for (int x = (int)r.z; x < (int)(r.z + r.x); x++) { sum += set.Texel(it->second.Page, x, y); n++; }
                return n ? sum / (float)n : glm::vec3(0.0f);
            });
            // The shadowmask over the entity's square: the mean sun visibility and each mask lamp's (nil without a lightmap)
            lm.set_function("mask_mean", [this](const ScriptEntity& e) -> sol::optional<sol::table> {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Lightmaps) return sol::nullopt;
                const auto* id = ActiveScene->Registry().try_get<IDComponent>(e.Handle);
                if (!id) return sol::nullopt;
                const LightmapSet& set = *ActiveScene->Lightmaps;
                const auto it = set.Entries.find(id->ID);
                if (it == set.Entries.end()) return sol::nullopt;
                const glm::vec4 r = it->second.Rect * (float)set.PageSize;
                glm::vec4 sum(0.0f); int n = 0;
                for (int y = (int)r.w; y < (int)(r.w + r.y); y++)
                    for (int x = (int)r.z; x < (int)(r.z + r.x); x++) { sum += set.Mask(it->second.Page, x, y); n++; }
                if (n) sum /= (float)n;
                return Lua->create_table_with("sun", sum.x, "lamp1", sum.y, "lamp2", sum.z, "lamp3", sum.w);
            });
            // A lamp's shadowmask channel in the loaded bake: 1..3, 0 = none
            lm.set_function("mask_channel", [this](const ScriptEntity& e) {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Lightmaps) return 0;
                const auto* id = ActiveScene->Registry().try_get<IDComponent>(e.Handle);
                return id ? ActiveScene->Lightmaps->MaskChannel(id->ID) : 0;
            });
            lm.set_function("has", [this](const ScriptEntity& e) {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Registry().all_of<MeshRendererComponent>(e.Handle)) return false;
                return ActiveScene->LightmapFor(e.Handle, ActiveScene->Registry().get<MeshRendererComponent>(e.Handle)).Geometry != nullptr;
            });
            lm.set_function("at", [this](const ScriptEntity& e, float u, float v) -> sol::optional<glm::vec3> {
                if (!ActiveScene || !e.Valid() || !ActiveScene->Lightmaps) return sol::nullopt;
                const auto* id = ActiveScene->Registry().try_get<IDComponent>(e.Handle);
                if (!id) return sol::nullopt;
                const LightmapSet& set = *ActiveScene->Lightmaps;
                const auto it = set.Entries.find(id->ID);
                if (it == set.Entries.end()) return sol::nullopt;
                const glm::vec2 p = (glm::clamp(glm::vec2(u, v), 0.0f, 1.0f) * glm::vec2(it->second.Rect) + glm::vec2(it->second.Rect.z, it->second.Rect.w)) * (float)set.PageSize;
                return set.Texel(it->second.Page, (int)p.x, (int)p.y);
            });
        }
        // Impostor atlases kept and baked so far (Renderer/Impostor)
        scene.set_function("impostors", [this]() {
            return Lua->create_table_with("atlases", (int)Impostors::Count(), "baked", Impostors::Baked(), "cached", Impostors::CacheLoads());
        });
        // Forget generated levels of detail and impostor atlases: asked for again, they come from Library's caches (tests)
        scene.set_function("clear_generated", [this]() {
            if (Resources.ClearGenerated) Resources.ClearGenerated();
        });
        // How a texture is stored: "bc5" (a normal map), "bc7", "rgba8" (or still being compressed: "compressing"), nil = no such
        // texture. name as scene files give it ("texture:x.png", "normal:x.png", "checker").
        scene.set_function("texture_format", [this](const std::string& name) -> sol::optional<std::string> {
            auto t = Resources.FindTexture ? Resources.FindTexture(name) : nullptr;
            if (!t || t->GetID() == 0) return sol::nullopt;
            if (t->IsCompressing()) return std::string("compressing");
            return std::string(t->IsBC5() ? "bc5" : t->IsCompressed() ? "bc7" : "rgba8");
        });
        // The texture cache (Library/TextureCache): { entries, bytes, limit (bytes, 0 = none), pruned (removed this run) };
        // a number sets the limit in MB first (tests; it lasts the run)
        scene.set_function("texture_cache", [this](sol::optional<double> limitMb) {
            if (limitMb) TextureCompress::SetCacheLimit((uint64_t)(std::max(*limitMb, 0.0) * 1048576.0));
            const TextureCompress::CacheStats s = TextureCompress::GetCacheStats();
            return Lua->create_table_with("entries", (int)s.Entries, "bytes", (double)s.Bytes, "limit", (double)s.Limit, "pruned", (int)s.Pruned);
        });
        scene.set_function("render_stats", [this]() {
            const auto& c = RenderStats::LastFrame;
            sol::table t = Lua->create_table_with("draw_calls", c.DrawCalls, "triangles", c.Triangles,
                "instances", c.Instances, "culled", c.Culled, "shadow_skipped", c.ShadowSkipped, "particles", c.Particles,
                "static_batches", c.StaticBatches, "static_merged", c.StaticMerged, "decals", c.Decals, "decals_on_glass", c.DecalsOnGlass, "particle_motion", c.ParticleMotion, "scene_color_copies", c.SceneColorCopies, "atlas_lights_hidden", c.AtlasLightsHidden, "atlas_lights_still", c.AtlasLightsStill, "atlas_lights_drawn", c.AtlasLightsDrawn, "terrain_lod_morphing", c.TerrainLodMorphing, "foliage", c.Foliage,
                "lod_reduced", c.LodReduced, "lod_culled", c.LodCulled, "terrain_lod_reduced", c.TerrainLodReduced, "terrain_graph_layers", c.TerrainGraphLayers,
                "lights", c.Lights, "lights_visible", c.LightsVisible, "lights_per_cluster", c.LightsPerCluster,
                "shadowed_lights", c.ShadowedLights, "atlas_lights", c.AtlasLights, "atlas_smallest", c.AtlasSmallest,
                "atlas_largest", c.AtlasLargest, "atlas_used", c.AtlasUsed / 1000.0,
                "sun_cascades", c.SunCascades, "sun_cascades_drawn", c.SunCascadesDrawn,
                "probes", c.Probes, "probe_bakes", c.ProbeBakes, "probe_cache_loads", c.ProbeCacheLoads,
                "light_volumes", c.LightVolumes, "light_volume_points", c.LightVolumePoints, "sky_bakes", c.SkyBakes, "gpu_particles", c.GpuParticles, "trails", c.Trails, "parallax_parts", c.ParallaxParts, "impostors", c.Impostors, "sorted_emitters", c.SortedEmitters, "lit_particles", c.LitParticles, "lightmapped_parts", c.LightmappedParts, "clouds", c.Clouds, "cloud_shadows", c.CloudShadows, "caustic_volumes", c.CausticVolumes,
                "occlusion_tested", c.OcclusionTested, "occlusion_culled", c.OcclusionCulled,
                "occlusion_phase0", c.OcclusionPhase0, "occlusion_phase1", c.OcclusionPhase1,
                "shadow_casters_tested", c.ShadowCastersTested, "shadow_casters_culled", c.ShadowCastersCulled,
                "screen_reflections", c.ScreenReflections != 0, "depth_of_field", c.DepthOfField != 0, "motion_blur", c.MotionBlur != 0, "oit_layers", c.OITLayers, "particle_shadows", c.ParticleShadows, "probe_faces", c.ProbeFaces,
                "gpu_scene_parts", c.GpuSceneParts, "gpu_scene_drawn", c.GpuSceneDrawn, "gpu_scene_casters", c.GpuSceneCasters);
            t["render_scale"] = RenderStats::RenderScale;          // the latest Rendered frame (kept)
            t["render_width"] = RenderStats::RenderWidth;
            t["render_height"] = RenderStats::RenderHeight;
            t["output_width"] = RenderStats::OutputWidth;
            t["output_height"] = RenderStats::OutputHeight;
            t["gpu_frame_ms"] = RenderStats::GpuFrameMs;
            return t;
        });
        // Render scale over the app's (Scene::ResolutionOverride; cleared when the scripts stop): render_scale(s)
        // fixes it (0.5 .. 1; nil = back to the app's), returns the scale the last frame used
        scene.set_function("render_scale", [this](sol::variadic_args va) {     // (variadic: an explicit nil must count)
            if (va.size() > 0) {
                const sol::object s = va[0];
                if (s.get_type() == sol::type::lua_nil) ActiveScene->ResolutionOverride.Scale = -1.0f;
                else if (s.get_type() == sol::type::number) ActiveScene->ResolutionOverride.Scale = std::clamp((float)s.as<double>(), 0.5f, 1.0f);
                else throw std::runtime_error("scene.render_scale: takes a number from 0.5 to 1, or nil");
            }
            return RenderStats::RenderScale;
        });
        // dynamic_resolution{ enabled, target_fps | target_ms, min_scale, max_scale }: the scale follows the GPU time;
        // returns the override as it stands (unset values: nil) and the scale, GPU time and sizes of the last frame
        scene.set_function("dynamic_resolution", [this](sol::optional<sol::table> t) {
            auto& o = ActiveScene->ResolutionOverride;
            if (t) {
                for (const auto& [k, v] : *t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    auto num = [&]() {
                        if (v.get_type() != sol::type::number) throw std::runtime_error("scene.dynamic_resolution: " + key + " takes a number");
                        return (float)v.as<double>();
                    };
                    if (key == "enabled") {
                        if (v.get_type() != sol::type::boolean) throw std::runtime_error("scene.dynamic_resolution: enabled takes true or false");
                        o.Dynamic = v.as<bool>() ? 1 : 0;
                    }
                    else if (key == "target_fps") o.TargetMs = 1000.0f / std::clamp(num(), 10.0f, 500.0f);
                    else if (key == "target_ms") o.TargetMs = std::clamp(num(), 0.1f, 100.0f);
                    else if (key == "min_scale") o.MinScale = std::clamp(num(), 0.5f, 1.0f);
                    else if (key == "max_scale") o.MaxScale = std::clamp(num(), 0.5f, 1.0f);
                    else throw std::runtime_error("scene.dynamic_resolution: unknown key '" + key + "'");
                }
            }
            sol::table r = Lua->create_table();
            if (o.Dynamic >= 0) r["enabled"] = o.Dynamic == 1;
            if (o.TargetMs > 0.0f) r["target_ms"] = o.TargetMs;
            if (o.MinScale > 0.0f) r["min_scale"] = o.MinScale;
            if (o.MaxScale > 0.0f) r["max_scale"] = o.MaxScale;
            r["scale"] = RenderStats::RenderScale;
            r["gpu_ms"] = RenderStats::GpuFrameMs;
            r["width"] = RenderStats::RenderWidth;
            r["height"] = RenderStats::RenderHeight;
            return r;
        });
        // Screen-space reflections (Scene::Reflections): sets what the table gives (enabled, intensity, max_distance,
        // max_roughness, thickness), returns the settings
        scene.set_function("reflections", [this](sol::optional<sol::table> t, sol::this_state s) {
            auto& r = ActiveScene->Reflections;
            if (t) {
                for (const auto& [k, v] : *t) {
                    const std::string key = k.as<std::string>();
                    if (key == "enabled") r.Enabled = v.as<bool>();
                    else if (key == "intensity") r.Intensity = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "max_distance") r.MaxDistance = std::clamp(v.as<float>(), 0.5f, 500.0f);
                    else if (key == "max_roughness") r.MaxRoughness = std::clamp(v.as<float>(), 0.05f, 1.0f);
                    else if (key == "thickness") r.Thickness = std::clamp(v.as<float>(), 0.01f, 10.0f);
                    else throw std::runtime_error("scene.reflections: unknown key '" + key + "' (enabled, intensity, max_distance, max_roughness, thickness)");
                }
            }
            sol::state_view L(s);
            return L.create_table_with("enabled", r.Enabled, "intensity", r.Intensity, "max_distance", r.MaxDistance,
                                       "max_roughness", r.MaxRoughness, "thickness", r.Thickness);
        });
        // Crash and hang reports (Core/CrashHandler): write one now, list them, the watchdog's limit
        {
            // DLC and mods (Core/Mounts): mounted folders that override and add asset files
            sol::table mods = lua.create_named_table("mods");
            auto mountTable = [this](const Mounts::Mount& m) {
                sol::table o = Lua->create_table();
                o["name"] = m.Name; o["title"] = m.Title; o["version"] = m.Version; o["folder"] = m.Folder;
                o["kind"] = m.Kind; o["priority"] = m.Priority; o["dlc"] = m.DlcApp;
                return o;
            };
            // list() -> { { name, title, version, folder, kind ("dlc" / "mod"), priority, dlc } }, highest priority first
            mods.set_function("list", [this, mountTable]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Mounts::Mount& m : Mounts::List()) out[i++] = mountTable(m);
                return out;
            });
            // mount(folder [, { name, priority, kind }]) -> name or nil, error: a folder (relative = to the project) laid
            // out like Assets/, with or without a mod.json. Files not loaded yet come from it; the database and string
            // tables are merged again; libraries in its Scripts/Lib load at the next Start.
            mods.set_function("mount", [this](const std::string& folder, sol::optional<sol::table> opts) -> std::tuple<sol::object, sol::object> {
                namespace fs = std::filesystem;
                fs::path p = fs::u8path(folder);
                if (p.is_relative()) p = fs::u8path(AssetDir) / ".." / p;
                std::error_code ec;
                if (!fs::is_directory(p, ec)) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, folder + " is not a folder") };
                Mounts::Mount m;
                const auto u = fs::weakly_canonical(p, ec).generic_u8string();
                const std::string dir(u.begin(), u.end());
                std::string err;
                if (!Mounts::ReadInfo(dir, m, &err)) {
                    if (!err.empty()) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "mod.json: " + err) };
                    m.Folder = dir;
                    m.Name = m.Title = fs::u8path(dir).filename().string();
                }
                if (opts) {
                    for (auto& [k, v] : *opts) {
                        const std::string key = k.as<std::string>();
                        if (key == "name") m.Name = v.as<std::string>();
                        else if (key == "priority") m.Priority = v.as<int>();
                        else if (key == "kind") m.Kind = v.as<std::string>();
                        else throw std::runtime_error("mods.mount: unknown option '" + key + "'");
                    }
                }
                if (!Mounts::Add(m)) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "'" + m.Name + "' is mounted already") };
                ENGINE_INFO("Mounted {} '{}' from {}", m.Kind, m.Title, m.Folder);
                Localization::Get().Refresh();
                RefreshDatabase();
                return { sol::make_object(*Lua, m.Name), sol::make_object(*Lua, sol::lua_nil) };
            });
            mods.set_function("unmount", [this](const std::string& name) {      // true if it was mounted
                const bool ok = Mounts::Remove(name);
                if (ok) { Localization::Get().Refresh(); RefreshDatabase(); }
                return ok;
            });
            // source(path) -> the name of the mount the asset comes from, nil = the project
            mods.set_function("source", [this](const std::string& path) -> sol::optional<std::string> {
                const std::string s = Mounts::Source(path);
                if (s.empty()) return sol::nullopt;
                return s;
            });
            mods.set_function("file", [this](const std::string& path) { return Mounts::File(AssetDir, path); });   // the file read for it
            mods.set_function("copies", [this](const std::string& path) {   // every mount's copy, lowest first
                sol::table out = Lua->create_table();
                int i = 1;
                for (const std::string& c : Mounts::Copies(path)) out[i++] = c;
                return out;
            });
            mods.set_function("revision", []() { return (double)Mounts::Revision(); });

            sol::table crash = lua.create_named_table("crash");
            crash.set_function("report", [](sol::optional<std::string> reason) -> sol::optional<std::string> {   // the .txt path, nil if none
                std::string p = CrashHandler::WriteReport(reason.value_or("Script report"));
                if (p.empty()) return sol::nullopt;
                return p;
            });
            crash.set_function("reports", [this]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const CrashHandler::ReportInfo& r : CrashHandler::Reports()) {
                    std::ifstream f(std::filesystem::u8path(r.Text));
                    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                    if (text.size() > 262144) text.resize(262144);
                    out[i++] = Lua->create_table_with("path", r.Text, "dump", r.Dump, "kind", r.Kind, "reason", r.Reason,
                                                      "time", r.Time, "text", text);
                }
                return out;
            });
            crash.set_function("folder", []() { return CrashHandler::ReportDir(); });
            crash.set_function("previous", []() -> sol::optional<std::string> {
                std::string p = CrashHandler::PreviousCrash();
                if (p.empty()) return sol::nullopt;
                return p;
            });
            crash.set_function("count", []() { return CrashHandler::ReportsThisRun(); });
            crash.set_function("hang_seconds", [this](sol::optional<float> s) {
                if (s) {
                    if (HangBefore < 0.0f) HangBefore = CrashHandler::HangSeconds();
                    CrashHandler::SetHangSeconds(std::max(*s, 0.0f));
                }
                return CrashHandler::HangSeconds();
            });
        }
        // Online services (Runtime/Online: Steam or the local backend): achievements and stats, cloud files, the overlay,
        // the player, rich presence, DLC. Events achievement_unlocked { id, name }, achievement_progress, overlay_changed.
        {
            sol::table ach = lua.create_named_table("achievements");
            auto entry = [this](const Online::Achievement& a) {
                sol::table t = Lua->create_table_with("id", a.Def.Id, "name", a.Def.Name, "description", a.Def.Description,
                                                      "hidden", a.Def.Hidden, "unlocked", a.Unlocked, "time", a.Time);
                if (!a.Def.Icon.empty()) t["icon"] = a.Def.Icon;
                if (!a.Def.Stat.empty()) { t["stat"] = a.Def.Stat; t["target"] = a.Def.Target; }
                if (a.Progress >= 0.0) t["progress"] = a.Progress;
                return t;
            };
            ach.set_function("unlock", [](const std::string& id) { return Online::Unlock(id); });
            ach.set_function("unlocked", [](const std::string& id) { return Online::IsUnlocked(id); });
            ach.set_function("clear", [](const std::string& id) { return Online::Clear(id); });
            ach.set_function("progress", [](const std::string& id, int current, int max) {
                return Online::IndicateProgress(id, (uint32_t)std::max(current, 0), (uint32_t)std::max(max, 0));
            });
            ach.set_function("list", [this, entry]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Online::Achievement& a : Online::Achievements()) out[i++] = entry(a);
                return out;
            });
            ach.set_function("get", [this, entry](const std::string& id) -> sol::object {
                for (const Online::Achievement& a : Online::Achievements()) if (a.Def.Id == id) return sol::make_object(*Lua, entry(a));
                return sol::make_object(*Lua, sol::lua_nil);
            });
            ach.set_function("stat", [](const std::string& id) -> sol::optional<double> {
                double v = 0.0;
                if (!Online::GetStat(id, v)) return sol::nullopt;
                return v;
            });
            ach.set_function("set_stat", [](const std::string& id, double v) { return Online::SetStat(id, v); });
            ach.set_function("add_stat", [](const std::string& id, double d) -> sol::optional<double> {   // the new value, nil if unknown
                double v = 0.0;
                if (!Online::GetStat(id, v) && !Online::StatDefs().empty()) return sol::nullopt;
                if (!Online::SetStat(id, v + d) || !Online::GetStat(id, v)) return sol::nullopt;
                return v;
            });
            ach.set_function("stats", [this]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Online::StatDef& s : Online::StatDefs()) {
                    double v = s.Default;
                    Online::GetStat(s.Id, v);
                    out[i++] = Lua->create_table_with("id", s.Id, "type", s.Float ? "float" : "int", "default", s.Default,
                                                      "min", s.Min, "max", s.Max, "value", v);
                }
                return out;
            });
            ach.set_function("store", []() { return Online::StoreStats(); });
            ach.set_function("reset", [](sol::optional<bool> all) { return Online::ResetAll(all.value_or(true)); });
            ach.set_function("toasts", [this]() {       // what the app draws now (local backend)
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Online::Toast& t : Online::Toasts())
                    out[i++] = Lua->create_table_with("title", t.Title, "text", t.Text, "detail", t.Detail, "icon", t.Icon, "age", t.Age);
                return out;
            });

            sol::table cloud = lua.create_named_table("cloud");
            cloud.set_function("available", []() { return Online::CloudAvailable(); });
            cloud.set_function("write", [](const std::string& name, const std::string& text) { return Online::CloudWrite(name, text); });
            cloud.set_function("read", [](const std::string& name) -> sol::optional<std::string> {
                std::string s;
                if (!Online::CloudRead(name, s)) return sol::nullopt;
                return s;
            });
            cloud.set_function("delete", [](const std::string& name) { return Online::CloudDelete(name); });
            cloud.set_function("exists", [](const std::string& name) { return Online::CloudExists(name); });
            cloud.set_function("files", [this]() {
                sol::table out = Lua->create_table();
                int i = 1;
                for (const Online::CloudFile& f : Online::CloudFiles())
                    out[i++] = Lua->create_table_with("name", f.Name, "size", f.Size, "time", f.Time);
                return out;
            });
            cloud.set_function("sync_saves", [this]() -> sol::object {
                if (!Host) return sol::make_object(*Lua, sol::lua_nil);
                return FromJson(Host->SyncCloudSaves());
            });
            cloud.set_function("saves", [](sol::optional<bool> on) { if (on) Online::SetCloudSaves(*on); return Online::CloudSaves(); });

            sol::table plat = lua.create_named_table("platform");
            plat.set_function("backend", []() { return std::string(Online::Backend()); });
            plat.set_function("steam_error", []() { return Online::SteamError(); });
            plat.set_function("app_id", []() { return (int64_t)Online::AppId(); });
            plat.set_function("user", [this]() {
                const uint64_t id = Online::UserId();
                return Lua->create_table_with("name", Online::UserName(), "id", (int64_t)id, "id_text", std::to_string(id));
            });
            plat.set_function("overlay", [](sol::optional<std::string> dialog) { return Online::OpenOverlay(dialog.value_or("friends")); });
            plat.set_function("overlay_enabled", []() { return Online::OverlayEnabled(); });
            plat.set_function("overlay_active", []() { return Online::OverlayActive(); });
            plat.set_function("open_url", [](const std::string& url) { return Online::OpenUrl(url); });
            plat.set_function("open_store", [](sol::optional<int64_t> app) { return Online::OpenStore((uint32_t)app.value_or(0)); });
            plat.set_function("set_presence", [](const std::string& key, sol::optional<std::string> value) {
                return Online::SetRichPresence(key, value.value_or(""));
            });
            plat.set_function("clear_presence", []() { Online::ClearRichPresence(); });
            plat.set_function("presence", [this]() { return FromJson(Online::RichPresence()); });
            plat.set_function("dlc", [](int64_t app) { return Online::DlcInstalled((uint32_t)app); });
            plat.set_function("language", []() { return Online::Language(); });
            plat.set_function("language_code", []() { return Online::LanguageCode(); });
            plat.set_function("simulate_overlay", [](bool on) { Online::SimulateOverlay(on); });
            plat.set_function("simulate_dlc", [](int64_t app, sol::optional<bool> on) { Online::SimulateDlc((uint32_t)app, on.value_or(true)); });
        }
        // Subtitles and sound captions (Runtime/Subtitles): lines shown by scripts, and those the sounds' cues in
        // Data/subtitles.json queue; the app draws what the player's settings allow
        {
            sol::table subs = lua.create_named_table("subtitles");
            auto lineTable = [this](const SubtitleLine& l) {
                sol::table t = Lua->create_table();
                t["id"] = l.Id; t["text"] = l.Text; t["speaker"] = l.Speaker; t["caption"] = l.Caption;
                t["age"] = l.Age; t["duration"] = l.Duration; t["delay"] = l.Delay; t["sound"] = l.Sound;
                t["side"] = l.Side == -1 ? "left" : l.Side == 1 ? "right" : l.Side == 2 ? "behind" : "front";
                if (l.HasColor) t["color"] = l.Color;
                if (l.Spatial) t["position"] = l.Position;
                return t;
            };
            // subtitles.show(text, { speaker, duration, delay, color, caption, position }) -> id
            subs.set_function("show", [this](const std::string& text, sol::optional<sol::table> opts) {
                SubtitleLine l;
                Localization& loc = Localization::Get();
                l.Text = loc.Expand(text);
                l.Duration = 0.0f;
                if (opts) for (const auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key == "speaker") l.Speaker = loc.Expand(v.as<std::string>());
                    else if (key == "duration") l.Duration = std::max(v.as<float>(), 0.0f);
                    else if (key == "delay") l.Delay = std::max(v.as<float>(), 0.0f);
                    else if (key == "color") { l.Color = v.as<glm::vec3>(); l.HasColor = true; }
                    else if (key == "caption") l.Caption = v.as<bool>();
                    else if (key == "position") { l.Position = v.as<glm::vec3>(); l.Spatial = true; }
                    else throw std::runtime_error("subtitles.show: unknown key '" + key + "' (speaker, duration, delay, color, caption, position)");
                }
                return Subs.Show(std::move(l));
            });
            subs.set_function("hide", [this](uint32_t id) { return Subs.Hide(id); });
            subs.set_function("clear", [this]() { Subs.Clear(); });
            // lines(): what the player sees now (by the settings), oldest first; lines(true): every line, waiting ones too
            subs.set_function("lines", [this, lineTable](sol::optional<bool> all) {
                sol::table out = Lua->create_table();
                int i = 1;
                if (all.value_or(false)) for (const SubtitleLine& l : Subs.All()) out[i++] = lineTable(l);
                else for (const SubtitleLine& l : Subs.Visible(Access)) out[i++] = lineTable(l);
                return out;
            });
            subs.set_function("cues", [this](const std::string& sound) {   // that sound's cues in Data/subtitles.json
                sol::table out = Lua->create_table();
                int i = 1;
                if (const auto* cues = Subs.CuesFor(sound))
                    for (const SubtitleCue& c : *cues)
                        out[i++] = Lua->create_table_with("at", c.At, "duration", c.Duration, "text", c.Text, "speaker", c.Speaker, "caption", c.Caption);
                return out;
            });
            subs.set_function("duration", [](const std::string& text) { return SubtitleAutoDuration(text); });   // the automatic one
        }
        // The player's accessibility settings: accessibility.get() / accessibility.set{ ... } (sends accessibility_changed)
        {
            sol::table acc = lua.create_named_table("accessibility");
            auto toTable = [this](const AccessibilitySettings& a) {
                sol::table r = Lua->create_table();
                r["subtitles"] = a.Subtitles; r["captions"] = a.Captions; r["speaker_names"] = a.SpeakerNames;
                r["speaker_colors"] = a.SpeakerColors; r["caption_direction"] = a.CaptionDirection;
                r["subtitle_size"] = a.SubtitleSize; r["subtitle_background"] = a.SubtitleBackground;
                r["color_vision"] = ColorVisionName(a.ColorVision); r["color_vision_strength"] = a.ColorVisionStrength;
                r["reduce_motion"] = a.ReduceMotion;
                return r;
            };
            acc.set_function("get", [this, toTable]() { return toTable(Access); });
            acc.set_function("set", [this, toTable](const sol::table& t) {
                AccessibilitySettings a = Access;
                for (const auto& [k, v] : t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key == "subtitles") a.Subtitles = v.as<bool>();
                    else if (key == "captions") a.Captions = v.as<bool>();
                    else if (key == "speaker_names") a.SpeakerNames = v.as<bool>();
                    else if (key == "speaker_colors") a.SpeakerColors = v.as<bool>();
                    else if (key == "caption_direction") a.CaptionDirection = v.as<bool>();
                    else if (key == "subtitle_size") a.SubtitleSize = std::clamp(v.as<float>(), 0.75f, 2.0f);
                    else if (key == "subtitle_background") a.SubtitleBackground = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "color_vision") {
                        const int cv = ColorVisionFromName(v.as<std::string>());
                        if (cv < 0) throw std::runtime_error("accessibility.set: color_vision is off, protanopia, deuteranopia or tritanopia");
                        a.ColorVision = cv;
                    }
                    else if (key == "color_vision_strength") a.ColorVisionStrength = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "reduce_motion") a.ReduceMotion = v.as<bool>();
                    else throw std::runtime_error("accessibility.set: unknown key '" + key + "' (subtitles, captions, speaker_names, "
                        "speaker_colors, caption_direction, subtitle_size, subtitle_background, color_vision, color_vision_strength, reduce_motion)");
                }
                if (!(a == Access)) {
                    Access = a;
                    AccessRevision++;
                    UIC.SetReduceMotion(a.ReduceMotion);
                    if (Events.size() < 1024) Events.push_back({ "accessibility_changed", FromJson(AccessibilityToJson(a, true)) });
                }
                return toTable(Access);
            });
            acc.set_function("reduce_motion", [this]() { return Access.ReduceMotion; });   // the one scripts ask most (camera shake)
            acc.set_function("color_visions", [this]() { return Lua->create_table_with(1, "off", 2, "protanopia", 3, "deuteranopia", 4, "tritanopia"); });
        }
        // Camera effects (Scene::CameraFx): depth of field, motion blur, chromatic aberration, sharpening. Sets what the
        // table gives, returns every setting plus `focus` (the focus distance used last frame: auto focus's, read back)
        scene.set_function("camera_effects", [this](sol::optional<sol::table> t, sol::this_state s) {
            auto& c = ActiveScene->CameraFx;
            if (t) {
                for (const auto& [k, v] : *t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (key == "depth_of_field") c.DepthOfField = v.as<bool>();
                    else if (key == "focus_distance") c.FocusDistance = std::clamp(v.as<float>(), 0.05f, 10000.0f);
                    else if (key == "focus_range") c.FocusRange = std::clamp(v.as<float>(), 0.0f, 1000.0f);
                    else if (key == "blur_size") c.BlurSize = std::clamp(v.as<float>(), 0.0f, 64.0f);
                    else if (key == "near_blur") c.NearBlur = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "auto_focus") c.AutoFocus = v.as<bool>();
                    else if (key == "auto_focus_speed") c.AutoFocusSpeed = std::clamp(v.as<float>(), 0.0f, 100.0f);
                    else if (key == "motion_blur") c.MotionBlur = v.as<bool>();
                    else if (key == "shutter") c.Shutter = std::clamp(v.as<float>(), 0.0f, 2.0f);
                    else if (key == "max_blur") c.MaxBlur = std::clamp(v.as<float>(), 0.0f, 128.0f);
                    else if (key == "chromatic_aberration") c.ChromaticAberration = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "sharpen") c.Sharpen = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else throw std::runtime_error("scene.camera_effects: unknown key '" + key + "' (depth_of_field, focus_distance, focus_range, "
                        "blur_size, near_blur, auto_focus, auto_focus_speed, motion_blur, shutter, max_blur, chromatic_aberration, sharpen)");
                }
            }
            sol::state_view L(s);
            sol::table r = L.create_table();
            r["depth_of_field"] = c.DepthOfField; r["focus_distance"] = c.FocusDistance; r["focus_range"] = c.FocusRange;
            r["blur_size"] = c.BlurSize; r["near_blur"] = c.NearBlur; r["auto_focus"] = c.AutoFocus;
            r["auto_focus_speed"] = c.AutoFocusSpeed; r["motion_blur"] = c.MotionBlur; r["shutter"] = c.Shutter;
            r["max_blur"] = c.MaxBlur; r["chromatic_aberration"] = c.ChromaticAberration; r["sharpen"] = c.Sharpen;
            r["focus"] = ActiveScene->CameraFxFocus;
            return r;
        });
        // Post shaders (Scene::PostShaders, Renderer/PostShaders.h): the project's full-screen passes over the finished
        // picture. post_shaders(list) replaces them all ({ { shader = "Shaders/x.frag", enabled = true, params = { name =
        // number | {2..4 numbers} | "texture path" } }... }, the "postShaders" settings section's form); returns them.
        scene.set_function("post_shaders", [this](sol::optional<sol::table> t) {
            auto& list = ActiveScene->PostShaders;
            if (t) {
                const nlohmann::json j = ToJson(sol::object(*t));
                try { list = SceneSerializer::PostShadersFromJson(j.is_object() && j.empty() ? nlohmann::json::array() : j); }
                catch (const std::exception& ex) { throw std::runtime_error(std::string("scene.post_shaders: ") + ex.what()); }
            }
            nlohmann::json out = SceneSerializer::PostShadersToJson(list);
            for (size_t i = 0; i < out.size(); i++) out[i]["enabled"] = list[i].Enabled;   // (files leave it out when on)
            return FromJson(out);
        });
        // One post shader (its path, or its place in the list from 1): post_shader(which, { enabled = b, params = {...} })
        // turns it on or off and sets the params given (the others keep their values; a param it lacked is added).
        // Returns it ({ shader, enabled, params }), or nil if there is no such shader.
        scene.set_function("post_shader", [this](sol::object which, sol::optional<sol::table> t) -> sol::object {
            auto& list = ActiveScene->PostShaders;
            Scene::PostShader* p = nullptr;
            if (which.is<int>()) { const int i = which.as<int>(); if (i >= 1 && i <= (int)list.size()) p = &list[i - 1]; }
            else if (which.is<std::string>()) {
                const std::string path = which.as<std::string>();
                for (auto& q : list) if (q.Path == path) { p = &q; break; }
            }
            else throw std::runtime_error("scene.post_shader: which shader: its path or its place in the list (from 1)");
            if (!p) return sol::make_object(*Lua, sol::lua_nil);
            if (t) {
                if (auto en = t->get<sol::optional<bool>>("enabled")) p->Enabled = *en;
                if (auto params = t->get<sol::optional<sol::table>>("params")) {
                    nlohmann::json one = { { "shader", p->Path }, { "params", ToJson(sol::object(*params)) } };
                    std::vector<Scene::PostShader> parsed;
                    try { parsed = SceneSerializer::PostShadersFromJson(nlohmann::json::array({ one })); }
                    catch (const std::exception& ex) { throw std::runtime_error(std::string("scene.post_shader: ") + ex.what()); }
                    for (const auto& np : parsed[0].Params) {
                        auto it = std::find_if(p->Params.begin(), p->Params.end(), [&](const Scene::PostShaderParam& q) { return q.Name == np.Name; });
                        if (it != p->Params.end()) *it = np; else p->Params.push_back(np);
                    }
                }
            }
            nlohmann::json one = SceneSerializer::PostShadersToJson({ *p })[0];
            one["enabled"] = p->Enabled;
            return FromJson(one);
        });
        // The finished picture kept (Scene::CaptureRequest): taken at the end of the next rendered frame, after the post
        // shaders. Post shaders read it as u_Captured (with u_CaptureAge), and it stays through level changes: a
        // transition shader can blend the old level's last frame with the new one. Returns the request number;
        // frame_captured(n) says whether that capture (or a later one) has been taken.
        scene.set_function("capture_frame", [this]() { return ++ActiveScene->CaptureRequest; });
        scene.set_function("frame_captured", [this](sol::optional<uint32_t> n) {
            const uint32_t want = n.value_or(ActiveScene->CaptureRequest);
            return (int32_t)(ActiveScene->CaptureDone - want) >= 0;
        });
        // The physical sky and the time of day (Scene::Sky): sets what the table gives, returns every setting
        scene.set_function("sky",[this](sol::optional<sol::table> t, sol::this_state s) {
            auto& k = ActiveScene->Sky;
            if (t) {
                for (const auto& [kk, v] : *t) {
                    const std::string key = kk.is<std::string>() ? kk.as<std::string>() : std::string("?");
                    if (key == "physical") k.Physical = v.as<bool>();
                    else if (key == "haze") k.Haze = std::clamp(v.as<float>(), 0.0f, 20.0f);
                    else if (key == "exposure") k.Exposure = std::max(v.as<float>(), 0.0f);
                    else if (key == "sun_size") k.SunSize = std::clamp(v.as<float>(), 0.05f, 20.0f);
                    else if (key == "clouds") k.Clouds = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "cloud_density") k.CloudDensity = std::clamp(v.as<float>(), 0.0f, 2.0f);
                    else if (key == "cloud_speed") k.CloudSpeed = v.as<float>();
                    else if (key == "stars") k.Stars = v.as<bool>();
                    else if (key == "volumetric_clouds") k.VolumetricClouds = v.as<bool>();
                    else if (key == "cloud_bottom") k.CloudBottom = std::clamp(v.as<float>(), 0.0f, 20000.0f);
                    else if (key == "cloud_thickness") k.CloudThickness = std::clamp(v.as<float>(), 50.0f, 10000.0f);
                    else if (key == "cloud_scale") k.CloudScale = std::clamp(v.as<float>(), 0.1f, 10.0f);
                    else if (key == "cloud_shadows") k.CloudShadows = std::clamp(v.as<float>(), 0.0f, 1.0f);
                    else if (key == "time_of_day") k.TimeOfDay = v.as<bool>();
                    else if (key == "hour") { k.Hour = std::fmod(v.as<float>(), 24.0f); if (k.Hour < 0.0f) k.Hour += 24.0f; }
                    else if (key == "day_minutes") k.DayMinutes = std::max(v.as<float>(), 0.0f);
                    else if (key == "latitude") k.Latitude = std::clamp(v.as<float>(), -90.0f, 90.0f);
                    else if (key == "day_of_year") k.DayOfYear = std::clamp(v.as<float>(), 1.0f, 366.0f);
                    else if (key == "north") k.North = v.as<float>();
                    else if (key == "sun_intensity") k.SunIntensity = std::max(v.as<float>(), 0.0f);
                    else if (key == "moon_intensity") k.MoonIntensity = std::max(v.as<float>(), 0.0f);
                    else throw std::runtime_error("scene.sky: unknown key '" + key + "'");
                }
                if (k.TimeOfDay) ApplyTimeOfDay(*ActiveScene, k);   // the sun moves now, not at the next draw
            }
            sol::state_view L(s);
            sol::table r = L.create_table();
            r["physical"] = k.Physical; r["haze"] = k.Haze; r["exposure"] = k.Exposure; r["sun_size"] = k.SunSize;
            r["clouds"] = k.Clouds; r["cloud_density"] = k.CloudDensity; r["cloud_speed"] = k.CloudSpeed; r["stars"] = k.Stars;
            r["volumetric_clouds"] = k.VolumetricClouds; r["cloud_bottom"] = k.CloudBottom; r["cloud_thickness"] = k.CloudThickness;
            r["cloud_scale"] = k.CloudScale; r["cloud_shadows"] = k.CloudShadows;
            r["time_of_day"] = k.TimeOfDay; r["hour"] = k.Hour; r["day_minutes"] = k.DayMinutes; r["latitude"] = k.Latitude;
            r["day_of_year"] = k.DayOfYear; r["north"] = k.North; r["sun_intensity"] = k.SunIntensity; r["moon_intensity"] = k.MoonIntensity;
            return r;
        });
        // Towards the sun at the time of day (whether or not the clock places the light), and the sunlight's colour left
        scene.set_function("sun_direction", [this]() { return SkySunDirection(ActiveScene->Sky); });
        // The share of sunlight volumetric clouds let through at a point (last frame's shadow map; 1 = none)
        scene.set_function("cloud_shadow", [this](const glm::vec3& p) { return ActiveScene->CloudShadowAt(p); });
        // The light the scene's sun gives: the direction it travels and its colour x intensity (nil without a lit sun)
        scene.set_function("sun_light", [this]() -> std::tuple<sol::optional<glm::vec3>, sol::optional<glm::vec3>> {
            glm::vec3 d, c;
            if (!ActiveScene->SunLight(d, c)) return { sol::nullopt, sol::nullopt };
            return { d, c };
        });
        scene.set_function("sky_transmittance", [this](const glm::vec3& dir) { return SkyTransmittance(dir, ActiveScene->Sky.Haze); });
        // Where point lights are sorted into clusters (Scene::GpuLightBinning): "gpu" (a compute shader, the default)
        // or "cpu"; sets it first if given, returns the one in use
        scene.set_function("light_binning", [this](sol::optional<std::string> mode) {
            if (mode) {
                if (*mode != "gpu" && *mode != "cpu") throw std::runtime_error("scene.light_binning: \"gpu\" or \"cpu\"");
#ifndef __EMSCRIPTEN__
                ActiveScene->GpuLightBinning = *mode == "gpu";   // (the web build always bins on the CPU)
#endif
            }
            return std::string(ActiveScene->GpuLightBinning && LightClusters::GpuAvailable() ? "gpu" : "cpu");
        });
        // GPU occlusion culling of the opaque scene (Scene::OcclusionCulling): sets it first if given, returns whether it is on
        scene.set_function("occlusion_culling", [this](sol::optional<bool> on) {
            if (on) ActiveScene->OcclusionCulling = *on;
            return ActiveScene->OcclusionCulling && OcclusionCulling::Supported();
        });
        // The GPU scene (Scene::GpuSceneEnabled): sets it first if given, returns whether it is on (and can be)
        scene.set_function("gpu_scene", [this](sol::optional<bool> on) {
            if (on) ActiveScene->GpuSceneEnabled = *on;
            return ActiveScene->GpuSceneEnabled && GpuScene::Supported();
        });
        // GPU culling of sun shadow casters (Scene::ShadowCasterCulling): sets it first if given, returns whether it is on
        scene.set_function("shadow_culling", [this](sol::optional<bool> on) {
            if (on) ActiveScene->ShadowCasterCulling = *on;
            return ActiveScene->ShadowCasterCulling && OcclusionCulling::Supported();
        });
        // Level-of-detail distance scale (Scene::Lod.DistanceScale): reads it, or sets it first
        scene.set_function("lod_scale", [this](sol::optional<float> v) {
            if (v) ActiveScene->Lod.DistanceScale = std::max(*v, 0.01f);
            return ActiveScene->Lod.DistanceScale;
        });
        // Terrain level-of-detail error in pixels (Scene::Lod.TerrainError; 0 = full detail): reads it, or sets it first
        scene.set_function("terrain_lod_error", [this](sol::optional<float> v) {
            if (v) ActiveScene->Lod.TerrainError = std::max(*v, 0.0f);
            return ActiveScene->Lod.TerrainError;
        });
        // Terrain geomorphing (Scene::Lod.TerrainMorph): reads it, or sets it first
        scene.set_function("terrain_morph", [this](sol::optional<bool> v) {
            if (v) ActiveScene->Lod.TerrainMorph = *v;
            return ActiveScene->Lod.TerrainMorph;
        });
        scene.set_function("raycast", [this](const glm::vec3& origin, const glm::vec3& dir, float maxDist,
            sol::optional<ScriptEntity> ignore) -> sol::object {
            RayHit hit;
            if (!Physics || !Physics->Raycast(origin, dir, maxDist, hit, ignore ? ignore->Handle : entt::null))
                return sol::make_object(*Lua, sol::lua_nil);
            return HitTable(hit);
        });

        // A sphere swept along a ray (cameras, wide probes): the same result as raycast. static_only: only the level
        scene.set_function("spherecast", [this](const glm::vec3& origin, const glm::vec3& dir, float maxDist, float radius,
            sol::optional<ScriptEntity> ignore, sol::optional<bool> staticOnly) -> sol::object {
            RayHit hit;
            if (!Physics || !Physics->SphereCast(origin, dir, maxDist, radius, hit, ignore ? ignore->Handle : entt::null,
                staticOnly.value_or(false)))
                return sol::make_object(*Lua, sol::lua_nil);
            return HitTable(hit);
        });
        // Every body touching a sphere / capsule now: one hit per entity, nearest first
        auto overlapOpts = [](const sol::optional<sol::table>& opts, entt::entity& ignore, bool& statics, bool& triggers) {
            ignore = entt::null; statics = true; triggers = false;
            if (!opts) return;
            if (auto e = opts->get<sol::optional<ScriptEntity>>("ignore")) ignore = e->Handle;
            statics = opts->get<sol::optional<bool>>("static").value_or(true);
            triggers = opts->get<sol::optional<bool>>("triggers").value_or(false);
        };
        auto overlapResult = [this](const std::vector<RayHit>& hits) {
            sol::table out = Lua->create_table(static_cast<int>(hits.size()), 0);
            int i = 1;
            for (const RayHit& h : hits)
                out[i++] = HitTable(h);
            return out;
        };
        scene.set_function("overlap_sphere", [this, overlapOpts, overlapResult](const glm::vec3& center, float radius,
            sol::optional<sol::table> opts) {
            std::vector<RayHit> hits;
            entt::entity ignore; bool statics, triggers;
            overlapOpts(opts, ignore, statics, triggers);
            if (Physics) Physics->OverlapSphere(center, radius, hits, ignore, statics, triggers);
            return overlapResult(hits);
        });
        scene.set_function("overlap_capsule", [this, overlapOpts, overlapResult](const glm::vec3& a, const glm::vec3& b,
            float radius, sol::optional<sol::table> opts) {
            std::vector<RayHit> hits;
            entt::entity ignore; bool statics, triggers;
            overlapOpts(opts, ignore, statics, triggers);
            if (Physics) Physics->OverlapCapsule(a, b, radius, hits, ignore, statics, triggers);
            return overlapResult(hits);
        });
    }

} // namespace Engine
