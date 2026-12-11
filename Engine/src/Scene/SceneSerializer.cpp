#include "Scene/SceneSerializer.h"
#include "Core/SplashScreen.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/EntityJson.h"
#include "Scene/Prefab.h"
#include "Core/Log.h"
#include "Runtime/AssetPrefetch.h"
#include "Renderer/Model.h"
#include "Renderer/Texture.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <chrono>

using json = nlohmann::json;

namespace Engine {

    namespace {

        json WriteSettings(const SceneSettings& s, float ambient) {
            const auto& p = s.Post;
            const auto& sh = s.Shadows;
            return {
                { "environment", { { "map", s.EnvironmentMap },{ "showSky", s.ShowSky },{ "blur", s.SkyBlur },
                                   { "rotation", s.SkyRotation },{ "intensity", ambient } } },
                { "post", { { "exposure", p.Exposure },{ "toneMap", p.ToneMap },{ "gamma", p.Gamma },
                            { "fxaa", p.FXAA },{ "taa", p.TAA },{ "oit", p.OIT },{ "contrast", p.Contrast },{ "saturation", p.Saturation },
                            { "temperature", p.Temperature },{ "tint", p.Tint },{ "shadowTint", p.ShadowTint },
                            { "highlightTint", p.HighlightTint },{ "vignette", p.Vignette },{ "grain", p.Grain } } },
                { "ao", { { "enabled", p.AOEnabled },{ "strength", p.AOStrength },{ "radius", s.AORadius },
                          { "bias", s.AOBias },{ "samples", s.AOSamples } } },
                { "bloom", { { "enabled", p.BloomEnabled },{ "intensity", p.BloomIntensity },
                             { "threshold", s.BloomThreshold },{ "knee", s.BloomKnee },
                             { "radius", s.BloomRadius },{ "maxBrightness", s.BloomMaxBrightness } } },
                { "shadows", { { "enabled", sh.Enabled },{ "pointBias", sh.PointBias },{ "pointFar", sh.PointFar },{ "pointInterval", sh.PointUpdateInterval },{ "pointStaticInterval", sh.PointStaticInterval },{ "atlasLights", sh.AtlasLights },{ "atlasSize", sh.AtlasSize },{ "contactLength", sh.ContactLength },{ "sunContact", sh.SunContact },{ "sunCacheFrom", sh.SunCacheFrom },{ "sunCacheInterval", sh.SunCacheInterval },
                               { "sunBias", sh.SunBias },{ "sunExtent", sh.SunExtent },{ "sunDistance", sh.SunDistance },
                               { "sunCascades", sh.SunCascades },{ "cascadeCount", sh.CascadeCount },
                               { "shadowDistance", sh.ShadowDistance },{ "cascadeSplit", sh.CascadeSplit } } },
                { "volumetricFog", { { "enabled", s.VolumetricFog.Enabled },{ "density", s.VolumetricFog.Density },
                                     { "heightFalloff", s.VolumetricFog.HeightFalloff },{ "baseHeight", s.VolumetricFog.BaseHeight },
                                     { "color", s.VolumetricFog.Color },{ "anisotropy", s.VolumetricFog.Anisotropy },{ "pointShadows", s.VolumetricFog.PointShadows },
                                     { "sunIntensity", s.VolumetricFog.SunIntensity },{ "ambientIntensity", s.VolumetricFog.AmbientIntensity },
                                     { "pointLightIntensity", s.VolumetricFog.PointLightIntensity },
                                     { "noiseScale", s.VolumetricFog.NoiseScale },{ "noiseAmount", s.VolumetricFog.NoiseAmount },
                                     { "windSpeed", s.VolumetricFog.WindSpeed },{ "windDirection", s.VolumetricFog.WindDirection },
                                     { "maxDistance", s.VolumetricFog.MaxDistance },{ "steps", s.VolumetricFog.Steps } } },
                { "physics", { { "gravity", s.Gravity } } },
                { "camera", { { "position", s.CameraPosition },{ "yaw", s.CameraYaw },{ "pitch", s.CameraPitch },
                              { "focusDistance", s.CameraFocusDistance } } },
            };
        }

        // Every section and field is optional: what's missing keeps the value passed in
        void ReadSettings(const json& j, SceneSettings& s, float& ambient) {
            auto section = [&](const char* name) -> const json* {
                auto it = j.find(name);
                return it != j.end() && it->is_object() ? &*it : nullptr;
            };
            auto& p = s.Post;
            auto& sh = s.Shadows;
            if (auto* e = section("environment")) {
                s.EnvironmentMap = e->value("map", s.EnvironmentMap);
                s.ShowSky = e->value("showSky", s.ShowSky);
                s.SkyBlur = e->value("blur", s.SkyBlur);
                s.SkyRotation = e->value("rotation", s.SkyRotation);
                ambient = e->value("intensity", ambient);
            }
            if (auto* e = section("post")) {
                p.Exposure = e->value("exposure", p.Exposure);
                p.ToneMap = std::clamp(e->value("toneMap", p.ToneMap), 0, 2);
                p.Gamma = e->value("gamma", p.Gamma);
                p.FXAA = e->value("fxaa", p.FXAA);
                p.TAA = e->value("taa", p.TAA);
                p.OIT = e->value("oit", p.OIT);
                p.Contrast = e->value("contrast", p.Contrast);
                p.Saturation = e->value("saturation", p.Saturation);
                p.Temperature = e->value("temperature", p.Temperature);
                p.Tint = e->value("tint", p.Tint);
                if (e->contains("shadowTint")) p.ShadowTint = e->at("shadowTint").get<glm::vec3>();
                if (e->contains("highlightTint")) p.HighlightTint = e->at("highlightTint").get<glm::vec3>();
                p.Vignette = e->value("vignette", p.Vignette);
                p.Grain = e->value("grain", p.Grain);
            }
            if (auto* e = section("ao")) {
                p.AOEnabled = e->value("enabled", p.AOEnabled);
                p.AOStrength = e->value("strength", p.AOStrength);
                s.AORadius = e->value("radius", s.AORadius);
                s.AOBias = e->value("bias", s.AOBias);
                s.AOSamples = std::clamp(e->value("samples", s.AOSamples), 4, 32);
            }
            if (auto* e = section("bloom")) {
                p.BloomEnabled = e->value("enabled", p.BloomEnabled);
                p.BloomIntensity = e->value("intensity", p.BloomIntensity);
                s.BloomThreshold = e->value("threshold", s.BloomThreshold);
                s.BloomKnee = e->value("knee", s.BloomKnee);
                s.BloomRadius = e->value("radius", s.BloomRadius);
                s.BloomMaxBrightness = e->value("maxBrightness", s.BloomMaxBrightness);
            }
            if (auto* e = section("shadows")) {
                sh.Enabled = e->value("enabled", sh.Enabled);
                sh.PointBias = e->value("pointBias", sh.PointBias);
                sh.PointFar = e->value("pointFar", sh.PointFar);
                sh.PointUpdateInterval = std::clamp(e->value("pointInterval", sh.PointUpdateInterval), 1, 8);
                sh.PointStaticInterval = std::clamp(e->value("pointStaticInterval", sh.PointStaticInterval), 0, 100000);
                // (older files: extraPointShadows, the far tier's count; the atlas holds spot lights too, hence + 8)
                if (e->contains("extraPointShadows") && !e->contains("atlasLights")) sh.AtlasLights = e->value("extraPointShadows", 8) + 8;
                sh.AtlasLights = std::clamp(e->value("atlasLights", sh.AtlasLights), 0, ShadowSettings::MaxAtlasLights);
                sh.AtlasSize = std::clamp(e->value("atlasSize", sh.AtlasSize), 1024, 8192);
                sh.ContactLength = std::clamp(e->value("contactLength", sh.ContactLength), 0.0f, 2.0f);
                sh.SunContact = e->value("sunContact", sh.SunContact);
                sh.SunCacheFrom = std::clamp(e->value("sunCacheFrom", sh.SunCacheFrom), 0, 4);
                sh.SunCacheInterval = std::clamp(e->value("sunCacheInterval", sh.SunCacheInterval), 1, 16);
                sh.SunBias = e->value("sunBias", sh.SunBias);
                sh.SunExtent = e->value("sunExtent", sh.SunExtent);
                sh.SunDistance = e->value("sunDistance", sh.SunDistance);
                sh.SunCascades = e->value("sunCascades", sh.SunCascades);
                sh.CascadeCount = std::clamp(e->value("cascadeCount", sh.CascadeCount), 1, 4);
                sh.ShadowDistance = e->value("shadowDistance", sh.ShadowDistance);
                sh.CascadeSplit = e->value("cascadeSplit", sh.CascadeSplit);
            }
            // Fog belongs to the level: a file without the section has none (it used to carry over from the last level)
            s.VolumetricFog = VolumetricFogSettings{};
            if (auto* e = section("volumetricFog")) {
                auto& v = s.VolumetricFog;
                v.Enabled = e->value("enabled", v.Enabled);
                v.Density = e->value("density", v.Density);
                v.HeightFalloff = e->value("heightFalloff", v.HeightFalloff);
                v.BaseHeight = e->value("baseHeight", v.BaseHeight);
                if (e->contains("color")) v.Color = e->at("color").get<glm::vec3>();
                v.Anisotropy = e->value("anisotropy", v.Anisotropy);
                v.PointShadows = e->value("pointShadows", v.PointShadows);
                v.SunIntensity = e->value("sunIntensity", v.SunIntensity);
                v.AmbientIntensity = e->value("ambientIntensity", v.AmbientIntensity);
                v.PointLightIntensity = e->value("pointLightIntensity", v.PointLightIntensity);
                v.NoiseScale = e->value("noiseScale", v.NoiseScale);
                v.NoiseAmount = e->value("noiseAmount", v.NoiseAmount);
                v.WindSpeed = e->value("windSpeed", v.WindSpeed);
                v.WindDirection = e->value("windDirection", v.WindDirection);
                v.MaxDistance = e->value("maxDistance", v.MaxDistance);
                v.Steps = std::clamp(e->value("steps", v.Steps), 8, 96);
            }
            if (auto* e = section("physics"))
                s.Gravity = e->value("gravity", s.Gravity);
            if (auto* e = section("camera")) {
                if (e->contains("position")) s.CameraPosition = e->at("position").get<glm::vec3>();
                s.CameraYaw = e->value("yaw", s.CameraYaw);
                s.CameraPitch = e->value("pitch", s.CameraPitch);
                s.CameraFocusDistance = e->value("focusDistance", s.CameraFocusDistance);
            }
        }

    } // namespace

    SceneSections SceneSections::From(const Scene& scene) {
        SceneSections s;
        s.Ambient = scene.AmbientIntensity;
        s.Wind = scene.Wind;
        s.Lod = scene.Lod;
        s.Reflections = scene.Reflections;
        s.CameraFx = scene.CameraFx;
        s.PostShaders = scene.PostShaders;
        s.Sky = scene.Sky;
        s.Map = scene.Map;
        s.Lightmap = scene.Lightmap;
        s.NavMesh = scene.NavMeshConfig;
        s.Music = scene.Music;
        return s;
    }

    void SceneSections::ApplyTo(Scene& scene) const {
        scene.AmbientIntensity = Ambient;
        scene.Wind = Wind;
        scene.Lod = Lod;
        scene.Reflections = Reflections;
        scene.CameraFx = CameraFx;
        scene.PostShaders = PostShaders;
        scene.Sky = Sky;
        Scene::MapSettings map = Map;
        const Scene::MapSettings& old = scene.Map;
        const bool sameMap = map.Image == old.Image && map.Center == old.Center && map.Size == old.Size;
        map.Revision = sameMap ? old.Revision : old.Revision + 1;
        scene.Map = map;
        scene.Lightmap = Lightmap;
        scene.NavMeshConfig = NavMesh;
        scene.Music = Music;
    }

    json SceneSerializer::SettingsToJson(const SceneSettings& settings, const SceneSections& sc) {
        json out = WriteSettings(settings, sc.Ambient);
        out["wind"] = { { "direction", sc.Wind.Direction },{ "speed", sc.Wind.Speed },{ "strength", sc.Wind.Strength } };
        if (sc.Lod.DistanceScale != 1.0f) out["lod"]["distanceScale"] = sc.Lod.DistanceScale;
        if (sc.Lod.TerrainError != 1.0f) out["lod"]["terrainError"] = sc.Lod.TerrainError;
        if (!sc.Lod.TerrainMorph) out["lod"]["terrainMorph"] = false;
        if (const auto& s = sc.Sky; !(s == SkySettings{})) {
            const SkySettings d;
            json& j = out["sky"];
            auto put = [&](const char* key, float v, float dv) { if (v != dv) j[key] = v; };
            if (s.Physical) j["physical"] = true;
            put("haze", s.Haze, d.Haze); put("exposure", s.Exposure, d.Exposure); put("sunSize", s.SunSize, d.SunSize);
            put("clouds", s.Clouds, d.Clouds); put("cloudDensity", s.CloudDensity, d.CloudDensity); put("cloudSpeed", s.CloudSpeed, d.CloudSpeed);
            if (!s.Stars) j["stars"] = false;
            if (s.VolumetricClouds) j["volumetricClouds"] = true;
            put("cloudBottom", s.CloudBottom, d.CloudBottom); put("cloudThickness", s.CloudThickness, d.CloudThickness);
            put("cloudScale", s.CloudScale, d.CloudScale); put("cloudShadows", s.CloudShadows, d.CloudShadows);
            if (s.TimeOfDay) j["timeOfDay"] = true;
            put("hour", s.Hour, d.Hour); put("dayMinutes", s.DayMinutes, d.DayMinutes); put("latitude", s.Latitude, d.Latitude);
            put("dayOfYear", s.DayOfYear, d.DayOfYear); put("north", s.North, d.North);
            put("sunIntensity", s.SunIntensity, d.SunIntensity); put("moonIntensity", s.MoonIntensity, d.MoonIntensity);
            if (j.is_null()) j = json::object();
        }
        if (const auto& m = sc.Map; m.Size > 0.0f) {
            json& jm = out["map"];
            jm = { { "image", m.Image }, { "center", { m.Center.x, m.Center.y } }, { "size", m.Size } };
            if (m.Fog) jm["fog"] = true;
            if (m.Reveal != Scene::MapSettings{}.Reveal) jm["reveal"] = m.Reveal;
        }
        if (const auto& l = sc.Lightmap; !(l == Scene::LightmapSettings{})) {
            const Scene::LightmapSettings d;
            json& j = out["lightmaps"];
            j = json::object();
            if (!l.File.empty()) j["file"] = l.File;
            if (!l.Enabled) j["enabled"] = false;
            if (l.TexelsPerMetre != d.TexelsPerMetre) j["texelsPerMetre"] = l.TexelsPerMetre;
            if (l.Samples != d.Samples) j["samples"] = l.Samples;
            if (l.Bounces != d.Bounces) j["bounces"] = l.Bounces;
            if (l.PageSize != d.PageSize) j["pageSize"] = l.PageSize;
            if (l.Shadowmask != d.Shadowmask) j["shadowmask"] = l.Shadowmask;
            if (l.Directional != d.Directional) j["directional"] = l.Directional;
        }
        if (const auto& n = sc.NavMesh; !(n == NavMeshSettings{})) {
            const NavMeshSettings d;
            json& j = out["navMesh"];
            j = json::object();
            auto put = [&](const char* key, float v, float dv) { if (v != dv) j[key] = v; };
            put("cellSize", n.CellSize, d.CellSize); put("cellHeight", n.CellHeight, d.CellHeight);
            put("agentRadius", n.AgentRadius, d.AgentRadius); put("agentHeight", n.AgentHeight, d.AgentHeight);
            put("maxClimb", n.MaxClimb, d.MaxClimb); put("maxSlope", n.MaxSlope, d.MaxSlope);
            if (n.TileSize != d.TileSize) j["tileSize"] = n.TileSize;
            put("minRegion", n.MinRegion, d.MinRegion); put("mergeRegion", n.MergeRegion, d.MergeRegion);
            put("maxEdgeLength", n.MaxEdgeLength, d.MaxEdgeLength); put("maxEdgeError", n.MaxEdgeError, d.MaxEdgeError);
            put("detailDistance", n.DetailDistance, d.DetailDistance); put("detailError", n.DetailError, d.DetailError);
            if (!n.AutoBounds) { j["min"] = { n.BoundsMin.x, n.BoundsMin.y, n.BoundsMin.z }; j["max"] = { n.BoundsMax.x, n.BoundsMax.y, n.BoundsMax.z }; }
            if (!n.AutoRebake) j["autoRebake"] = false;
            put("rebakeInterval", n.RebakeInterval, d.RebakeInterval);
        }
        if (const auto& mu = sc.Music; !mu.Track.empty()) {
            json& j = out["music"];
            j = { { "track", mu.Track } };
            if (mu.Intensity != 0.0f) j["intensity"] = mu.Intensity;
            if (mu.Fade != Scene::MusicSettings{}.Fade) j["fade"] = mu.Fade;
        }
        if (const auto& r = sc.Reflections; !(r == Scene::ReflectionSettings{}))
            out["ssr"] = { { "enabled", r.Enabled },{ "intensity", r.Intensity },{ "maxDistance", r.MaxDistance },
                           { "maxRoughness", r.MaxRoughness },{ "thickness", r.Thickness } };
        if (const auto& c = sc.CameraFx; !(c == Scene::CameraEffectSettings{})) {
            const Scene::CameraEffectSettings d;
            json& j = out["cameraEffects"];
            j = json::object();
            if (c.DepthOfField != d.DepthOfField) j["depthOfField"] = c.DepthOfField;
            if (c.FocusDistance != d.FocusDistance) j["focusDistance"] = c.FocusDistance;
            if (c.FocusRange != d.FocusRange) j["focusRange"] = c.FocusRange;
            if (c.BlurSize != d.BlurSize) j["blurSize"] = c.BlurSize;
            if (c.NearBlur != d.NearBlur) j["nearBlur"] = c.NearBlur;
            if (c.AutoFocus != d.AutoFocus) j["autoFocus"] = c.AutoFocus;
            if (c.AutoFocusSpeed != d.AutoFocusSpeed) j["autoFocusSpeed"] = c.AutoFocusSpeed;
            if (c.MotionBlur != d.MotionBlur) j["motionBlur"] = c.MotionBlur;
            if (c.Shutter != d.Shutter) j["shutter"] = c.Shutter;
            if (c.MaxBlur != d.MaxBlur) j["maxBlur"] = c.MaxBlur;
            if (c.ChromaticAberration != d.ChromaticAberration) j["chromaticAberration"] = c.ChromaticAberration;
            if (c.Sharpen != d.Sharpen) j["sharpen"] = c.Sharpen;
        }
        if (!sc.PostShaders.empty()) out["postShaders"] = PostShadersToJson(sc.PostShaders);
        return out;
    }

    json SceneSerializer::PostShadersToJson(const std::vector<Scene::PostShader>& list) {
        json arr = json::array();
        for (const Scene::PostShader& p : list) {
            json j = { { "shader", p.Path } };
            if (!p.Enabled) j["enabled"] = false;
            if (!p.Params.empty()) {
                json params = json::object();
                for (const Scene::PostShaderParam& q : p.Params) {
                    if (q.Size == 0) params[q.Name] = q.Texture;
                    else if (q.Size == 1) params[q.Name] = q.Value.x;
                    else {
                        json v = json::array();
                        for (int i = 0; i < q.Size; i++) v.push_back(q.Value[i]);
                        params[q.Name] = v;
                    }
                }
                j["params"] = params;
            }
            arr.push_back(j);
        }
        return arr;
    }

    std::vector<Scene::PostShader> SceneSerializer::PostShadersFromJson(const json& j) {
        if (!j.is_array()) throw std::runtime_error("postShaders: a list of { shader, params } expected");
        std::vector<Scene::PostShader> out;
        for (const json& e : j) {
            if (!e.is_object() || !e.contains("shader") || !e["shader"].is_string() || e["shader"].get<std::string>().empty())
                throw std::runtime_error("postShaders: each entry needs a \"shader\" (a fragment shader under Assets)");
            Scene::PostShader p;
            p.Path = e["shader"].get<std::string>();
            p.Enabled = e.value("enabled", true);
            if (auto it = e.find("params"); it != e.end() && it->is_object()) {
                for (const auto& [name, val] : it->items()) {
                    // (a script's vec2..4 arrive as { "$vec3": [x, y, z] }: Scripting ToJson)
                    const json& v = val.is_object() && val.size() == 1 && val.begin().key().rfind("$vec", 0) == 0 ? val.begin().value() : val;
                    Scene::PostShaderParam q;
                    q.Name = name;
                    if (v.is_string()) { q.Size = 0; q.Texture = v.get<std::string>(); }
                    else if (v.is_number()) { q.Size = 1; q.Value.x = v.get<float>(); }
                    else if (v.is_array() && v.size() >= 2 && v.size() <= 4) {
                        q.Size = (int)v.size();
                        for (int i = 0; i < q.Size; i++) {
                            if (!v[i].is_number()) throw std::runtime_error("postShaders: param '" + name + "' has a value that isn't a number");
                            q.Value[i] = v[i].get<float>();
                        }
                    }
                    else throw std::runtime_error("postShaders: param '" + name + "' must be a number, 2 to 4 numbers or a texture path");
                    p.Params.push_back(std::move(q));
                }
            }
            out.push_back(std::move(p));
        }
        return out;
    }

    bool SceneSerializer::SettingsFromJson(const json& settingsJson, SceneSettings& outSettings, SceneSections& out, std::string* error) {
        SceneSettings parsedSettings = outSettings;
        float ambient = out.Ambient;
        Scene::WindSettings wind = out.Wind;
        Scene::LodSettings lod;                         // a block without the section: the default
        Scene::ReflectionSettings ssr;                  // the same
        Scene::CameraEffectSettings camFx;              // the same
        std::vector<Scene::PostShader> postShaders;     // the same (none)
        SkySettings sky;                                // the same
        Scene::MapSettings map;                         // the same
        Scene::LightmapSettings lightmaps;              // the same
        Scene::MusicSettings music;                     // the same
        NavMeshSettings navMesh;                        // the same
        try {
            const json& root = settingsJson;
            ReadSettings(root, parsedSettings, ambient);
            if (auto it = root.find("wind"); it != root.end() && it->is_object()) {
                wind.Direction = it->value("direction", wind.Direction);
                wind.Speed = it->value("speed", wind.Speed);
                wind.Strength = it->value("strength", wind.Strength);
            }
            if (auto it = root.find("lod"); it != root.end() && it->is_object()) {
                lod.DistanceScale = std::max(it->value("distanceScale", lod.DistanceScale), 0.01f);
                lod.TerrainError = std::max(it->value("terrainError", lod.TerrainError), 0.0f);
                lod.TerrainMorph = it->value("terrainMorph", true);
            }
            if (auto it = root.find("sky"); it != root.end() && it->is_object()) {
                const json& j = *it;
                sky.Physical = j.value("physical", sky.Physical);
                sky.Haze = std::clamp(j.value("haze", sky.Haze), 0.0f, 20.0f);
                sky.Exposure = std::max(j.value("exposure", sky.Exposure), 0.0f);
                sky.SunSize = std::clamp(j.value("sunSize", sky.SunSize), 0.05f, 20.0f);
                sky.Clouds = std::clamp(j.value("clouds", sky.Clouds), 0.0f, 1.0f);
                sky.CloudDensity = std::clamp(j.value("cloudDensity", sky.CloudDensity), 0.0f, 2.0f);
                sky.CloudSpeed = j.value("cloudSpeed", sky.CloudSpeed);
                sky.Stars = j.value("stars", sky.Stars);
                sky.VolumetricClouds = j.value("volumetricClouds", sky.VolumetricClouds);
                sky.CloudBottom = std::clamp(j.value("cloudBottom", sky.CloudBottom), 0.0f, 20000.0f);
                sky.CloudThickness = std::clamp(j.value("cloudThickness", sky.CloudThickness), 50.0f, 10000.0f);
                sky.CloudScale = std::clamp(j.value("cloudScale", sky.CloudScale), 0.1f, 10.0f);
                sky.CloudShadows = std::clamp(j.value("cloudShadows", sky.CloudShadows), 0.0f, 1.0f);
                sky.TimeOfDay = j.value("timeOfDay", sky.TimeOfDay);
                sky.Hour = std::clamp(j.value("hour", sky.Hour), 0.0f, 24.0f);
                sky.DayMinutes = std::max(j.value("dayMinutes", sky.DayMinutes), 0.0f);
                sky.Latitude = std::clamp(j.value("latitude", sky.Latitude), -90.0f, 90.0f);
                sky.DayOfYear = std::clamp(j.value("dayOfYear", sky.DayOfYear), 1.0f, 366.0f);
                sky.North = j.value("north", sky.North);
                sky.SunIntensity = std::max(j.value("sunIntensity", sky.SunIntensity), 0.0f);
                sky.MoonIntensity = std::max(j.value("moonIntensity", sky.MoonIntensity), 0.0f);
            }
            if (auto it = root.find("map"); it != root.end() && it->is_object()) {
                map.Image = it->value("image", std::string());
                if (auto c = it->find("center"); c != it->end() && c->is_array() && c->size() == 2) map.Center = glm::vec2((*c)[0].get<float>(), (*c)[1].get<float>());
                map.Size = std::max(it->value("size", 0.0f), 0.0f);
                map.Fog = it->value("fog", false);
                map.Reveal = std::clamp(it->value("reveal", map.Reveal), 1.0f, 10000.0f);
            }
            if (auto it = root.find("lightmaps"); it != root.end() && it->is_object()) {
                lightmaps.File = it->value("file", std::string());
                lightmaps.Enabled = it->value("enabled", true);
                lightmaps.TexelsPerMetre = std::clamp(it->value("texelsPerMetre", lightmaps.TexelsPerMetre), 0.25f, 128.0f);
                lightmaps.Samples = std::clamp(it->value("samples", lightmaps.Samples), 1, 8192);
                lightmaps.Bounces = std::clamp(it->value("bounces", lightmaps.Bounces), 0, 8);
                lightmaps.PageSize = std::clamp(it->value("pageSize", lightmaps.PageSize), 128, 4096);
                lightmaps.Shadowmask = it->value("shadowmask", true);
                lightmaps.Directional = it->value("directional", true);
            }
            if (auto it = root.find("navMesh"); it != root.end() && it->is_object()) {
                const json& j = *it;
                auto& n = navMesh;
                n.CellSize = std::clamp(j.value("cellSize", n.CellSize), 0.02f, 4.0f);
                n.CellHeight = std::clamp(j.value("cellHeight", n.CellHeight), 0.01f, 2.0f);
                n.AgentRadius = std::clamp(j.value("agentRadius", n.AgentRadius), 0.0f, 20.0f);
                n.AgentHeight = std::clamp(j.value("agentHeight", n.AgentHeight), 0.1f, 50.0f);
                n.MaxClimb = std::clamp(j.value("maxClimb", n.MaxClimb), 0.0f, 20.0f);
                n.MaxSlope = std::clamp(j.value("maxSlope", n.MaxSlope), 0.0f, 89.0f);
                n.TileSize = std::clamp(j.value("tileSize", n.TileSize), 16, 256);
                n.MinRegion = std::max(j.value("minRegion", n.MinRegion), 0.0f);
                n.MergeRegion = std::max(j.value("mergeRegion", n.MergeRegion), 0.0f);
                n.MaxEdgeLength = std::max(j.value("maxEdgeLength", n.MaxEdgeLength), 0.0f);
                n.MaxEdgeError = std::clamp(j.value("maxEdgeError", n.MaxEdgeError), 0.1f, 10.0f);
                n.DetailDistance = std::max(j.value("detailDistance", n.DetailDistance), 0.0f);
                n.DetailError = std::max(j.value("detailError", n.DetailError), 0.0f);
                auto vec = [&](const char* key, glm::vec3& v) {
                    if (auto a = j.find(key); a != j.end() && a->is_array() && a->size() == 3) { v = glm::vec3((*a)[0].get<float>(), (*a)[1].get<float>(), (*a)[2].get<float>()); return true; }
                    return false;
                };
                if (vec("min", n.BoundsMin) && vec("max", n.BoundsMax)) n.AutoBounds = false;
                n.AutoRebake = j.value("autoRebake", true);
                n.RebakeInterval = std::max(j.value("rebakeInterval", n.RebakeInterval), 0.0f);
            }
            if (auto it = root.find("music"); it != root.end() && it->is_object()) {
                music.Track = it->value("track", std::string());
                music.Intensity = std::clamp(it->value("intensity", 0.0f), 0.0f, 1.0f);
                music.Fade = std::clamp(it->value("fade", music.Fade), 0.0f, 30.0f);
            }
            if (auto it = root.find("ssr"); it != root.end() && it->is_object()) {
                ssr.Enabled = it->value("enabled", ssr.Enabled);
                ssr.Intensity = std::clamp(it->value("intensity", ssr.Intensity), 0.0f, 1.0f);
                ssr.MaxDistance = std::clamp(it->value("maxDistance", ssr.MaxDistance), 0.5f, 500.0f);
                ssr.MaxRoughness = std::clamp(it->value("maxRoughness", ssr.MaxRoughness), 0.05f, 1.0f);
                ssr.Thickness = std::clamp(it->value("thickness", ssr.Thickness), 0.01f, 10.0f);
            }
            if (auto it = root.find("cameraEffects"); it != root.end() && it->is_object()) {
                auto& c = camFx;
                c.DepthOfField = it->value("depthOfField", c.DepthOfField);
                c.FocusDistance = std::clamp(it->value("focusDistance", c.FocusDistance), 0.05f, 10000.0f);
                c.FocusRange = std::clamp(it->value("focusRange", c.FocusRange), 0.0f, 1000.0f);
                c.BlurSize = std::clamp(it->value("blurSize", c.BlurSize), 0.0f, 64.0f);
                c.NearBlur = std::clamp(it->value("nearBlur", c.NearBlur), 0.0f, 1.0f);
                c.AutoFocus = it->value("autoFocus", c.AutoFocus);
                c.AutoFocusSpeed = std::clamp(it->value("autoFocusSpeed", c.AutoFocusSpeed), 0.0f, 100.0f);
                c.MotionBlur = it->value("motionBlur", c.MotionBlur);
                c.Shutter = std::clamp(it->value("shutter", c.Shutter), 0.0f, 2.0f);
                c.MaxBlur = std::clamp(it->value("maxBlur", c.MaxBlur), 0.0f, 128.0f);
                c.ChromaticAberration = std::clamp(it->value("chromaticAberration", c.ChromaticAberration), 0.0f, 1.0f);
                c.Sharpen = std::clamp(it->value("sharpen", c.Sharpen), 0.0f, 1.0f);
            }
            if (auto it = root.find("postShaders"); it != root.end()) postShaders = PostShadersFromJson(*it);
        }
        catch (const std::exception& ex) {
            if (error) *error = ex.what();
            return false;
        }
        outSettings = parsedSettings;
        out.Ambient = ambient;
        out.Wind = wind;
        out.Lod = lod;
        out.Reflections = ssr;
        out.CameraFx = camFx;
        out.PostShaders = std::move(postShaders);
        out.Sky = sky;
        map.Revision = out.Map.Revision;
        out.Map = map;
        out.Lightmap = lightmaps;
        out.NavMesh = navMesh;
        out.Music = music;
        return true;
    }

    bool SceneSerializer::Save(const std::string& path, const SceneSettings* settings) const {
        json entities = json::array();

        auto& reg = m_Scene.Registry();
        for (auto handle : reg.view<TagComponent>()) {
            Entity e(handle, &m_Scene);
            json j;
            j["name"] = e.Get<TagComponent>().Tag;
            j["transform"] = TransformToJson(e.Get<TransformComponent>());
            j["id"] = m_Scene.GetID(handle);
            if (e.Has<ParentComponent>()) j["parent"] = e.Get<ParentComponent>().Parent;

            // A prefab part is stored as its link (prefab + node) plus only what it overrides. A
            // child part's transform is left out unless it was moved, so moving it in the prefab
            // reaches every instance. The root lists child nodes this instance deleted. If the
            // prefab can't be read right now (or there's no library), a full copy is stored instead,
            // so saving never loses data.
            if (e.Has<PrefabComponent>()) {
                const auto& pc = e.Get<PrefabComponent>();
                j["prefab"] = pc.Path;
                if (pc.Node != 0) j["node"] = pc.Node;
                if (m_Prefabs && m_Prefabs->HasNode(pc.Path, pc.Node)) {
                    json overrides = m_Prefabs->GetOverrides(e);
                    if (!overrides.empty()) j["overrides"] = std::move(overrides);
                    if (pc.Node != 0 && !m_Prefabs->TransformOverridden(e)) j.erase("transform");
                    if (pc.Node == 0) {
                        const auto removed = m_Prefabs->MissingNodes(m_Scene, e);
                        if (!removed.empty()) j["removedNodes"] = removed;
                    }
                }
                else {
                    j.update(ComponentsToJson(e, m_Resources));
                }
            }
            else {
                j.update(ComponentsToJson(e, m_Resources));
            }

            entities.push_back(std::move(j));
        }

        json root = { { "version", 3 },{ "entities", entities } };
        if (settings) {
            root["settings"] = SettingsToJson(*settings, SceneSections::From(m_Scene));
        }

        std::ofstream file(path);
        if (!file) { ENGINE_ERROR("Could not write scene file: {}", path); return false; }
        file << root.dump(2);
        ENGINE_INFO("Saved {} entities to {}", entities.size(), path);
        return true;
    }

    bool SceneSerializer::Load(const std::string& path, SceneSettings* settings) {
        const auto t0 = std::chrono::steady_clock::now();
        const double model0 = Model::LoadSeconds(), tex0 = Texture2D::LoadSeconds();
        // Take what level.change / saves.load / level.preload read ahead on worker threads (waiting for the rest);
        // what nothing took is dropped when this returns
        const bool prefetch = !m_Resources.AssetDir.empty() && AssetPrefetch::Enabled();
        if (prefetch) AssetPrefetch::LoadNow(path);
        struct ReleaseAtEnd { bool On; const std::string& P; ~ReleaseAtEnd() { if (On) AssetPrefetch::Release(P); } } release{ prefetch, path };
        const double prefetchSeconds = prefetch ? AssetPrefetch::LastStats(path).Seconds : 0.0;

        json root;
        try {
            if (!AssetPrefetch::TakeScene(path, root)) {
                std::ifstream file(path);
                if (!file) { ENGINE_ERROR("Could not open scene file: {}", path); return false; }
                file >> root;
            }
        }
        catch (const std::exception& ex) {
            ENGINE_ERROR("Scene file is not valid JSON: {}", ex.what());
            return false;
        }

        // Parse everything into a temporary list first so a bad file can't wreck the live scene
        Scene temp;   // entities are built here, then the registry is swapped in

        std::vector<std::pair<entt::entity, std::vector<uint64_t>>> instanceRoots;   // synced once all are loaded
        try {
            const json& entities = root.at("entities");
            size_t loaded = 0;
            for (const auto& j : entities) {
                Splash::Report((float)loaded++ / std::max<size_t>(entities.size(), 1));   // while the app starts
                Entity e = temp.CreateEntity(j.at("name").get<std::string>());
                if (j.contains("transform")) TransformFromJson(j["transform"], e.Get<TransformComponent>());
                if (j.contains("id")) e.Add<IDComponent>(IDComponent{ j["id"].get<uint64_t>() });   // else the new one stays
                if (j.contains("parent")) e.Add<ParentComponent>(ParentComponent{ j["parent"].get<uint64_t>() });

                const std::string prefab = j.value("prefab", std::string());
                const uint64_t node = j.value("node", uint64_t(0));
                if (!prefab.empty() && !HasComponentKeys(j)) {
                    // A link: the prefab node as it is now, with this part's overrides on top. A child
                    // part without a stored transform takes its node's.
                    const json overrides = j.contains("overrides") ? j["overrides"] : json::object();
                    if (!m_Prefabs || !m_Prefabs->ApplyPrefabTo(e, prefab, node, overrides, !j.contains("transform"))) {
                        ENGINE_WARN("'{}' links to prefab {}, which could not be loaded: kept as an empty entity",
                            e.Get<TagComponent>().Tag, prefab);
                        e.Add<PrefabComponent>(PrefabComponent{ prefab, node });
                    }
                    if (node == 0)
                        instanceRoots.emplace_back(e.GetHandle(), j.value("removedNodes", std::vector<uint64_t>{}));
                }
                else {
                    ComponentsFromJson(j, e, m_Resources);
                    if (!prefab.empty()) e.Add<PrefabComponent>(PrefabComponent{ prefab, node });   // an older full-copy instance
                }
            }
            Splash::Report(1.0f, "Setting up the scene");     // while the app starts
            // Bring every instance's structure up to date with its prefab: parts the prefab gained
            // appear (unless this instance deleted them), parts it lost become plain entities
            if (m_Prefabs)
                for (auto& [h, removed] : instanceRoots) m_Prefabs->SyncInstance(temp, Entity(h, &temp), removed);
        }
        catch (const std::exception& ex) {
            ENGINE_ERROR("Scene file is malformed: {}", ex.what());
            return false;
        }

        // Settings parse into copies too, so a bad value leaves everything as it was
        SceneSettings parsedSettings = settings ? *settings : SceneSettings{};
        SceneSections sections = SceneSections::From(m_Scene);
        if (root.contains("settings")) {
            std::string why;
            if (!SettingsFromJson(root["settings"], parsedSettings, sections, &why)) {
                ENGINE_ERROR("Scene settings are malformed: {}", why);
                return false;
            }
        }

        // Success: clear the live scene and copy the entities across
        m_Scene.Clear();
        for (auto handle : temp.Registry().view<TagComponent>())
            m_Scene.CreateFromSnapshot(temp.CaptureEntity(handle));


        if (root.contains("settings")) {
            sections.ApplyTo(m_Scene);
            m_Scene.Map.Revision++;                       // a new level: its picture loads fresh
            if (settings) *settings = parsedSettings;
        }

        {
            const AssetPrefetch::Stats ps = prefetch ? AssetPrefetch::LastStats(path) : AssetPrefetch::Stats{};
            ENGINE_INFO("Loaded scene from {} in {:.0f} ms (read ahead {:.0f} ms: {} of {} models, {} of {} files used; then models {:.0f} ms, textures {:.0f} ms)", path,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), prefetchSeconds * 1000.0,
                ps.ModelsTaken, ps.Models, ps.FilesTaken, ps.Files,
                (Model::LoadSeconds() - model0) * 1000.0, (Texture2D::LoadSeconds() - tex0) * 1000.0);
        }
        return true;
    }

} // namespace Engine
