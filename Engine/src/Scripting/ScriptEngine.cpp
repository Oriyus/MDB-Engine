#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindApi() {
        sol::state& lua = *Lua;
        lua.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table);

        // ---- vec3 (a copy: `local p = self.position; p.y = 2; self.position = p`)
        lua.new_usertype<glm::vec3>("vec3",
            sol::call_constructor, sol::constructors<glm::vec3(), glm::vec3(float), glm::vec3(float, float, float)>(),
            "x", &glm::vec3::x,
            "y", &glm::vec3::y,
            "z", &glm::vec3::z,
            "length", [](const glm::vec3& v) { return glm::length(v); },
            "normalize", [](const glm::vec3& v) { float l = glm::length(v); return l > 0.0f ? v / l : glm::vec3(0.0f); },
            "dot", [](const glm::vec3& a, const glm::vec3& b) { return glm::dot(a, b); },
            "cross", [](const glm::vec3& a, const glm::vec3& b) { return glm::cross(a, b); },
            sol::meta_function::addition, [](const glm::vec3& a, const glm::vec3& b) { return a + b; },
            sol::meta_function::subtraction, [](const glm::vec3& a, const glm::vec3& b) { return a - b; },
            sol::meta_function::unary_minus, [](const glm::vec3& a) { return -a; },
            sol::meta_function::multiplication, sol::overload(
                [](const glm::vec3& a, float s) { return a * s; },
                [](float s, const glm::vec3& a) { return a * s; },
                [](const glm::vec3& a, const glm::vec3& b) { return a * b; }),
            sol::meta_function::division, [](const glm::vec3& a, float s) { return a / s; },
            sol::meta_function::equal_to, [](const glm::vec3& a, const glm::vec3& b) { return a == b; },
            sol::meta_function::to_string, [](const glm::vec3& v) {
                return "vec3(" + std::to_string(v.x) + ", " + std::to_string(v.y) + ", " + std::to_string(v.z) + ")";
            });

        // ---- component views
        lua.new_usertype<MeshRef>("Mesh", sol::no_constructor,
            // Per-object overrides of the material's values (MeshOverrides): reading gives the override, else the first
            // part's material value; clear_overrides() puts the material's back
            "color", sol::property(
                [](const MeshRef& m) { auto& mr = m.E.Get<MeshRendererComponent>(); return mr.Overrides.Color.value_or(PartMaterialOf(mr).Color); },
                [](const MeshRef& m, const glm::vec3& v) { m.E.Get<MeshRendererComponent>().Overrides.Color = v; }),
            "emissive", sol::property(
                [](const MeshRef& m) { auto& mr = m.E.Get<MeshRendererComponent>(); return mr.Overrides.Emissive.value_or(PartMaterialOf(mr).EmissiveColor); },
                [](const MeshRef& m, const glm::vec3& v) { m.E.Get<MeshRendererComponent>().Overrides.Emissive = v; }),
            "metallic", sol::property(
                [](const MeshRef& m) { auto& mr = m.E.Get<MeshRendererComponent>(); return mr.Overrides.Metallic.value_or(PartMaterialOf(mr).Metallic); },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().Overrides.Metallic = std::clamp(v, 0.0f, 1.0f); }),
            "roughness", sol::property(
                [](const MeshRef& m) { auto& mr = m.E.Get<MeshRendererComponent>(); return mr.Overrides.Roughness.value_or(PartMaterialOf(mr).Roughness); },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().Overrides.Roughness = std::clamp(v, 0.0f, 1.0f); }),
            "clear_overrides", [](const MeshRef& m) { m.E.Get<MeshRendererComponent>().Overrides = {}; },
            // opacity below 1 on an opaque mesh makes it see-through (alpha_mode "blend")
            "opacity", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().Opacity; },
                [](const MeshRef& m, float v) {
                    auto& mr = m.E.Get<MeshRendererComponent>();
                    mr.Opacity = std::clamp(v, 0.0f, 1.0f);
                    if (mr.Opacity < 1.0f && mr.Alpha == AlphaMode::Opaque) mr.Alpha = AlphaMode::Blend;
                }),
            "alpha_mode", sol::property(
                [](const MeshRef& m) { return std::string(AlphaModeToString(m.E.Get<MeshRendererComponent>().Alpha)); },
                [](const MeshRef& m, const std::string& v) { m.E.Get<MeshRendererComponent>().Alpha = AlphaModeFromString(v); }),
            "alpha_cutoff", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().AlphaCutoff; },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().AlphaCutoff = v; }),
            // static: merged with other static parts of the same material when Play starts (set it before Play)
            "static", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().Static; },
                [](const MeshRef& m, bool v) { m.E.Get<MeshRendererComponent>().Static = v; }),
            "wind", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().Wind; },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().Wind = std::max(v, 0.0f); }),
            "specular", sol::readonly_property(  // the material's (change it in the material file)
                [](const MeshRef& m) { return PartMaterialOf(m.E.Get<MeshRendererComponent>()).Specular; }),
            "double_sided", sol::property(       // back faces drawn too (a plane seen from behind)
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().DoubleSided; },
                [](const MeshRef& m, bool v) { m.E.Get<MeshRendererComponent>().DoubleSided = v; }),
            "cast_shadows", sol::property(
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().CastShadows; },
                [](const MeshRef& m, bool v) { m.E.Get<MeshRendererComponent>().CastShadows = v; }),
            "unlit", sol::readonly_property(     // the material's
                [](const MeshRef& m) { return PartMaterialOf(m.E.Get<MeshRendererComponent>()).Unlit; }),
            "geometry", sol::property(
                [this](const MeshRef& m) {
                    const auto& g = m.E.Get<MeshRendererComponent>().Geometry;
                    return Resources.GeometryName ? Resources.GeometryName(g) : std::string();
                },
                [this](const MeshRef& m, const std::string& name) {
                    auto g = Resources.FindGeometry ? Resources.FindGeometry(name) : nullptr;
                    if (!g) throw std::runtime_error("unknown geometry '" + name + "'");
                    m.E.Get<MeshRendererComponent>().Geometry = g;
                }),
            // Levels of detail: { { geometry = name, distance = metres }, ... } (a copy; assign a whole list)
            "lods", sol::property(
                [this](const MeshRef& m) {
                    sol::table t = Lua->create_table();
                    int i = 1;
                    for (const MeshLod& l : m.E.Get<MeshRendererComponent>().Lods)
                        t[i++] = Lua->create_table_with("geometry", Resources.GeometryName ? Resources.GeometryName(l.Geometry) : std::string(),
                            "distance", l.Distance);
                    return t;
                },
                [this](const MeshRef& m, sol::table t) {
                    auto& mr = m.E.Get<MeshRendererComponent>();
                    mr.Lods = ParseLods(t);
                    mr.LodLevel = 0;
                }),
            // Simplified levels made from the model file: { levels = 3, ratio = 0.5 } (each keeps `ratio` of the
            // triangles of the one before); returns the new lods list
            "generate_lods", [this](const MeshRef& m, sol::optional<sol::object> spec) {
                auto& mr = m.E.Get<MeshRendererComponent>();
                GenerateLods(mr, spec ? *spec : sol::make_object(*Lua, true));
                sol::table t = Lua->create_table();
                int i = 1;
                for (const MeshLod& l : mr.Lods)
                {
                    const Model* lm = dynamic_cast<const Model*>(l.Geometry.get());
                    t[i++] = Lua->create_table_with("geometry", Resources.GeometryName(l.Geometry), "distance", l.Distance,
                        "triangles", l.Geometry ? l.Geometry->TriangleCount() : 0u, "cached", lm && lm->SimplifiedFromCache());
                }
                return t;
            },
            // Triangles of a level (0 = the main geometry, default; 1.. = Lods)
            "triangles", [](const MeshRef& m, sol::optional<int> level) {
                const auto& mr = m.E.Get<MeshRendererComponent>();
                const int k = level.value_or(0);
                if (k < 0 || k > (int)mr.Lods.size()) throw std::runtime_error("triangles: no level " + std::to_string(k));
                const auto& g = k == 0 ? mr.Geometry : mr.Lods[k - 1].Geometry;
                return g ? g->TriangleCount() : 0u;
            },
            "cull_distance", sol::property(      // metres; 0 = drawn at any distance
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().CullDistance; },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().CullDistance = std::max(v, 0.0f); }),
            "impostor_distance", sol::property(  // metres (scaled like the levels); 0 = never an impostor
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().ImpostorDistance; },
                [](const MeshRef& m, float v) { m.E.Get<MeshRendererComponent>().ImpostorDistance = std::max(v, 0.0f); }),
            "impostor", sol::readonly_property(  // drawn as its impostor card last frame
                [](const MeshRef& m) { return m.E.Get<MeshRendererComponent>().ImpostorShown; }),
            // Blend shapes (morph targets of the model): their names
            "blend_shapes", sol::readonly_property([this](const MeshRef& m) {
                sol::table t = Lua->create_table();
                if (const Model* model = dynamic_cast<const Model*>(m.E.Get<MeshRendererComponent>().Geometry.get()))
                    for (size_t i = 0; i < model->MorphNames().size(); i++) t[i + 1] = model->MorphNames()[i];
                return t;
            }),
            // A blend shape's weight now (0..1: the animation's or the file's default, + what was set, + lip sync)
            "blend_shape", [](const MeshRef& m, const std::string& name) {
                const auto& mr = m.E.Get<MeshRendererComponent>();
                const Model* model = dynamic_cast<const Model*>(mr.Geometry.get());
                const int i = model ? model->FindMorph(name) : -1;
                if (i < 0) throw std::runtime_error("blend_shape: no blend shape '" + name + "'");
                std::vector<float> w;
                m.E.Owner->BlendShapeWeights(m.E.Handle, mr, w);
                return w[i];
            },
            // Set the weight added to a blend shape (saved with the entity; 0 removes it)
            "set_blend_shape", [](const MeshRef& m, const std::string& name, float weight) {
                auto& mr = m.E.Get<MeshRendererComponent>();
                const Model* model = dynamic_cast<const Model*>(mr.Geometry.get());
                if (!model || model->FindMorph(name) < 0) throw std::runtime_error("set_blend_shape: no blend shape '" + name + "'");
                auto it = std::find_if(mr.BlendShapes.begin(), mr.BlendShapes.end(), [&](const auto& p) { return p.first == name; });
                if (weight == 0.0f) { if (it != mr.BlendShapes.end()) mr.BlendShapes.erase(it); }
                else if (it != mr.BlendShapes.end()) it->second = weight;
                else mr.BlendShapes.emplace_back(name, weight);
            },
            // The weight set on a blend shape (0 when none)
            "blend_shape_set", [](const MeshRef& m, const std::string& name) {
                for (const auto& [n, w] : m.E.Get<MeshRendererComponent>().BlendShapes) if (n == name) return w;
                return 0.0f;
            },
            "clear_blend_shapes", [](const MeshRef& m) { m.E.Get<MeshRendererComponent>().BlendShapes.clear(); },
            // Material files ("Materials/x.mat"): material = the first part's (setting it gives every part that one),
            // materials = one per part (a copy; assign a whole list, "" = the part's own values)
            "material", sol::property(
                [](const MeshRef& m) {
                    const auto& mats = m.E.Get<MeshRendererComponent>().Materials;
                    return mats.empty() ? std::string() : mats[0].Path;
                },
                [this](const MeshRef& m, const std::string& path) {
                    auto& mr = m.E.Get<MeshRendererComponent>();
                    const size_t parts = mr.Geometry ? std::max<size_t>(mr.Geometry->SubmeshCount(), 1) : 1;
                    const MaterialSlot slot = MaterialSlotFor(path);      // first: a missing file changes nothing
                    mr.Materials.clear();
                    if (!path.empty()) mr.Materials.assign(parts, slot);
                }),
            "materials", sol::property(
                [this](const MeshRef& m) {
                    sol::table t = Lua->create_table();
                    int i = 1;
                    for (const MaterialSlot& s : m.E.Get<MeshRendererComponent>().Materials) t[i++] = s.Path;
                    return t;
                },
                [this](const MeshRef& m, sol::table t) {
                    auto& mr = m.E.Get<MeshRendererComponent>();
                    mr.Materials = ParseMaterialSlots(t);
                }),
            "lod", sol::readonly_property(       // the level drawn last frame: 0 = geometry, #lods + 1 = culled
                [](const MeshRef& m) { return (int)m.E.Get<MeshRendererComponent>().LodLevel; }));

        lua.new_usertype<LightRef>("Light", sol::no_constructor,
            "color", sol::property(
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Color; },
                [](const LightRef& l, const glm::vec3& v) { l.E.Get<PointLightComponent>().Color = v; }),
            "intensity", sol::property(
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Intensity; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Intensity = v; }),
            "shadows", sol::property(
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CastShadows; },
                [](const LightRef& l, bool v) { l.E.Get<PointLightComponent>().CastShadows = v; }),
            "range", sol::property(              // metres; 0 = automatic (from the brightness)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Range; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Range = std::max(v, 0.0f); }),
            "radius", sol::property(             // the light's size in metres (0 = a point): wider highlights, softer shadows
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Radius; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Radius = std::clamp(v, 0.0f, 5.0f); }),
            "shape", sol::property(              // "sphere" (a point or ball), "tube" (along local X), "rect" (local X by Y, shining along -Z)
                [](const LightRef& l) {
                    const LightShape s = l.E.Get<PointLightComponent>().Shape;
                    return std::string(s == LightShape::Tube ? "tube" : s == LightShape::Rect ? "rect" : "sphere");
                },
                [](const LightRef& l, const std::string& v) {
                    if (v != "sphere" && v != "tube" && v != "rect") throw std::runtime_error("light.shape: \"sphere\", \"tube\" or \"rect\"");
                    l.E.Get<PointLightComponent>().Shape = v == "tube" ? LightShape::Tube : v == "rect" ? LightShape::Rect : LightShape::Sphere;
                }),
            "width", sol::property(              // an area light's width (a tube's length), metres before the entity's scale
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Size.x; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Size.x = std::clamp(v, 0.0f, 100.0f); }),
            "height", sol::property(             // a rect light's height
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().Size.y; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().Size.y = std::clamp(v, 0.0f, 100.0f); }),
            "contact_shadows", sol::property(    // a short screen-space ray darkens what shadow maps miss
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().ContactShadows; },
                [](const LightRef& l, bool v) { l.E.Get<PointLightComponent>().ContactShadows = v; }),
            "baked_shadows", sol::property(      // lightmap bakes keep its shadows (a shadowmask channel)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().BakedShadows; },
                [](const LightRef& l, bool v) { l.E.Get<PointLightComponent>().BakedShadows = v; }),
            "spot_angle", sol::property(         // the cone's full angle in degrees along local -Z; 0 = a point light
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().SpotAngle; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().SpotAngle = std::clamp(v, 0.0f, 179.0f); }),
            "spot_blend", sol::property(         // the share of the cone's edge that fades (0..1)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().SpotBlend; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().SpotBlend = std::clamp(v, 0.0f, 1.0f); }),
            "cookie", sol::property(             // an image under Assets the light shines through ("" = none): spots project it, points wrap it round as a panorama
                [this](const LightRef& l) {
                    const auto& c = l.E.Get<PointLightComponent>().Cookie;
                    std::string n = c && Resources.TextureName ? Resources.TextureName(c) : std::string();
                    return n.rfind("texture:", 0) == 0 ? n.substr(8) : n;
                },
                [this](const LightRef& l, const std::string& path) {
                    auto& p = l.E.Get<PointLightComponent>();
                    if (path.empty()) { p.Cookie = nullptr; return; }
                    auto t = Resources.FindTexture ? Resources.FindTexture("texture:" + path) : nullptr;
                    if (!t || !t->GetID()) throw std::runtime_error("light.cookie: no image '" + path + "'");
                    p.Cookie = t;
                }),
            "profile", sol::property(            // an IES profile under Assets (".ies"; "" = none): brightness by direction, 0 degrees along local -Z
                [this](const LightRef& l) {
                    const auto& c = l.E.Get<PointLightComponent>().Profile;
                    std::string n = c && Resources.TextureName ? Resources.TextureName(c) : std::string();
                    return n.rfind("texture:", 0) == 0 ? n.substr(8) : n;
                },
                [this](const LightRef& l, const std::string& path) {
                    auto& p = l.E.Get<PointLightComponent>();
                    if (path.empty()) { p.Profile = nullptr; return; }
                    auto t = Resources.FindTexture ? Resources.FindTexture("texture:" + path) : nullptr;
                    if (!t || !t->GetID()) throw std::runtime_error("light.profile: no profile '" + path + "'");
                    p.Profile = t;
                }),
            "cookie_columns", sol::property(     // a flipbook cookie: frames across (1..64)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CookieColumns; },
                [](const LightRef& l, int v) { l.E.Get<PointLightComponent>().CookieColumns = std::clamp(v, 1, 64); }),
            "cookie_rows", sol::property(        // frames down (1..64)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CookieRows; },
                [](const LightRef& l, int v) { l.E.Get<PointLightComponent>().CookieRows = std::clamp(v, 1, 64); }),
            "cookie_fps", sol::property(         // frames a second (0 = hold cookie_frame)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CookieFps; },
                [](const LightRef& l, float v) { l.E.Get<PointLightComponent>().CookieFps = std::clamp(v, 0.0f, 240.0f); }),
            "cookie_frame", sol::property(       // the frame shown (0 = the first; with a rate, where it starts)
                [](const LightRef& l) { return l.E.Get<PointLightComponent>().CookieFrame; },
                [](const LightRef& l, int v) { l.E.Get<PointLightComponent>().CookieFrame = std::max(v, 0); }),
            "reach", sol::readonly_property(     // the range in use: Range, or the automatic one
                [](const LightRef& l) { const auto& p = l.E.Get<PointLightComponent>(); return p.Range > 0.0f ? p.Range : AutoPointLightRange(p.Color * p.Intensity); }));

        // A character controller (CharacterControllerComponent, PhysicsWorld): walking, jumping, ground state
        auto charPhys = [this](const CharRef& c) -> PhysicsWorld& {
            c.E.Get<CharacterControllerComponent>();          // throws if the entity or component is gone
            if (!Physics) throw std::runtime_error("no physics here");
            return *Physics;
        };
        auto charComp = [](const CharRef& c) -> CharacterControllerComponent& { return c.E.Get<CharacterControllerComponent>(); };
        lua.new_usertype<CharRef>("Character", sol::no_constructor,
            "move", [charPhys](const CharRef& c, const glm::vec3& v) { charPhys(c).SetCharacterMove(c.E.Handle, v); },
            "wanted", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterMove(c.E.Handle); }),
            "jump", [charPhys](const CharRef& c, float speed) { return charPhys(c).CharacterJump(c.E.Handle, speed); },
            // Move at once by velocity x dt (no gravity added: the velocity is all of it), for on_net_simulate; the
            // fixed steps leave it alone this frame. Returns grounded.
            "step", [this, charPhys](const CharRef& c, const glm::vec3& v, float dt) {
                bool grounded = false;
                charPhys(c).StepCharacterNow(*ActiveScene, c.E.Handle, v, dt, &grounded);
                return grounded;
            },
            "velocity", sol::property(
                [charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).Velocity; },
                [charPhys](const CharRef& c, const glm::vec3& v) { charPhys(c).SetCharacterVelocity(c.E.Handle, v); }),
            "grounded", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).Grounded; }),
            "on_steep_ground", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).OnSteepGround; }),
            "ground_normal", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).GroundNormal; }),
            "ground_velocity", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).GroundVelocity; }),
            "ground_point", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).GroundPoint; }),
            "ground_entity", sol::readonly_property([this, charPhys](const CharRef& c) -> sol::object {
                const entt::entity g = charPhys(c).GetCharacterState(c.E.Handle).GroundEntity;
                return g == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(g);
            }),
            // Crouch / stand up: a new height (and radius) with the feet kept where they are. False if there is no room.
            "set_size", [charPhys, charComp](const CharRef& c, float height, sol::optional<float> radius) {
                const auto& cc = charComp(c);
                const float r = radius.value_or(cc.Radius);
                glm::vec3 center = cc.Center;
                center.y += 0.5f * (height - cc.Height);       // the bottom stays put
                return charPhys(c).SetCharacterShape(c.E.Handle, height, r, center);
            },
            "radius", sol::readonly_property([charComp](const CharRef& c) { return charComp(c).Radius; }),
            "height", sol::readonly_property([charComp](const CharRef& c) { return charComp(c).Height; }),
            "center", sol::readonly_property([charComp](const CharRef& c) { return charComp(c).Center; }),
            "max_slope", sol::property([charComp](const CharRef& c) { return charComp(c).MaxSlope; },
                [charComp](const CharRef& c, float v) { charComp(c).MaxSlope = v; }),
            "step_height", sol::property([charComp](const CharRef& c) { return charComp(c).StepHeight; },
                [charComp](const CharRef& c, float v) { charComp(c).StepHeight = v; }),
            "stick_down", sol::property([charComp](const CharRef& c) { return charComp(c).StickDown; },
                [charComp](const CharRef& c, float v) { charComp(c).StickDown = v; }),
            "mass", sol::property([charComp](const CharRef& c) { return charComp(c).Mass; },
                [charComp](const CharRef& c, float v) { charComp(c).Mass = v; }),
            "push_strength", sol::property([charComp](const CharRef& c) { return charComp(c).PushStrength; },
                [charComp](const CharRef& c, float v) { charComp(c).PushStrength = v; }),
            "gravity_scale", sol::property([charComp](const CharRef& c) { return charComp(c).GravityScale; },
                [charComp](const CharRef& c, float v) { charComp(c).GravityScale = v; }),
            "pushable", sol::property([charComp](const CharRef& c) { return charComp(c).Pushable; },
                [charComp](const CharRef& c, bool v) { charComp(c).Pushable = v; }),
            "avoid", sol::property([charComp](const CharRef& c) { return charComp(c).Avoid; },
                [charComp](const CharRef& c, bool v) { charComp(c).Avoid = v; }),
            "avoid_priority", sol::property([charComp](const CharRef& c) { return charComp(c).AvoidPriority; },
                [charComp](const CharRef& c, float v) { charComp(c).AvoidPriority = v; }),
            "avoid_horizon", sol::property([charComp](const CharRef& c) { return charComp(c).AvoidHorizon; },
                [charComp](const CharRef& c, float v) { charComp(c).AvoidHorizon = v; }),
            "avoid_yield", sol::property([charComp](const CharRef& c) { return charComp(c).AvoidYield; },
                [charComp](const CharRef& c, float v) { charComp(c).AvoidYield = v; }),
            "steer", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).Steer; }),
            // water: swim (on / off), swim_depth (m of water over the feet), swim_speed (x the move); read-only swimming,
            // water_depth, water (the entity or nil)
            "swim", sol::property([charComp](const CharRef& c) { return charComp(c).Swim; },
                [charComp](const CharRef& c, bool v) { charComp(c).Swim = v; }),
            "swim_depth", sol::property([charComp](const CharRef& c) { return charComp(c).SwimDepth; },
                [charComp](const CharRef& c, float v) { charComp(c).SwimDepth = std::max(v, 0.05f); }),
            "swim_speed", sol::property([charComp](const CharRef& c) { return charComp(c).SwimSpeed; },
                [charComp](const CharRef& c, float v) { charComp(c).SwimSpeed = std::max(v, 0.0f); }),
            "swimming", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).Swimming; }),
            "water_depth", sol::readonly_property([charPhys](const CharRef& c) { return charPhys(c).GetCharacterState(c.E.Handle).WaterDepth; }),
            "water", sol::readonly_property([this, charPhys](const CharRef& c) -> sol::object {
                const entt::entity w = charPhys(c).GetCharacterState(c.E.Handle).Water;
                return w == entt::null ? sol::make_object(*Lua, sol::lua_nil) : MakeEntity(w);
            }));

        lua.new_usertype<BodyRef>("Body", sol::no_constructor,
            "velocity", sol::property(
                [this](const BodyRef& b) { b.E.Get<RigidBodyComponent>(); return Physics->GetLinearVelocity(b.E.Handle); },
                [this](const BodyRef& b, const glm::vec3& v) { b.E.Get<RigidBodyComponent>(); Physics->SetLinearVelocity(b.E.Handle, v); }),
            "angular_velocity", sol::property(
                [this](const BodyRef& b) { b.E.Get<RigidBodyComponent>(); return Physics->GetAngularVelocity(b.E.Handle); },
                [this](const BodyRef& b, const glm::vec3& v) { b.E.Get<RigidBodyComponent>(); Physics->SetAngularVelocity(b.E.Handle, v); }),
            "type", sol::readonly_property([](const BodyRef& b) { return std::string(BodyTypeName(b.E.Get<RigidBodyComponent>().Type)); }),
            "trigger", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().IsTrigger; }),
            "lock_rotation", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().LockRotation; }),
            "nav_obstacle", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().NavObstacle; }),
            // a trigger also reports kinematic / static bodies (add_body{ trigger = true, detect_kinematic, detect_static })
            "detect_kinematic", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().DetectKinematic; }),
            "detect_static", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().DetectStatic; }),
            "buoyancy", sol::property(
                [](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().Buoyancy; },
                [](const BodyRef& b, float v) { b.E.Get<RigidBodyComponent>().Buoyancy = std::max(v, 0.0f); }),
            // how much of its box is under water (0..1) and which water (nil when dry); last physics step
            "submerged", sol::readonly_property([this](const BodyRef& b) { WaterState s; return Physics && Physics->GetWaterState(b.E.Handle, s) ? s.Submerged : 0.0f; }),
            "water", sol::readonly_property([this](const BodyRef& b) -> sol::object {
                WaterState s;
                if (!Physics || !Physics->GetWaterState(b.E.Handle, s) || !b.E.Owner->Registry().valid(s.Water)) return sol::make_object(*Lua, sol::lua_nil);
                return MakeEntity(s.Water);
            }),
            "mass", sol::readonly_property([](const BodyRef& b) { return b.E.Get<RigidBodyComponent>().Mass; }),
            "add_force", [this](const BodyRef& b, const glm::vec3& f) { b.E.Get<RigidBodyComponent>(); Physics->AddForce(b.E.Handle, f); },
            "add_impulse", [this](const BodyRef& b, const glm::vec3& i) { b.E.Get<RigidBodyComponent>(); Physics->AddImpulse(b.E.Handle, i); });

        BindEntityApi();                 // the Entity usertype (ScriptBindEntity.cpp)
        BindSceneApi();                  // scene.*, prefab.*, lightmaps.* (ScriptBindScene.cpp)
        BindUIApi();                     // ui.* (ScriptBindUI.cpp)
        BindAudioApi();                  // audio.* (ScriptBindAudio.cpp)
        BindVisualScriptApi();           // vscript.* (ScriptBindVisual.cpp)
        BindLobbyApi();                  // lobby.* (ScriptBindLobby.cpp)
        BindFractureApi();               // fracture.*, e.fracture (ScriptFracture.cpp)
        BindMotionApi();                 // motion.*, e.motion (ScriptMotion.cpp)
        BindViewsApi();                  // component views (ScriptBindViews.cpp, ScriptBindPhysicsViews.cpp, ScriptBindViews2.cpp)
        BindPhysicsViewsApi();
        BindViews2Api();
        BindInputApi();                  // input.* (ScriptBindInput.cpp)
        BindNavigation();                // nav.* and scene.screen_ray / pick
        BindNavMesh();                   // navmesh.*

        // ---- shared: one table every script sees (globals are per entity), for game-wide state
        lua["shared"] = lua.create_table();
        lua["game"] = lua.create_table();          // saved with the game, kept across level changes
        BindSaves();
        BindNet();

        // ---- logging: log(...) and print(...) both go to the game log, args joined with spaces
        lua.set_function("__engine_log", [](const std::string& s) { LOG_INFO("[lua] {}", s); });
        lua.script(R"(
            function log(...)
                local parts = {}
                for i = 1, select('#', ...) do parts[i] = tostring((select(i, ...))) end
                __engine_log(table.concat(parts, ' '))
            end
            print = log
        )");
    }

    void ScriptEngine::Impl::DispatchEvents() {
        for (int round = 0; round < 8 && !Events.empty(); round++) {
            std::vector<QueuedEvent> batch;
            batch.swap(Events);
            std::vector<entt::entity> handles;
            for (auto& [h, inst] : Instances) handles.push_back(h);
            for (const QueuedEvent& ev : batch) QuestOnEvent(ev.Name, ev.Data);   // their own events go out next round
            for (const QueuedEvent& ev : batch)
                for (entt::entity h : handles) {
                    auto it = Instances.find(h);
                    if (it == Instances.end() || !it->second.Enabled || !it->second.OnEvent.valid()) continue;
                    Check(it->second.OnEvent(it->second.Self, ev.Name, ev.Data), it->second, "on_event");
                }
        }
        if (!Events.empty()) {
            ReportError("[script] events: still emitting after 8 rounds (events that emit each other?); dropped "
                + std::to_string(Events.size()));
            Events.clear();
        }
    }

    // Scripts/Lib/*.lua (in name order) run once in the shared globals when scripts start: code every
    // script can call, without each one loading it. The engine's libraries first (EngineAssets/Scripts/Lib:
    // the dialogue runner), then the project's own (Assets/Scripts/Lib), which may build on them.
    void ScriptEngine::Impl::LoadLibraries() {
        namespace fs = std::filesystem;
        std::vector<std::string> roots = { EngineDir, AssetDir };
        {   // then each DLC / mod's own (lowest priority first)
            const auto mounts = Mounts::List();
            for (auto it = mounts.rbegin(); it != mounts.rend(); ++it) roots.push_back(it->Folder);
        }
        for (const std::string& root : roots) {
            std::error_code ec;
            if (root.empty()) continue;
            const fs::path dir = fs::u8path(root) / "Scripts" / "Lib";
            if (!fs::is_directory(dir, ec)) continue;
            std::vector<fs::path> files;
            for (const auto& f : fs::directory_iterator(dir, ec))
                if (f.path().extension() == ".lua") files.push_back(f.path());
            std::sort(files.begin(), files.end());
            for (const fs::path& f : files) {
                auto r = Lua->safe_script_file(f.string(), sol::script_pass_on_error);
                if (!r.valid()) {
                    sol::error err = r;
                    ReportError("[script] Scripts/Lib/" + f.filename().string() + " (load): " + err.what());
                }
            }
        }
    }

    // ---------------------------------------------------------------- instances
    void ScriptEngine::Impl::ReportError(const std::string& msg) {
        ENGINE_ERROR("{}", msg);
        Errors.push_back(msg);
        if (Errors.size() > 8) Errors.erase(Errors.begin());
    }

    bool ScriptEngine::Impl::Check(const sol::protected_function_result& r, ScriptInstance& inst, const char* what) {
        if (r.valid()) return true;
        sol::error err = r;
        std::string msg = err.what();
        if (auto vs = VisualScripts.find(inst.Path); vs != VisualScripts.end()) msg = VSExplainError(msg, inst.Path, vs->second.Graph, vs->second.Compiled);
        ReportError(std::string("[script] ") + inst.Path + " (" + what + "): " + msg);
        inst.Enabled = false;   // one error report, not one per frame
        return false;
    }

    RawInput ScriptEngine::Impl::GatherRaw() {
        RawInput r;
        for (int k = kKeyFirst; k < kKeyCount; k++) if (Input::IsKeyDown(k) || SimKeys[k]) r.Keys.push_back((uint16_t)k);
        for (int b = 0; b < kMouseCount; b++) if (Input::IsMouseButtonDown(b)) r.Mouse |= 1u << b;
        r.Pad = SimPad ? SimPadState : Input::Gamepad();
        if (SimPointer) { r.PtrX = Sim.X; r.PtrY = Sim.Y; r.PtrInside = Sim.Inside; r.PtrDown = Sim.Down; r.PtrRight = Sim.RightDown; r.Wheel = Sim.Wheel; }
        else { r.PtrX = DevPtrX; r.PtrY = DevPtrY; r.PtrInside = DevPtrInside; r.PtrDown = DevPtrDown; r.PtrRight = DevPtrRight; r.Wheel = DevWheel; }
        // Mouse look: how far the held cursor moved since the last frame (nothing while it is free)
        if (SimMouse) { r.MouseDX = SimMouseDX; r.MouseDY = SimMouseDY; }
        else if (MouseLockApplied) {
            const auto [x, y] = Input::GetMousePosition();
            if (MousePrevValid) { r.MouseDX = x - MousePrevX; r.MouseDY = y - MousePrevY; }
            MousePrevX = x; MousePrevY = y; MousePrevValid = true;
        }
        if (KeyboardAllowed) r.Text = Input::TextEvents();
        r.Text.insert(r.Text.end(), SimText.begin(), SimText.end());
        SimText.clear();
        r.Aspect = DevAspect;
        return r;
    }

    void ScriptEngine::Impl::SampleInput(const RawInput& raw) {
        KeyPrev = KeyNow;
        MousePrev = MouseNow;
        PadPrev = PadNow;
        // While a text field has the keyboard the game sees no keys; keys still held when it lets go stay up until
        // released (the Enter that submitted a name doesn't also press "interact")
        const bool typing = UIC.KeyboardFocused();
        std::array<bool, kKeyCount> held{};
        for (uint16_t k : raw.Keys) if (k < kKeyCount) held[k] = true;
        for (int k = kKeyFirst; k < kKeyCount; k++) {
            const bool down = held[k];
            if (typing) KeyMasked[k] = down;
            else if (!down) KeyMasked[k] = false;
            KeyNow[k] = down && !typing && !KeyMasked[k];
        }
        for (int b = 0; b < kMouseCount; b++)       MouseNow[b] = (raw.Mouse >> b) & 1u;
        PadNow = raw.Pad;
        ApplyGamepadDeadZones(PadNow, Actions.StickDeadZone, Actions.TriggerDeadZone);

        InputFrame frame;
        frame.Keys = KeyNow.data();   frame.KeyCount = kKeyCount;
        frame.Mouse = MouseNow.data(); frame.MouseCount = kMouseCount;
        frame.Pad = &PadNow;
        Actions.Update(frame);

        // The device used last (for button prompts): a key or mouse press, or a pad button / a stick pushed past half
        bool keyboard = false, pad = false;
        for (int k = kKeyFirst; k < kKeyCount && !keyboard; k++) keyboard = KeyNow[k] && !KeyPrev[k];
        for (int b = 0; b < kMouseCount && !keyboard; b++)       keyboard = MouseNow[b] && !MousePrev[b];
        if (PadNow.Connected) {
            for (int b = 0; b < Pad::ButtonCount && !pad; b++) pad = PadNow.Buttons[b] && !PadPrev.Buttons[b];
            for (int a = 0; a < Pad::AxisCount && !pad; a++)
                pad = std::abs(PadNow.Axes[a]) >= 0.5f && std::abs(PadPrev.Axes[a]) < 0.5f;
        }
        if (pad) LastDevice = "gamepad";
        else if (keyboard) LastDevice = "keyboard";
    }

    void ScriptEngine::Impl::LoadInputMap() {
        std::string error;
        std::vector<std::string> warnings;
        if (!BaseActions.LoadFile(Mounts::File(AssetDir, InputMap::kPath), error, warnings)) ReportError("[input] " + error);
        BaseActions.AddMissing(nlohmann::json::parse(InputMap::UIDefaultJson()), warnings);   // ui_up ... ui_secondary unless the file has them
        for (const auto& w : warnings) ReportError("[input] " + w);
        Actions = BaseActions;
        ApplyInputOverrides();
    }

    void ScriptEngine::Impl::ApplyInputOverrides() {
        InputMap next = BaseActions;
        std::vector<std::string> warnings;
        next.ApplyOverrides(InputOverrides, warnings);
        for (const auto& w : warnings) LOG_WARN("[input] player bindings: {}", w);   // a stale settings file: not a script error
        next.CopyStateFrom(Actions);
        Actions = std::move(next);
        // What actually applied (drops entries for actions the project no longer has)
        InputOverrides = Actions.OverridesFrom(BaseActions);
    }

    void ScriptEngine::Impl::StartInstance(entt::entity handle, const std::string& path) {
        if (path.empty()) { Failed.insert(handle); return; }

        ScriptInstance inst;
        inst.Path = path;
        inst.Env = sol::environment(*Lua, sol::create, Lua->globals());   // own globals, falls back to shared ones

        const std::string file = Mounts::File(AssetDir, path);
        const bool visual = std::filesystem::path(path).extension() == ".scriptgraph";
        sol::protected_function_result loaded;
        if (visual) {
            // A visual script: compiled to Lua once per Play (per file), then run like any script
            auto vs = VisualScripts.find(path);
            if (vs == VisualScripts.end()) {
                VisualScriptRun run;
                std::string err;
                if (!VSGraph::Load(file, run.Graph, &err)) { ReportError("[script] " + path + " (load): " + err); Failed.insert(handle); return; }
                run.Compiled = CompileVisualScript(run.Graph, path);
                vs = VisualScripts.emplace(path, std::move(run)).first;
            }
            const VSCompiled& c = vs->second.Compiled;
            if (!c.Ok) {
                std::string msg;
                for (const VSProblem& p : c.Problems)
                    if (!p.Warning) msg += std::string(msg.empty() ? "" : "; ") + (p.Node ? "node " + std::to_string(p.Node) + ": " : "") + p.Message;
                ReportError("[script] " + path + " (load): " + msg);
                Failed.insert(handle);
                return;
            }
            loaded = Lua->safe_script(c.Code, inst.Env, sol::script_pass_on_error, "@" + file);
        }
        else loaded = Lua->safe_script_file(file, inst.Env, sol::script_pass_on_error);
        if (!loaded.valid()) {
            sol::error err = loaded;
            std::string what = err.what();
            if (visual) if (auto vs = VisualScripts.find(path); vs != VisualScripts.end()) what = VSExplainError(what, path, vs->second.Graph, vs->second.Compiled);
            ReportError("[script] " + path + " (load): " + what);
            Failed.insert(handle);
            return;
        }

        inst.Self = MakeEntity(handle);
        inst.OnUpdate = inst.Env["on_update"];
        inst.OnDestroy = inst.Env["on_destroy"];
        inst.OnCollisionBegin = inst.Env["on_collision_begin"];
        inst.OnCollisionEnd = inst.Env["on_collision_end"];
        inst.OnTriggerEnter = inst.Env["on_trigger_enter"];
        inst.OnTriggerExit = inst.Env["on_trigger_exit"];
        inst.OnAnimEvent = inst.Env["on_anim_event"];
        inst.OnSave = inst.Env["on_save"];
        inst.OnLoad = inst.Env["on_load"];
        inst.OnEvent = inst.Env["on_event"];

        sol::protected_function onCreate = inst.Env["on_create"];
        auto& stored = Instances.emplace(handle, std::move(inst)).first->second;
        if (onCreate.valid()) Check(onCreate(stored.Self), stored, "on_create");

        // A restored level (or a stream back from memory): hand the script what its on_save returned
        if (RestoreScripts.empty() && LaterRestore.empty()) return;
        const std::string uid = std::to_string(ActiveScene->GetID(handle));
        nlohmann::json found;
        if (auto d = RestoreScripts.find(uid); d != RestoreScripts.end()) found = *d;
        else if (auto l = LaterRestore.find(uid); l != LaterRestore.end()) { found = std::move(*l); LaterRestore.erase(l); }
        auto it = Instances.find(handle);
        if (found.is_null() || it == Instances.end() || !it->second.Enabled || !it->second.OnLoad.valid()) return;
        sol::object value;
        try { value = FromJson(found); }
        catch (const std::exception& ex) { ReportError("[script] " + path + " (on_load data): " + ex.what()); return; }
        Check(it->second.OnLoad(it->second.Self, value), it->second, "on_load");
    }

    void ScriptEngine::Impl::DestroyInstance(entt::entity handle, bool callOnDestroy) {
        auto it = Instances.find(handle);
        if (it == Instances.end()) return;
        if (callOnDestroy && it->second.Enabled && it->second.OnDestroy.valid())
            Check(it->second.OnDestroy(it->second.Self), it->second, "on_destroy");
        Instances.erase(handle);   // by key: on_destroy may have touched the map
    }

    void ScriptEngine::Impl::StartNewInstances(entt::registry& reg) {
        // Collect first: on_create may spawn entities, which changes the view
        std::vector<std::pair<entt::entity, std::string>> todo;
        for (auto h : reg.view<ScriptComponent>())
            if (!Instances.contains(h) && !Failed.contains(h)) todo.emplace_back(h, reg.get<ScriptComponent>(h).Path);
        for (auto& [h, path] : todo)
            if (reg.valid(h)) StartInstance(h, path);
    }

    void ScriptEngine::Impl::FlushDestroys(Scene& scene) {
        // on_destroy may destroy more entities, so loop until nothing is left
        while (!PendingDestroy.empty()) {
            auto pending = std::move(PendingDestroy);
            PendingDestroy.clear();
            for (auto h : pending) {
                if (!scene.Registry().valid(h)) continue;
                DestroyInstance(h, true);
                scene.DestroyEntity(Entity(h, &scene));
            }
        }

        // Swapped scripts: end the old instance; StartNewInstances starts the new file next frame
        auto restart = std::move(PendingRestart);
        PendingRestart.clear();
        for (auto h : restart) {
            DestroyInstance(h, scene.Registry().valid(h));
            Failed.erase(h);
        }
    }

    // ---------------------------------------------------------------- ScriptEngine
    // music.* (AudioEngine's music player). A bare name is Music/<name>.json.
    void ScriptEngine::Impl::BindMusic(sol::state& lua) {
        sol::table music = lua.create_named_table("music");
        auto trackPath = [](const std::string& name) {
            if (name.find('/') == std::string::npos && name.find('.') == std::string::npos) return "Music/" + name + ".json";
            return name;
        };
        auto syncOf = [](const std::string& s) {
            if (s == "now") return MusicSync::Now;
            if (s == "beat") return MusicSync::Beat;
            if (s == "bar") return MusicSync::Bar;
            if (s == "end") return MusicSync::End;
            throw std::runtime_error("music: unknown sync '" + s + "' (now, beat, bar, end)");
        };
        auto checkKeys = [](const sol::table& t, std::initializer_list<const char*> keys, const char* fn) {
            for (auto& [k, v] : t) {
                bool ok = false;
                if (k.is<std::string>()) for (const char* n : keys) if (k.as<std::string>() == n) ok = true;
                if (!ok) throw std::runtime_error(std::string(fn) + ": unknown key '" + (k.is<std::string>() ? k.as<std::string>() : std::string("?")) + "'");
            }
        };
        // music.play(track, { fade = 1, sync = "bar" | "beat" | "now" | "end", volume = 1, intensity }) -> ok, error
        music.set_function("play", [this, trackPath, syncOf, checkKeys](const std::string& track, sol::optional<sol::table> opts) {
            MusicPlayOptions o;
            if (opts) {
                checkKeys(*opts, { "fade", "sync", "volume", "intensity" }, "music.play");
                o.Fade = std::max(opts->get<sol::optional<float>>("fade").value_or(o.Fade), 0.0f);
                if (auto s = opts->get<sol::optional<std::string>>("sync")) o.Sync = syncOf(*s);
                o.Volume = std::max(opts->get<sol::optional<float>>("volume").value_or(o.Volume), 0.0f);
                if (auto i = opts->get<sol::optional<float>>("intensity")) o.Intensity = std::clamp(*i, 0.0f, 1.0f);
            }
            std::string err;
            const bool ok = Audio && Audio->PlayMusic(trackPath(track), o, &err);
            if (!Audio) err = "no audio";
            return std::make_tuple(ok, ok ? sol::optional<std::string>() : sol::optional<std::string>(err));
        });
        // music.stop({ fade = 1, sync = "now" })
        music.set_function("stop", [this, syncOf, checkKeys](sol::optional<sol::table> opts) {
            float fade = 1.0f;
            MusicSync sync = MusicSync::Now;
            if (opts) {
                checkKeys(*opts, { "fade", "sync" }, "music.stop");
                fade = std::max(opts->get<sol::optional<float>>("fade").value_or(fade), 0.0f);
                if (auto s = opts->get<sol::optional<std::string>>("sync")) sync = syncOf(*s);
            }
            if (Audio) Audio->StopMusic(fade, sync);
        });
        // music.intensity([value [, seconds = 1]]) -> the intensity now (layers follow it over `seconds`)
        music.set_function("intensity", [this](sol::optional<float> v, sol::optional<float> seconds) {
            if (!Audio) return 0.0f;
            if (v) Audio->SetMusicIntensity(*v, seconds.value_or(1.0f));
            return Audio->GetMusicState().Intensity;
        });
        // music.layer(name, volume [, seconds = 1]) -> false if the track has no such layer
        music.set_function("layer", [this](const std::string& name, float volume, sol::optional<float> seconds) {
            return Audio && Audio->SetMusicLayer(name, volume, seconds.value_or(1.0f));
        });
        // music.stinger(sound, { sync = "beat", volume = 1 }) -> ok, error: a one-shot on the music bus, on the beat
        music.set_function("stinger", [this, syncOf, checkKeys](const std::string& sound, sol::optional<sol::table> opts) {
            MusicSync sync = MusicSync::Beat;
            float volume = 1.0f;
            if (opts) {
                checkKeys(*opts, { "sync", "volume" }, "music.stinger");
                if (auto s = opts->get<sol::optional<std::string>>("sync")) sync = syncOf(*s);
                volume = std::max(opts->get<sol::optional<float>>("volume").value_or(volume), 0.0f);
            }
            std::string err;
            const bool ok = Audio && Audio->PlayStinger(sound, sync, volume, &err);
            if (!Audio) err = "no audio";
            return std::make_tuple(ok, ok ? sol::optional<std::string>() : sol::optional<std::string>(err));
        });
        music.set_function("playing", [this]() -> sol::optional<std::string> {   // the current track (also while pending), or nil
            if (!Audio) return sol::nullopt;
            const MusicState s = Audio->GetMusicState();
            if (s.Track.empty()) return sol::nullopt;
            return s.Track;
        });
        // music.state() = { track, playing, pending, time, length, bpm, beats_per_bar, beat, bar, beats (time in beats),
        // intensity, intensity_target, fading, layers = { name = level }, targets = { name = level it goes to } }
        music.set_function("state", [this](sol::this_state ts) {
            sol::state_view L(ts);
            sol::table t = L.create_table();
            const MusicState s = Audio ? Audio->GetMusicState() : MusicState{};
            if (!s.Track.empty()) t["track"] = s.Track;
            t["playing"] = s.Playing; t["pending"] = s.Pending;
            t["time"] = s.Time; t["length"] = s.Length; t["bpm"] = s.Bpm; t["beats_per_bar"] = s.BeatsPerBar;
            t["beat"] = s.Beat; t["bar"] = s.Bar; t["beats"] = s.Time * s.Bpm / 60.0;
            t["intensity"] = s.Intensity; t["intensity_target"] = s.IntensityTarget; t["fading"] = s.Fading;
            sol::table layers = L.create_table(), targets = L.create_table();
            for (const MusicLayerState& l : s.Layers) { layers[l.Name] = l.Level; targets[l.Name] = l.Target; }
            t["layers"] = layers;
            t["targets"] = targets;
            return t;
        });
    }

    ScriptEngine::ScriptEngine(std::string assetDir, std::string engineDir, PhysicsWorld* physics, AudioEngine* audio) : m_Impl(std::make_unique<Impl>()) {
        m_Impl->EngineDir = std::move(engineDir);
        m_Impl->AssetDir = std::move(assetDir);
        m_Impl->Physics = physics;
        m_Impl->Audio = audio;
    }

    ScriptEngine::~ScriptEngine() {
        if (m_Impl && m_Impl->Lua) ScriptDebugger::Get().Detach(m_Impl->Lua->lua_state());
    }

    void ScriptEngine::SetResources(const ResourceRegistry& resources) { m_Impl->Resources = resources; }
    void ScriptEngine::SetPrefabs(PrefabLibrary* prefabs) { m_Impl->Prefabs = prefabs; }
    void ScriptEngine::SetNavigation(NavGrid* nav) { m_Impl->Nav = nav; }
    void ScriptEngine::SetNavMesh(NavMesh* mesh) { m_Impl->NavM = mesh; }
    void ScriptEngine::SetNavMeshSettings(const NavMeshSettings& s) { m_Impl->SceneMeshConfig = s; m_Impl->MeshConfig = s; }
    void ScriptEngine::SetFog(FogOfWar* fog) { m_Impl->Fog = fog; }
    void ScriptEngine::SetStreams(LevelStreamer* streams) { m_Impl->Streams = streams; }
    void ScriptEngine::DestroyLater(entt::entity e) { m_Impl->PendingDestroy.push_back(e); }
    void ScriptEngine::AddScriptRestore(const nlohmann::json& scripts) {
        if (scripts.is_object()) m_Impl->LaterRestore.update(scripts);
    }
    void ScriptEngine::SetViewAspect(float aspect) {
        if (aspect <= 0.0f) return;
        m_Impl->DevAspect = aspect;
        if (!m_Impl->ReplayIn) m_Impl->ViewAspect = aspect;   // (a replay keeps its own)
    }
    void ScriptEngine::SetMapBaker(MapBaker baker) { m_Impl->Baker = std::move(baker); }

    bool ScriptEngine::Impl::MarkerTarget(const std::string& m, glm::vec3& pos, entt::entity& entity) const {
        entity = entt::null;
        float x, y, z;
        char rest;
        if (std::sscanf(m.c_str(), " %f , %f , %f %c", &x, &y, &z, &rest) == 3) { pos = glm::vec3(x, y, z); return true; }
        auto& reg = ActiveScene->Registry();
        for (auto h : reg.view<TagComponent>())
            if (reg.get<TagComponent>(h).Tag == m) { entity = h; pos = glm::vec3(ActiveScene->GetWorldMatrix(h)[3]); return true; }
        return false;
    }
    void ScriptEngine::SetHost(ScriptHost* host) { m_Impl->Host = host; }
    void ScriptEngine::SetVideo(VideoHost* video) { m_Impl->Video = video; }

    void ScriptEngine::SetSettingsFile(const std::string& file) {
        m_Impl->SettingsFile = file;
        nlohmann::json p;
        if (ReadSettingsSection(file, "prefs", p) && p.is_object()) m_Impl->Prefs = p;
    }

    void ScriptEngine::SetRestore(nlohmann::json state, bool loading) {
        m_Impl->PendingRestore = std::move(state);
        m_Impl->HasPendingRestore = true;
        m_Impl->PendingLoading = loading;
    }

    nlohmann::json ScriptEngine::CaptureState(const std::function<bool(uint64_t)>& include, bool scriptsOnly) {
        Impl& m = *m_Impl;
        nlohmann::json out = { { "game", nlohmann::json::object() }, { "shared", nlohmann::json::object() },
                               { "scripts", nlohmann::json::object() } };
        if (!m.Lua || !m.ActiveScene) return out;
        for (const char* name : { "game", "shared" }) {
            if (scriptsOnly) break;
            try { sol::object v = (*m.Lua)[name]; out[name] = m.ToJson(v); }
            catch (const std::exception& ex) { m.ReportError(std::string("[script] saving ") + name + ": " + ex.what()); }
        }
        if (!scriptsOnly) {                               // the quest log travels with `game` (levels, saves, restarts)
            if (!out["game"].is_object()) out["game"] = nlohmann::json::object();
            out["game"]["$quests"] = m.Quests.ToJson();
            if (!m.Explored.empty()) {                    // the explored parts of each map, with the campaign
                nlohmann::json ex = nlohmann::json::object();
                for (const auto& [file, mask] : m.Explored) ex[file] = ExploredToText(mask.Cells);
                out["game"]["$explored"] = ex;
            }
        }
        auto& reg = m.ActiveScene->Registry();
        std::vector<entt::entity> handles;               // on_save may (wrongly) start or stop scripts
        for (auto& [h, inst] : m.Instances) handles.push_back(h);
        for (entt::entity h : handles) {
            auto it = m.Instances.find(h);
            if (it == m.Instances.end() || !reg.valid(h) || reg.all_of<TransientComponent>(h)) continue;
            ScriptInstance& inst = it->second;
            if (!inst.Enabled || !inst.OnSave.valid()) continue;
            const uint64_t uid = m.ActiveScene->GetID(h);
            if (include && !include(uid)) continue;
            auto result = inst.OnSave(inst.Self);
            if (!m.Check(result, inst, "on_save")) continue;
            sol::object value = result;
            if (value.get_type() == sol::type::lua_nil || value.get_type() == sol::type::none) continue;
            try { out["scripts"][std::to_string(uid)] = m.ToJson(value); }
            catch (const std::exception& ex) { m.ReportError("[script] " + inst.Path + " (on_save): " + ex.what()); }
        }
        // Running behaviour trees: "bt:<uid>" beside the scripts' data, so every path that keeps those keeps these
        for (auto& [h, run] : m.Behaviors) {
            if (!reg.valid(h) || reg.all_of<TransientComponent>(h) || !run.Run.Tree() || !run.Blackboard.valid()) continue;
            if (run.Path.rfind("inline:", 0) == 0) continue;            // inline trees don't outlive the Play
            const uint64_t uid = m.ActiveScene->GetID(h);
            if (include && !include(uid)) continue;
            try {
                out["scripts"]["bt:" + std::to_string(uid)] = { { "path", run.Path }, { "bb", m.ToJson(sol::object(run.Blackboard)) },
                                                                { "run", run.Run.Save() } };
            }
            catch (const std::exception& ex) { m.ReportError("[script] behaviour tree " + run.Path + " (saving its blackboard): " + ex.what()); }
        }
        return out;
    }

    bool ScriptEngine::IsRunning() const { return m_Impl->Lua != nullptr; }
    uint32_t ScriptEngine::InstanceCount() const { return (uint32_t)m_Impl->Instances.size(); }
    const std::vector<std::string>& ScriptEngine::RecentErrors() const { return m_Impl->Errors; }
    const std::vector<ScriptUIItem>& ScriptEngine::UIItems() const { return m_Impl->UI; }

    void ScriptEngine::SetPointer(float x, float y, bool inside, bool down, float wheel, bool rightDown) {
        Impl& m = *m_Impl;                                // used by the next Update (through RawInput)
        m.DevPtrX = x; m.DevPtrY = y; m.DevPtrInside = inside; m.DevPtrDown = down; m.DevWheel = wheel; m.DevPtrRight = rightDown;
    }

    void ScriptEngine::SetReplayInput(const RawInput* input) { m_Impl->ReplayIn = input; }
    const RawInput& ScriptEngine::LastInput() const { return m_Impl->LastRaw; }
    void ScriptEngine::SetDeterministic(bool on) { m_Impl->Deterministic = on; }
    void ScriptEngine::SetRandomSeed(uint32_t seed) { m_Impl->HasSeed = true; m_Impl->Seed = seed; }

    void ScriptEngine::SetUIFonts(ImFont* bold, ImFont* regular) { m_Impl->UIC.SetFonts(bold, regular); }
    void ScriptEngine::SetKeyboard(bool allowed) { m_Impl->KeyboardAllowed = allowed; }

    void ScriptEngine::SetInputOverrides(const nlohmann::json& overrides) {
        Impl& m = *m_Impl;
        m.InputOverrides = overrides.is_object() ? overrides : nlohmann::json::object();
        if (m.Lua) m.ApplyInputOverrides();          // running: at once (else at Start, when input.json is read)
    }
    const nlohmann::json& ScriptEngine::InputOverrides() const { return m_Impl->InputOverrides; }
    const InputMap& ScriptEngine::InputActions() const { return m_Impl->Actions; }
    const InputMap& ScriptEngine::DefaultInputActions() const { return m_Impl->BaseActions; }
    const QuestLog& ScriptEngine::Quests() const { return m_Impl->Quests; }
    bool ScriptEngine::QuestCommand(const std::string& command, const std::string& id) {
        Impl& m = *m_Impl;
        if (!m.Lua) return false;
        const QuestDef* d = m.QuestDefOf(id);
        if (!d) return false;
        std::vector<QuestChange> ch;
        bool ok = false;
        if (command == "start") ok = m.Quests.Start(*d, ch);
        else if (command == "complete") ok = m.Quests.Complete(*d, ch);
        else if (command == "fail") ok = m.Quests.Fail(*d, ch);
        else if (command == "reset") ok = m.Quests.Reset(id);
        m.QuestApply(ch);
        return ok;
    }
    bool ScriptEngine::WantsKeyboard() const { return m_Impl->Lua && m_Impl->UIC.WantsKeyboard(); }
    bool ScriptEngine::ImeCaret(float& x, float& y, float& h) const { return m_Impl->Lua && m_Impl->UIC.ImeCaret(x, y, h); }
    bool ScriptEngine::WantsBack() const { return m_Impl->Lua && m_Impl->UIC.WantsBack(); }

    bool ScriptEngine::ConsumeQuitRequest() {
        const bool q = m_Impl->QuitRequested;
        m_Impl->QuitRequested = false;
        return q;
    }

    bool ScriptEngine::ConsumeRestartRequest() {
        const bool r = m_Impl->RestartRequested;
        m_Impl->RestartRequested = false;
        return r;
    }

    void ScriptEngine::SetMouseLookAllowed(bool allowed) {
        m_Impl->MouseLockAllowed = allowed;
        m_Impl->ApplyMouseLock();
    }

    bool ScriptEngine::MouseLocked() const { return m_Impl->MouseLockApplied; }

    float ScriptEngine::AdvanceTimeScale(float realDt) {
        Impl& m = *m_Impl;
        m.RealDt = realDt;
        m.RealTime += realDt;
        float scale = m.TimeScale;
        if (m.HitStopLeft > 0.0f) {
            scale *= m.HitStopScale;
            m.HitStopLeft -= realDt;               // counted in real time, so a freeze always ends
            if (m.HitStopLeft <= 0.0f) { m.HitStopLeft = 0.0f; m.HitStopScale = 1.0f; }
        }
        return scale;
    }

    std::shared_ptr<const Sequence> ScriptEngine::Impl::LoadSequence(const std::string& path) {
        if (auto it = SequenceOverrides.find(path); it != SequenceOverrides.end()) return it->second;
        auto s = std::make_shared<Sequence>();
        std::string err;
        if (!LoadSequenceFile(Mounts::File(AssetDir, path), *s, &err)) throw std::runtime_error("sequence " + path + ": " + err);
        return s;
    }

    std::shared_ptr<const Sequence> ScriptEngine::Impl::SubSequence(const std::string& path) {
        if (auto it = SequenceOverrides.find(path); it != SequenceOverrides.end()) return it->second;
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(Mounts::File(AssetDir, path), ec);
        if (ec) {
            if (SubWarned.insert(path).second) ENGINE_WARN("Sequence: no sub-sequence file {}", path);
            return nullptr;
        }
        auto& c = SubSequences[path];
        if (!c.Seq || c.Time != time) {
            auto s = std::make_shared<Sequence>();
            std::string err;
            if (!LoadSequenceFile(Mounts::File(AssetDir, path), *s, &err)) {
                if (SubWarned.insert(path).second) ENGINE_WARN("Sequence: sub-sequence {}: {}", path, err);
                c.Seq = nullptr;
                return nullptr;
            }
            c.Seq = std::move(s);
            c.Time = time;
        }
        return c.Seq;
    }

    int ScriptEngine::Impl::PlaySequence(std::shared_ptr<const Sequence> seq, const std::string& name, const SequencePlayer::Options& o) {
        Sequences.SetLoad([this](const std::string& path) { return SubSequence(path); });
        const int id = Sequences.Play(std::move(seq), name, *ActiveScene, o);
        if (id && Events.size() < 1024)
            Events.push_back({ "sequence_started", sol::make_object(*Lua, Lua->create_table_with("sequence", name, "id", id)) });
        return id;
    }

    void ScriptEngine::Impl::UpdateSequences(Scene& scene, float dt) {
        SequenceHooks hooks;
        hooks.Load = [this](const std::string& path) { return SubSequence(path); };
        hooks.Sound = [this, &scene](const SeqKey& k, entt::entity at) {
            if (!Audio) return;
            AudioBus bus = AudioBus::SFX;
            if (!AudioBusFromName(k.Bus, bus)) bus = AudioBus::SFX;
            if (at != entt::null && scene.Registry().valid(at)) Audio->PlayAt(k.Text, glm::vec3(scene.GetWorldMatrix(at)[3]), k.Value, 1.0f, bus);
            else Audio->Play(k.Text, k.Value, 1.0f, bus);
        };
        hooks.Event = [this](const std::string& seq, const SeqKey& k) {
            if (Events.size() >= 1024) return;
            nlohmann::json data = k.Data.is_object() ? k.Data : nlohmann::json::object();
            data["sequence"] = seq;
            data["time"] = k.Time;
            Events.push_back({ k.Text, FromJson(data) });
        };
        std::vector<SequencePlayer::Ended> ended;
        Sequences.Update(scene, dt, hooks, ended);
        for (const auto& e : ended)
            if (Events.size() < 1024)
                Events.push_back({ "sequence_ended", sol::make_object(*Lua, Lua->create_table_with("sequence", e.Name, "id", e.Id)) });
    }

    int ScriptEngine::Impl::StartRecording(const std::vector<entt::entity>& entities, float rate) {
        if (!ActiveScene) return 0;
        std::vector<SequenceRecorder::Target> targets;
        for (entt::entity e : entities) {
            if (!ActiveScene->Registry().valid(e)) continue;
            const auto* tag = ActiveScene->Registry().try_get<TagComponent>(e);
            targets.push_back({ tag ? tag->Tag : std::string(), e });
        }
        if (targets.empty()) return 0;
        const int id = NextRecorder++;
        Recorders[id].Start(*ActiveScene, std::move(targets), rate);
        return id;
    }
    int ScriptEngine::StartRecording(const std::vector<entt::entity>& entities, float rate) {
        return m_Impl->Lua ? m_Impl->StartRecording(entities, rate) : 0;
    }
    float ScriptEngine::RecordingTime(int id) const {
        auto it = m_Impl->Recorders.find(id);
        return it != m_Impl->Recorders.end() && it->second.Active() ? it->second.Time() : -1.0f;
    }
    std::vector<SeqTrack> ScriptEngine::StopRecording(int id, float& length, float positionTolerance, float angleTolerance) {
        auto it = m_Impl->Recorders.find(id);
        length = 0.0f;
        if (it == m_Impl->Recorders.end()) return {};
        length = it->second.Time();
        std::vector<SeqTrack> tracks = it->second.Finish(positionTolerance, angleTolerance);
        m_Impl->Recorders.erase(it);
        return tracks;
    }

    int ScriptEngine::PlaySequence(const std::string& path, float start) {
        Impl& m = *m_Impl;
        if (!m.Lua || !m.ActiveScene) return 0;
        try {
            SequencePlayer::Options o;
            o.Start = start;
            return m.PlaySequence(m.LoadSequence(path), path, o);
        }
        catch (const std::exception& ex) { m.ReportError(std::string("[script] ") + ex.what()); return 0; }
    }
    void ScriptEngine::StopSequence(const std::string& path) {
        if (m_Impl->Lua && m_Impl->ActiveScene) m_Impl->Sequences.StopNamed(path, *m_Impl->ActiveScene);
    }
    float ScriptEngine::SequenceTime(const std::string& path) const { return m_Impl->Sequences.TimeNamed(path); }
    void ScriptEngine::SetSequenceOverride(const std::string& path, std::shared_ptr<const Sequence> seq) {
        if (seq) m_Impl->SequenceOverrides[path] = std::move(seq);
        else m_Impl->SequenceOverrides.erase(path);
    }

    void ScriptEngine::EmitEvent(const std::string& name, const nlohmann::json& data) {
        Impl& m = *m_Impl;
        if (!m.Lua || m.Events.size() >= 1024) return;
        m.Events.push_back({ name, m.FromJson(data) });
    }

    bool ScriptEngine::Impl::MigrateView(const nlohmann::json& save, int from, nlohmann::json& view, std::string& error) {
        using json = nlohmann::json;
        if (!Lua) { error = "the scripts aren't running"; return false; }
        view = { { "version", from }, { "game", save.value("game", json::object()) }, { "levels", json::object() } };
        if (save.contains("meta")) view["meta"] = save["meta"];
        if (auto v = save.find("visited"); v != save.end() && v->is_object())
            for (auto& [k, lvl] : v->items())
                view["levels"][k] = { { "shared", lvl.value("shared", json::object()) }, { "scripts", lvl.value("scripts", json::object()) } };
        const std::string level = save.value("level", std::string());
        if (!level.empty() && save.contains("current")) {
            const json& cur = save["current"];
            view["levels"][level] = { { "shared", cur.value("shared", json::object()) }, { "scripts", cur.value("scripts", json::object()) } };
        }
        if (from >= SaveVersion) return true;
        struct Raw { bool& f; Raw(bool& b) : f(b) { f = true; } ~Raw() { f = false; } } raw(RawEntities);
        sol::object t = FromJson(view);
        for (int v = from; v < SaveVersion; v++) {
            auto it = Migrations.find(v);
            if (it == Migrations.end()) continue;       // no step: nothing changed between those versions
            sol::protected_function_result r = it->second(t, v);
            if (!r.valid()) {
                sol::error err = r;
                error = "saves.migration(" + std::to_string(v) + "): " + err.what();
                return false;
            }
            if (r.return_count() > 0 && r.get<sol::object>(0).is<sol::table>()) t = r.get<sol::object>(0);
            if (!t.is<sol::table>()) { error = "saves.migration(" + std::to_string(v) + ") left no save table"; return false; }
            t.as<sol::table>()["version"] = v + 1;
        }
        view = ToJson(t);
        if (!view.is_object()) { error = "a migration made the save something other than a table"; return false; }
        view["version"] = SaveVersion;
        return true;
    }

    int ScriptEngine::GameSaveVersion() const { return m_Impl->SaveVersion; }

    bool ScriptEngine::MigrateSave(nlohmann::json& save, int from, std::string& error) {
        using json = nlohmann::json;
        Impl& m = *m_Impl;
        json view;
        if (!m.MigrateView(save, from, view, error)) return false;
        auto table = [](const json& j) { return j.is_object() || j.is_array() ? j : json::object(); };
        save["game"] = table(view.value("game", json::object()));
        if (view.contains("meta")) save["meta"] = view["meta"]; else save.erase("meta");
        const std::string level = save.value("level", std::string());
        if (auto lv = view.find("levels"); lv != view.end() && lv->is_object())
            for (auto& [k, v] : lv->items()) {
                json* target = nullptr;
                if (k == level && save.contains("current")) target = &save["current"];
                else if (save.contains("visited") && save["visited"].contains(k)) target = &save["visited"][k];
                if (!target || !v.is_object()) continue;   // (a migration can't add a level the player never saw)
                if (v.contains("shared")) (*target)["shared"] = table(v["shared"]);
                if (v.contains("scripts")) (*target)["scripts"] = table(v["scripts"]);
            }
        save["gameVersion"] = m.SaveVersion;
        return true;
    }

    void ScriptEngine::Start(Scene& scene) {
        Impl& m = *m_Impl;
        if (m.Lua) Stop(scene);

        m.ActiveScene = &scene;
        m.Time = 0.0f;
        m.RealTime = m.RealDt = 0.0f;
        m.TimeScale = 1.0f;
        m.HitStopLeft = 0.0f;
        m.HitStopScale = 1.0f;
        m.MouseLockWanted = false;
        m.ApplyMouseLock();
        m.SimMouse = false;
        m.MouseDX = m.MouseDY = 0.0f;
        m.NavTried = false;
        m.NavConfig = NavSettings{};
        m.MeshTried = false;
        m.MeshConfig = m.SceneMeshConfig;
        m.NavUnits.clear();
        m.Doors.clear();
        m.NavClock = 0.0f;
        m.UIC.Reset();
        m.UIC.SetDirection("auto");
        m.SimPreeditOn = false;
        m.DragPayload = sol::object();
        m.SimPointer = false;
        m.UIWarned = false;
        m.Errors.clear();
        Localization::Get().Ensure(m.AssetDir);   // string tables (re-read when changed; the language stays)
        m.Subs.SetAssetDir(m.AssetDir);            // Data/subtitles.json
        m.Subs.Clear();
        if (m.Audio) m.Audio->TakeStarted();       // (sounds of before Play)
        m.Lua = std::make_unique<sol::state>();
        m.BindApi();
        // the script debugger (breakpoints, stepping; Scripting/ScriptDebugger) and its error handler, which every
        // protected call made from now on uses (it breaks on errors when asked, and passes the message on)
        ScriptDebugger::Get().Attach(m.Lua->lua_state(), m.AssetDir, m.EngineDir);
        sol::protected_function::set_default_handler((*m.Lua)["__mdb_error_handler"]);
        m.SimPad = false;
        m.SimKeys.fill(false);
        m.LoadInputMap();
        if (m.HasSeed) {            // the same rolls every time (replays): math.random and the engine's own (loot, chances)
            (*m.Lua)["math"]["randomseed"]((lua_Integer)m.Seed);
            m.Rng.seed(m.Seed);
            m.HasSeed = false;
        }
        {   // twice: keys, buttons and actions already held when Play starts don't count as pressed. Records and replays
            // start from nothing held, so both see the same first presses
            RawInput held;
            if (!m.Deterministic) {
                for (int k = kKeyFirst; k < kKeyCount; k++) if (Input::IsKeyDown(k) || m.SimKeys[k]) held.Keys.push_back((uint16_t)k);
                for (int b = 0; b < kMouseCount; b++) if (Input::IsMouseButtonDown(b)) held.Mouse |= 1u << b;
                held.Pad = Input::Gamepad();
            }
            m.SampleInput(held);
            m.SampleInput(held);
        }

        // A restored level or a level change: `game` and `shared` come back before any on_create
        m.Quests.Clear();
        m.ClearExplored();
        if (m.HasPendingRestore) {
            nlohmann::json& r = m.PendingRestore;
            if (auto g = r.find("game"); g != r.end() && g->is_object())
                if (auto q = g->find("$quests"); q != g->end()) { m.Quests.FromJson(*q); g->erase(q); }
            if (auto g = r.find("game"); g != r.end() && g->is_object())
                if (auto ex = g->find("$explored"); ex != g->end()) {
                    if (ex->is_object())
                        for (auto it = ex->begin(); it != ex->end(); ++it) {
                            if (!it.value().is_string()) continue;
                            auto& mask = m.Explored[it.key()];
                            mask.Cells = ExploredFromText(it.value().get<std::string>());
                            m.PublishExplored(it.key(), mask);
                        }
                    g->erase(ex);
                }
            for (const char* name : { "game", "shared" }) {
                auto it = r.find(name);
                if (it == r.end() || !(it->is_object() || it->is_array())) continue;
                try { (*m.Lua)[name] = m.FromJson(*it); }
                catch (const std::exception& ex) { m.ReportError(std::string("[script] restoring ") + name + ": " + ex.what()); }
            }
            if (auto it = r.find("scripts"); it != r.end() && it->is_object()) {
                m.RestoreScripts = *it;
                for (auto& [k, v] : it->items()) if (k.rfind("bt:", 0) == 0) m.RestoreBehaviors[k] = v;
            }
            m.Loading = m.PendingLoading;
            m.HasPendingRestore = false;
            m.PendingRestore = nullptr;
        }

        m.LoadLibraries();          // Scripts/Lib/*.lua: shared code (e.g. the dialogue runner) in the globals
        m.PrepareNpcs(scene);       // NPCs come to life before any on_create reads their stats

        // Start everything now so on_create runs before the first frame
        m.StartNewInstances(scene.Registry());
        m.FlushDestroys(scene);
        m.Loading = false;
        m.RestoreScripts = nlohmann::json::object();
        ENGINE_INFO("Scripts started: {} running", m.Instances.size());
    }

    void ScriptEngine::Update(Scene& scene, float dt) {
        Impl& m = *m_Impl;
        if (!m.Lua) return;
        m.ActiveScene = &scene;
        m.Time += dt;
        m.FrameDt = dt;
        m.UpdateCount++;
        for (auto& p : m.TestPeers) {       // net.test_peer: the second peer takes its frame too
            p->S->Update(dt);
            for (NetEvent& e : p->S->TakeEvents()) if (p->Events.size() < 4096) p->Events.push_back(std::move(e));
        }
        for (auto& c : m.TestLobbies) {     // lobby.test_client
            c->C->Update();
            for (NetEvent& e : c->C->TakeEvents()) if (c->Events.size() < 4096) c->Events.push_back(std::move(e));
        }
        // This frame's input: the devices and test hooks, or a replay's frame (the real cursor isn't tracked meanwhile,
        // so mouse look doesn't jump when the replay ends)
        if (m.ReplayIn) { m.LastRaw = *m.ReplayIn; m.SimText.clear(); m.MousePrevValid = false; }
        else m.LastRaw = m.GatherRaw();
        const RawInput& raw = m.LastRaw;
        m.MouseDX = raw.MouseDX; m.MouseDY = raw.MouseDY;
        m.ViewAspect = raw.Aspect;
        m.PtrClicked = raw.PtrDown && !m.PtrDown && raw.PtrInside;   // pressed this frame, over the view
        m.PtrX = raw.PtrX; m.PtrY = raw.PtrY; m.PtrInside = raw.PtrInside; m.PtrDown = raw.PtrDown;
        m.PtrWheel = raw.Wheel; m.PtrRightDown = raw.PtrRight;
        // Subtitles: sounds started since last frame queue their cues (Data/subtitles.json); lines age
        if (m.Audio) for (const AudioStarted& s : m.Audio->TakeStarted()) {
            m.Subs.OnSound(s, m.Audio->ListenerPosition());
            if (s.Spatial && s.Bus == AudioBus::SFX)          // AI hearing: 3D sound effects, heard within half their reach
                m.Percept.Noise({ s.Position, s.Reach * 0.5f, s.Entity, "sound", s.Clip });
        }
        m.Subs.Update(dt, m.Audio ? m.Audio->ListenerPosition() : glm::vec3(0.0f), m.Audio ? m.Audio->ListenerForward() : glm::vec3(0, 0, -1));
        m.UIC.SetReduceMotion(m.Access.ReduceMotion);
        m.UI.clear();               // a paused game keeps showing the last frame's UI (and decals)
        scene.Decals.clear();       // decal.draw is per frame too
        if (m.Fog) m.Fog->BeginFrame();   // fog.reveal is per frame too
        {
            const UIPointerState p{ raw.PtrX, raw.PtrY, raw.PtrInside, raw.PtrDown, raw.PtrRight, raw.Wheel };
            m.SampleInput(raw);    // before the UI frame: its navigation comes from the ui_* actions
            m.UIC.SetTextEvents(raw.Text);
            if (m.SimPreeditOn) m.UIC.SetPreedit(m.SimPreedit, m.SimPreeditCursor);
            else if (m.KeyboardAllowed && !m.ReplayIn) m.UIC.SetPreedit(Input::Preedit(), Input::PreeditCursor());
            else m.UIC.SetPreedit("", 0);
            m.UIC.SetNav(m.NavInput());
            m.UIC.BeginFrame(m.UI, m.ViewAspect, p, dt);
            if (m.UIC.DragEndedLastFrame()) m.DragPayload = sol::object();
        }
        auto& reg = scene.Registry();

        // Drop instances whose entity was deleted from C++ (editor Delete, G) or lost its script
        for (auto it = m.Instances.begin(); it != m.Instances.end();) {
            if (!reg.valid(it->first) || !reg.all_of<ScriptComponent>(it->first)) it = m.Instances.erase(it);
            else ++it;
        }

        // Start scripted entities that appeared while playing (spawned, cloned, add_script)
        m.StartNewInstances(reg);

        // NPCs: new ones come to life, running effects advance (deaths drop their loot)
        m.RefreshDatabase();
        m.PrepareNpcs(scene);
        m.TickNpcs(scene, dt);

        // Snapshot the handles: on_update may add or remove instances (add_script, clone + start)
        std::vector<entt::entity> handles;
        handles.reserve(m.Instances.size());
        for (auto& [h, inst] : m.Instances) handles.push_back(h);
        for (auto h : handles) {
            auto it = m.Instances.find(h);
            if (it == m.Instances.end() || !it->second.Enabled || !it->second.OnUpdate.valid()) continue;
            m.Check(it->second.OnUpdate(it->second.Self, dt), it->second, "on_update");
        }

        m.UpdatePerception(scene, dt);  // what the AI sees and hears, before its trees decide
        m.UpdateBehaviors(scene, dt);   // after on_update (scripts set the blackboard), before sequences
        m.UpdateDoors(dt);              // door links: open when asked (after the walkers asked), close when unused
        m.UpdateSequences(scene, dt);   // after on_update: a cutscene wins over scripts moving the same things
        m.UpdateLipSync(scene, dt);     // after sequences (which may start sounds)
        m.UpdateFracture(scene, dt);    // broken pieces fade away
        m.UpdateMotionMatching(scene, dt);   // after on_update / behaviours: they set where characters go
        m.UpdateQuests(dt);         // play time, check objectives (their events go out with the rest)
        if (m.Audio)                // music_started / music_bar / music_ended (seen by the audio engine's last update)
            for (const MusicEvent& me : m.Audio->TakeMusicEvents()) {
                nlohmann::json d = { { "track", me.Track } };
                if (me.Name != "music_started") d["bar"] = me.Bar;
                EmitEvent(me.Name, d);
            }
        for (Online::Event& e : Online::TakeEvents()) EmitEvent(e.Name, e.Data);   // achievements, the overlay
        m.DispatchEvents();         // events.emit from on_update (on_event may destroy things too)
        if (m.Fog) m.Fog->EndFrame(scene.Fog, dt);   // what was revealed this frame: explored, faded, drawn
        m.FlushDestroys(scene);
        if (const int open = m.UIC.EndFrame(); open > 0 && !m.UIWarned) {   // a begin_* without its end_*
            m.UIWarned = true;
            m.ReportError("[script] ui: " + std::to_string(open) + " ui.begin_* call(s) without ui.end_* (closed automatically)");
        }
    }

    void ScriptEngine::DispatchCollisions(Scene& scene) {
        Impl& m = *m_Impl;
        if (!m.Lua || !m.Physics) return;
        m.ActiveScene = &scene;

        // Recordings sample here: after the physics step, so they see where bodies ended this frame
        for (auto& [id, rec] : m.Recorders) rec.Sample(scene, m.FrameDt);

        // Copy: a callback can't change this frame's events, but be safe against re-entry anyway
        const std::vector<CollisionEvent> events = m.Physics->Events();

        auto deliver = [&](entt::entity self, entt::entity other, const CollisionEvent& ev, bool selfIsA) {
            auto it = m.Instances.find(self);
            if (it == m.Instances.end() || !it->second.Enabled) return;
            if (!scene.Registry().valid(self)) return;
            ScriptInstance& inst = it->second;
            sol::object o = m.MakeEntity(other);

            if (ev.Trigger) {
                auto& fn = ev.Begin ? inst.OnTriggerEnter : inst.OnTriggerExit;
                if (fn.valid()) m.Check(fn(inst.Self, o), inst, ev.Begin ? "on_trigger_enter" : "on_trigger_exit");
            }
            else if (ev.Begin) {
                if (!inst.OnCollisionBegin.valid()) return;
                // Event normal points A -> B; scripts get it pointing from other to self
                const glm::vec3 n = selfIsA ? -ev.Normal : ev.Normal;
                sol::table hit = m.Lua->create_table_with("point", ev.Point, "normal", n);
                m.Check(inst.OnCollisionBegin(inst.Self, o, hit), inst, "on_collision_begin");
            }
            else if (inst.OnCollisionEnd.valid()) {
                m.Check(inst.OnCollisionEnd(inst.Self, o), inst, "on_collision_end");
            }
        };

        for (const auto& ev : events) {
            deliver(ev.A, ev.B, ev, true);
            deliver(ev.B, ev.A, ev, false);
        }
        // Joints that broke: on_joint_break(self, other, force) to both ends (other is nil for the world)
        const std::vector<JointBreak> breaks = m.Physics->JointBreaks();
        for (const JointBreak& b : breaks) {
            auto call = [&](entt::entity self, entt::entity other) {
                auto it = m.Instances.find(self);
                if (it == m.Instances.end() || !it->second.Enabled || !scene.Registry().valid(self)) return;
                ScriptInstance& inst = it->second;
                sol::protected_function fn = inst.Env["on_joint_break"];
                if (!fn.valid()) return;
                sol::object o = other != entt::null ? m.MakeEntity(other) : sol::make_object(*m.Lua, sol::lua_nil);
                m.Check(fn(inst.Self, o, b.Force), inst, "on_joint_break");
            };
            call(b.Entity, b.Other);
            if (b.Other != entt::null) call(b.Other, b.Entity);
        }
        // Water: on_water_enter(self, water, speed) / on_water_exit(self, water) on the body, "water_entered" /
        // "water_left" { entity, water, speed, point } to everyone, and a splash for a fast fall in
        const std::vector<WaterEvent> water = m.Physics->WaterEvents();
        for (const WaterEvent& w : water) {
            auto& reg = scene.Registry();
            if (auto it = m.Instances.find(w.Entity); it != m.Instances.end() && it->second.Enabled && reg.valid(w.Entity)) {
                ScriptInstance& inst = it->second;
                sol::protected_function fn = inst.Env[w.Entered ? "on_water_enter" : "on_water_exit"];
                sol::object o = reg.valid(w.Water) ? m.MakeEntity(w.Water) : sol::make_object(*m.Lua, sol::lua_nil);
                if (fn.valid()) m.Check(w.Entered ? fn(inst.Self, o, w.Speed) : fn(inst.Self, o), inst, w.Entered ? "on_water_enter" : "on_water_exit");
            }
            if (m.Events.size() < 1024) {
                sol::table d = m.Lua->create_table();
                if (reg.valid(w.Entity)) d["entity"] = m.MakeEntity(w.Entity);
                if (reg.valid(w.Water)) d["water"] = m.MakeEntity(w.Water);
                d["speed"] = w.Speed;
                d["point"] = w.Point;
                m.Events.push_back({ w.Entered ? "water_entered" : "water_left", d });
            }
            const auto* wc = reg.valid(w.Water) ? reg.try_get<WaterComponent>(w.Water) : nullptr;
            if (!w.Entered || !wc || !wc->Splashes || w.Speed < wc->SplashSpeed) continue;
            // a splash: droplets thrown up (more for faster, heavier things), a ripple ring, the sound
            Entity s = scene.CreateEntity("Splash burst");
            s.Get<TransformComponent>().Position = w.Point;
            auto& pe = s.Add<ParticleEmitterComponent>();
            ApplyParticlePreset(pe, "Splash");
            pe.Emitting = false;
            pe.Burst = (int)std::clamp(w.Speed * std::cbrt(std::max(w.Mass, 0.1f)) * 8.0f, 12.0f, 120.0f);
            pe.Speed = { 1.0f + 0.25f * w.Speed, 1.6f + 0.45f * w.Speed };
            pe.DestroyWhenDone = true;
            s.Add<TransientComponent>();
            scene.AddRipple(w.Point, std::clamp(w.Speed / 3.0f, 0.5f, 3.0f));
            if (!wc->SplashSound.empty() && m.Audio)
                m.Audio->PlayAt(wc->SplashSound, w.Point, std::clamp(w.Speed / 8.0f, 0.2f, 1.0f), 1.0f, AudioBus::SFX);
        }
        m.HandleImpacts(scene);         // breakables hit hard enough
        m.FlushDestroys(scene);
    }

    void ScriptEngine::DispatchAnimationEvents(Scene& scene) {
        Impl& m = *m_Impl;
        if (!m.Lua) return;
        m.ActiveScene = &scene;

        // Copy first: a callback may change animators (play another clip, add events)
        std::vector<std::tuple<entt::entity, std::string, std::string>> fired;
        for (auto [e, an] : scene.Registry().view<AnimatorComponent>().each())
            for (const auto& [name, clip] : an.Fired) fired.emplace_back(e, name, clip);

        for (const auto& [e, name, clip] : fired) {
            if (!scene.Registry().valid(e)) continue;
            if (name.rfind("sound:", 0) == 0) {           // a sound at the entity, no script needed
                if (m.Audio) m.Audio->PlayAt(name.substr(6), glm::vec3(scene.GetWorldMatrix(e)[3]), 1.0f, 1.0f);
                continue;
            }
            auto it = m.Instances.find(e);
            if (it == m.Instances.end() || !it->second.Enabled || !it->second.OnAnimEvent.valid()) continue;
            ScriptInstance& inst = it->second;
            m.Check(inst.OnAnimEvent(inst.Self, name, clip), inst, "on_anim_event");
        }
        m.FlushDestroys(scene);
    }

    void ScriptEngine::Stop(Scene& scene) {
        Impl& m = *m_Impl;
        if (!m.Lua) return;
        if (m.HangBefore >= 0.0f) { CrashHandler::SetHangSeconds(m.HangBefore); m.HangBefore = -1.0f; }
        m.Subs.Clear();
        ScriptDebugger::Get().Detach(m.Lua->lua_state());
        m.ActiveScene = &scene;
        // (test peers stay through a level change, so a test can go on with them in the next level)
        if (!(m.Host && m.Host->ChangingLevel())) {
            for (auto& p : m.TestPeers) p->S->Leave("stopped");
            m.TestPeers.clear();
            m.TestLobbies.clear();
        }
        m.LaterRestore = nlohmann::json::object();
        m.MouseLockWanted = false;       // Stop always gives the cursor back
        Rumble::Stop();                  // and stills the pad
        m.Percept.Clear();               // noises not heard yet
        if (!(m.Host && m.Host->ChangingLevel())) scene.ResolutionOverride = {};   // scripts' render scale (kept through level changes)
        if (!(m.Host && m.Host->ChangingLevel())) scene.OITOverride = -1;          // scripts' order-independent transparency
        m.ApplyMouseLock();
        m.DragPayload = sol::object();   // before the Lua state goes
        scene.Decals.clear();

        std::vector<entt::entity> handles;
        for (auto& [h, inst] : m.Instances) handles.push_back(h);
        for (auto h : handles)
            m.DestroyInstance(h, scene.Registry().valid(h));

        m.Instances.clear();
        m.Failed.clear();
        m.VisualScripts.clear();
        m.PendingDestroy.clear();   // the scene is about to be restored anyway
        m.PendingRestart.clear();
        m.UI.clear();
        m.QuitRequested = false;
        m.RestartRequested = false;
        m.Events.clear();           // they hold Lua values
        for (auto& [h, run] : m.Behaviors) if (scene.Registry().valid(h)) m.StopBehavior(h, run);
        m.Behaviors.clear();        // so do these
        m.BehaviorCode.clear();
        m.BehaviorFailed.clear();
        m.BehaviorResolved.clear();
        m.RestoreBehaviors = nlohmann::json::object();
        for (auto it = m.BehaviorOverrides.begin(); it != m.BehaviorOverrides.end();)   // inline trees last one Play
            it = it->first.rfind("inline:", 0) == 0 ? m.BehaviorOverrides.erase(it) : std::next(it);
        m.Sequences.Clear();        // the scene is about to be restored
        m.LipCues.clear();
        m.Recorders.clear();
        m.FracturePieces.clear();   // (transient: gone with the restore)
        m.MotionDbs.clear();        // models may change before the next Play
        m.InlineQuests.clear();     // quest.define lasts one Play
        m.QuestCode.clear();
        m.QuestCodeFailed.clear();
        m.Quests.Clear();        // (the editor takes its recording before Stop)
        m.UICode.clear();           // so do these
        for (auto& [path, original] : m.MaterialOriginals)   // material.set lasts one Play
            if (m.Resources.SetMaterialFile) m.Resources.SetMaterialFile(path, original);
        m.MaterialOriginals.clear();
        m.Migrations.clear();       // their functions belong to this state
        m.UIProxy = sol::protected_function();
        m.Lua.reset();
        m.ActiveScene = nullptr;
    }

    // ---------------------------------------------------------------- behaviour trees (AI/BehaviorTree)

    std::shared_ptr<const BehaviorTree> ScriptEngine::Impl::LoadBehaviorTree(const std::string& path, std::string* error) {
        if (std::find(BehaviorResolving.begin(), BehaviorResolving.end(), path) != BehaviorResolving.end()) {
            if (error) *error = path + " uses itself";
            return nullptr;
        }
        if ((int)BehaviorResolving.size() >= kMaxSubtreeDepth) {
            if (error) *error = "sub-trees nested deeper than " + std::to_string(kMaxSubtreeDepth);
            return nullptr;
        }
        auto raw = LoadRawBehaviorTree(path, error);
        if (!raw) { BehaviorResolved.erase(path); return nullptr; }
        auto& c = BehaviorResolved[path];
        if (c.Tree && c.Raw == raw) {
            bool same = true;
            BehaviorResolving.push_back(path);
            for (const auto& [dep, tree] : c.Deps) {
                std::string ignored;
                if (LoadBehaviorTree(dep, &ignored) != tree) { same = false; break; }
            }
            BehaviorResolving.pop_back();
            if (same) return BehaviorResolved[path].Tree;
        }
        std::vector<std::pair<std::string, std::shared_ptr<const BehaviorTree>>> deps;
        std::vector<std::string> problems;
        BehaviorResolving.push_back(path);
        auto tree = ResolveBehaviorTree(raw, [&](const std::string& file, std::string& err) {
            auto t = LoadBehaviorTree(file, &err);
            deps.emplace_back(file, t);
            return t;
        }, problems);
        BehaviorResolving.pop_back();
        for (const auto& p : problems)
            if (BehaviorFailed.insert(path + "#" + p).second) ReportError("[script] behaviour tree " + path + ": " + p);
        auto& stored = BehaviorResolved[path];         // the recursion may have rehashed the map
        stored.Raw = raw;
        stored.Tree = tree;
        stored.Deps = std::move(deps);
        return tree;
    }

    std::shared_ptr<const BehaviorTree> ScriptEngine::Impl::LoadRawBehaviorTree(const std::string& path, std::string* error) {
        if (auto it = BehaviorOverrides.find(path); it != BehaviorOverrides.end()) return it->second;
        auto& c = BehaviorFiles[path];
        if (c.Tree && c.Checked >= 0.0f && RealTime - c.Checked < 0.5f) return c.Tree;   // a file is looked at twice a second at most
        c.Checked = RealTime;
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path file = fs::u8path(Mounts::File(AssetDir, path));
        const auto stamp = fs::last_write_time(file, ec);
        if (ec) { if (error) *error = "no file Assets/" + path; c.Tree = nullptr; return nullptr; }
        if (c.Tree && c.Stamp == stamp) return c.Tree;
        std::ifstream in(file, std::ios::binary);
        const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
        auto t = std::make_shared<BehaviorTree>();
        std::string err = j.is_discarded() ? "not valid JSON" : "";
        if (err.empty() && !BehaviorTreeFromJson(j, *t, err)) {}
        if (!err.empty()) { if (error) *error = path + ": " + err; c.Tree = nullptr; return nullptr; }
        c.Tree = t;
        c.Stamp = stamp;
        return c.Tree;
    }

    void ScriptEngine::SetBehaviorTreeOverride(const std::string& path, std::shared_ptr<const BehaviorTree> tree) {
        if (tree) m_Impl->BehaviorOverrides[path] = std::move(tree);
        else m_Impl->BehaviorOverrides.erase(path);
        m_Impl->BehaviorFiles.erase(path);
    }

    bool ScriptEngine::BehaviorState(entt::entity e, BehaviorLive& out) const {
        const auto it = m_Impl->Behaviors.find(e);
        if (it == m_Impl->Behaviors.end() || !it->second.Run.Tree()) return false;
        const auto& run = it->second;
        out.Path = run.Path;
        out.Tree = run.Run.Tree();
        out.States = run.Run.States();
        out.Ticks = run.Run.Ticks();
        out.Blackboard = nlohmann::json::object();
        if (run.Blackboard.valid())
            for (auto& [k, v] : run.Blackboard) {
                if (!k.is<std::string>()) continue;
                if (v.is<glm::vec3>()) { const glm::vec3 p = v.as<glm::vec3>(); out.Blackboard[k.as<std::string>()] = { p.x, p.y, p.z }; }
                else if (v.is<ScriptEntity>()) {
                    const ScriptEntity se = v.as<ScriptEntity>();
                    out.Blackboard[k.as<std::string>()] = se.Valid() ? "@" + se.Owner->Registry().get<TagComponent>(se.Handle).Tag : "(gone)";
                }
                else if (v.is<bool>()) out.Blackboard[k.as<std::string>()] = v.as<bool>();
                else if (v.get_type() == sol::type::number) out.Blackboard[k.as<std::string>()] = v.as<double>();
                else if (v.is<std::string>()) out.Blackboard[k.as<std::string>()] = v.as<std::string>();
                else out.Blackboard[k.as<std::string>()] = std::string("(") + sol::type_name(v.lua_state(), v.get_type()) + ")";
            }
        return true;
    }

    // Lua code of a tree sees self, bb, dt, and the entity script's globals (else the shared globals)
    sol::table ScriptEngine::Impl::BehaviorEnv(entt::entity h, BehaviorRun& run) {
        auto inst = Instances.find(h);
        const void* owner = inst == Instances.end() ? nullptr : &inst->second;
        if (!run.Env.valid() || run.EnvOwner != owner) {
            run.Env = Lua->create_table();
            sol::table meta = Lua->create_table();
            meta[sol::meta_function::index] = owner ? sol::object(inst->second.Env) : sol::object(Lua->globals());
            run.Env[sol::metatable_key] = meta;
            run.EnvOwner = owner;
        }
        run.Env["self"] = MakeEntity(h);
        run.Env["bb"] = run.Blackboard;
        return run.Env;
    }

    ScriptEngine::Impl::BehaviorRun* ScriptEngine::Impl::BehaviorOf(entt::entity h) {
        auto& reg = ActiveScene->Registry();
        if (!reg.valid(h) || !reg.all_of<BehaviorTreeComponent>(h)) return nullptr;
        const auto& bc = reg.get<BehaviorTreeComponent>(h);
        if (bc.Path.empty()) return nullptr;
        std::string err;
        auto tree = LoadBehaviorTree(bc.Path, &err);
        if (!tree) {
            if (BehaviorFailed.insert(bc.Path).second) ReportError("[script] behaviour tree " + err);
            return nullptr;
        }
        auto [it, made] = Behaviors.try_emplace(h);
        BehaviorRun& run = it->second;
        if (!made && run.Path == bc.Path && run.Run.Tree() == tree) return &run;
        // New, or a changed tree (edited, or another file): start over, the blackboard keeps its values
        if (!made) StopBehavior(h, run);
        run.Path = bc.Path;
        run.Run.SetTree(tree);
        run.Mem.clear();
        run.Moves.clear();
        if (!run.Blackboard.valid()) run.Blackboard = Lua->create_table();
        for (auto& [key, value] : tree->Blackboard.items()) {
            if (run.Blackboard[key].valid() && run.Blackboard[key].get_type() != sol::type::lua_nil) continue;
            if (value.is_array() && value.size() == 3 && value[0].is_number() && value[1].is_number() && value[2].is_number())
                run.Blackboard[key] = glm::vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
            else run.Blackboard[key] = FromJson(value);
        }
        if (made && (!RestoreBehaviors.empty() || !LaterRestore.empty())) RestoreBehavior(h, run);
        return &run;
    }

    // A restored level (save game, level change, a stream back from memory): the run's blackboard and node states as
    // they were saved (CaptureState: "bt:<uid>" = { path, bb, run }). The node states only if the tree is the same.
    void ScriptEngine::Impl::RestoreBehavior(entt::entity h, BehaviorRun& run) {
        const std::string key = "bt:" + std::to_string(ActiveScene->GetID(h));
        nlohmann::json saved;
        if (auto it = RestoreBehaviors.find(key); it != RestoreBehaviors.end()) { saved = std::move(*it); RestoreBehaviors.erase(it); }
        else if (auto l = LaterRestore.find(key); l != LaterRestore.end()) { saved = std::move(*l); LaterRestore.erase(l); }
        if (!saved.is_object() || saved.value("path", std::string()) != run.Path) return;
        try {
            if (auto bb = saved.find("bb"); bb != saved.end() && bb->is_object()) {
                sol::object v = FromJson(*bb);
                if (v.get_type() == sol::type::table)
                    for (auto& [k, value] : v.as<sol::table>()) run.Blackboard[k] = value;
            }
        }
        catch (const std::exception& ex) { ReportError("[script] behaviour tree " + run.Path + " (saved blackboard): " + ex.what()); }
        if (!run.Run.Load(saved.value("run", nlohmann::json())))
            ENGINE_WARN("Behaviour tree {}: the saved run doesn't fit the tree as it is now, so it starts over (the blackboard is kept)", run.Path);
    }

} // namespace Engine
