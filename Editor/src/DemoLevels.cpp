#include "DemoLevels.h"

#include "Scene/Scene.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/Prefab.h"
#include "Scene/Particles.h"
#include "Scene/Terrain.h"
#include "Scene/Spline.h"
#include "Renderer/Model.h"
#include "Renderer/MaterialAsset.h"
#include "Core/Log.h"

#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <functional>
#include <string>

using namespace Engine;

namespace {

    // The look of a part: a material file with these values (an existing one under Materials/Generated with the same
    // values, else a new one named after `name`: LevelAssets::MaterialForLook), in every part's slot
    void SetLook(const LevelAssets& a, MeshRendererComponent& mr, const std::string& name, const glm::vec3& color,
                 float roughness = 0.5f, float metallic = 0.0f, const glm::vec3& emissive = glm::vec3(0.0f),
                 const std::string& albedoMap = "") {
        if (!a.MaterialForLook || !a.LoadMaterial) return;
        MaterialDesc d;
        d.Color = color;
        d.Roughness = roughness;
        d.Metallic = metallic;
        d.Emissive = emissive;
        d.AlbedoMap = albedoMap;
        MaterialSlot slot;
        slot.Path = a.MaterialForLook(name, d);
        if (slot.Path.empty()) return;
        slot.Asset = a.LoadMaterial(slot.Path);
        mr.Materials.assign(mr.Geometry ? std::max<size_t>(mr.Geometry->SubmeshCount(), 1) : 1, slot);
    }

    // ---- small builders. A "box" is the unit cube scaled to `size`, with a matching collider.
    Entity AddBox(Scene& scene, const LevelAssets& a, const std::string& name, const glm::vec3& pos,
        const glm::vec3& size, const glm::vec3& color, BodyType type = BodyType::Static,
        const glm::vec3& rotation = glm::vec3(0.0f)) {
        Entity e = scene.CreateEntity(name);
        auto& t = e.Get<TransformComponent>();
        t.Position = pos;
        t.Rotation = rotation;
        t.Scale = size;
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Cube;
        SetLook(a, mr, name, color, 0.7f);
        e.Add<RigidBodyComponent>().Type = type;
        return e;
    }

    // A thin slab lying on a surface, with a trigger volume `height` metres tall above it
    Entity AddPad(Scene& scene, const LevelAssets& a, const std::string& name, const glm::vec3& pos,
        float sx, float sz, float height, const glm::vec3& color, const glm::vec3& emissive, const char* script) {
        const float thick = 0.06f;
        Entity e = scene.CreateEntity(name);
        auto& t = e.Get<TransformComponent>();
        t.Position = pos;
        t.Scale = glm::vec3(sx, thick, sz);
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Cube;
        SetLook(a, mr, name, color, 0.5f, 0.0f, emissive);
        auto& rb = e.Add<RigidBodyComponent>();
        rb.IsTrigger = true;
        rb.Size = glm::vec3(1.0f, height / thick, 1.0f);      // collider sizes are multiplied by the scale
        rb.Center = glm::vec3(0.0f, 0.5f * height / thick, 0.0f);
        e.Add<ScriptComponent>().Path = script;
        return e;
    }

    Entity AddCoin(Scene& scene, const LevelAssets& a, const glm::vec3& pos) {
        Entity e = scene.CreateEntity("Coin");
        auto& t = e.Get<TransformComponent>();
        t.Position = pos;
        t.Scale = glm::vec3(0.3f, 0.3f, 0.08f);
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Cube;
        SetLook(a, mr, "Coin", glm::vec3(1.0f, 0.8f, 0.2f), 0.3f, 1.0f, glm::vec3(0.6f, 0.4f, 0.05f));
        e.Add<SpinComponent>().Speed = glm::vec3(0.0f, 2.0f, 0.0f);
        auto& rb = e.Add<RigidBodyComponent>();
        rb.IsTrigger = true;
        rb.Size = glm::vec3(2.0f, 2.0f, 6.0f);   // ~0.6 m around the thin coin
        e.Add<ScriptComponent>().Path = "Scripts/coin.lua";
        return e;
    }

    Entity AddPlayer(Scene& scene, const LevelAssets& a, const glm::vec3& pos) {
        Entity e = scene.CreateEntity("Player");
        auto& t = e.Get<TransformComponent>();
        t.Position = pos;
        t.Scale = glm::vec3(0.8f);
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Sphere;
        SetLook(a, mr, "Player", glm::vec3(0.3f, 0.55f, 1.0f), 0.35f, 0.0f, glm::vec3(0.0f), "checker");
        auto& rb = e.Add<RigidBodyComponent>();
        rb.Shape = ColliderShape::Sphere;
        rb.Mass = 2.0f;
        rb.Friction = 0.8f;
        e.Add<ScriptComponent>().Path = "Scripts/player.lua";
        return e;
    }

    Entity AddFloor(Scene& scene, const LevelAssets& a, float scale) {
        Entity e = scene.CreateEntity("Floor");
        auto& t = e.Get<TransformComponent>();
        t.Position = glm::vec3(0.0f, -1.0f, 0.0f);
        t.Scale = glm::vec3(scale, 1.0f, scale);
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Plane;
        SetLook(a, mr, "Floor", glm::vec3(0.8f), 0.85f, 0.0f, glm::vec3(0.0f), "checker");
        auto& rb = e.Add<RigidBodyComponent>();
        rb.Type = BodyType::Static;
        rb.Size = glm::vec3(12.0f, 1.0f, 12.0f);
        rb.Center = glm::vec3(0.0f, -0.5f, 0.0f);
        return e;
    }

    Entity AddSun(Scene& scene, float intensity) {
        Entity e = scene.CreateEntity("Sun");
        auto& t = e.Get<TransformComponent>();
        t.Position = glm::vec3(0.0f, 6.0f, 0.0f);
        t.Rotation = glm::vec3(-0.9f, 0.5f, 0.0f);
        t.Scale = glm::vec3(0.12f, 0.12f, 0.6f);
        e.Add<DirectionalLightComponent>().Intensity = intensity;
        return e;
    }

    // An instance of a prefab. The first time (no file yet) `make` builds the entity, which is saved
    // as the prefab and removed, so the prefab file can be edited afterwards and stays as edited.
    Entity FromPrefab(Scene& scene, PrefabLibrary& prefabs, const std::string& path,
        const std::function<Entity()>& make, const glm::vec3& pos) {
        if (!prefabs.Exists(path)) {
            Entity proto = make();
            if (!prefabs.Save(proto, path)) {             // can't write the file: keep a plain entity
                proto.Remove<PrefabComponent>();
                proto.Get<TransformComponent>().Position = pos;
                return proto;
            }
            scene.DestroyEntity(proto);
        }
        Entity e = prefabs.Instantiate(scene, path);
        if (e) e.Get<TransformComponent>().Position = pos;
        return e;
    }

    Entity AddCoinPrefab(Scene& scene, const LevelAssets& a, PrefabLibrary& prefabs, const glm::vec3& pos) {
        return FromPrefab(scene, prefabs, "Prefabs/coin.json", [&] { return AddCoin(scene, a, glm::vec3(0.0f)); }, pos);
    }

    // What spawner.lua drops: a small bouncy ball running ball.lua (the spawner picks its colour)
    void EnsureDropBallPrefab(Scene& scene, const LevelAssets& a, PrefabLibrary& prefabs) {
        const std::string path = "Prefabs/drop_ball.json";
        if (prefabs.Exists(path)) return;
        Entity e = scene.CreateEntity("Drop");
        e.Get<TransformComponent>().Scale = glm::vec3(0.4f);
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Sphere;
        SetLook(a, mr, "Drop", glm::vec3(1.0f), 0.4f);
        auto& rb = e.Add<RigidBodyComponent>();
        rb.Shape = ColliderShape::Sphere;
        rb.Restitution = 0.35f;
        e.Add<ScriptComponent>().Path = "Scripts/ball.lua";
        prefabs.Save(e, path);
        scene.DestroyEntity(e);
    }


    // Level geometry that never moves or changes is marked Static, so Play merges it: a Mesh Renderer
    // whose entity and ancestors have no script, spin, orbit, animator or moving (non-static) body
    void MarkStatic(Scene& scene) {
        auto& reg = scene.Registry();
        auto keepsStill = [&](entt::entity e) {
            if (reg.any_of<ScriptComponent, SpinComponent, OrbitComponent, AnimatorComponent>(e)) return false;
            const std::string& tag = reg.get<TagComponent>(e).Tag;   // units: moved by tactics.lua, not by their own script
            if (tag == "Enemy" || tag == "Hero") return false;
            if (const auto* rb = reg.try_get<RigidBodyComponent>(e))
                if (rb->Type != BodyType::Static || rb->IsTrigger) return false;
            return true;
        };
        for (auto [e, mr] : reg.view<MeshRendererComponent>().each()) {
            bool still = true;
            for (entt::entity x = e; still && x != entt::null; x = scene.GetParent(x)) still = keepsStill(x);
            mr.Static = still;
        }
    }

    // ---- tactics levels (tactics.lua). Units have no rigid body: the script moves them along nav paths.
    glm::mat4 BlockOffset(float w, float h) {          // a w x h x w block standing on the entity's origin
        return glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, h * 0.5f, 0.0f)), glm::vec3(w, h, w));
    }

    void AddHero(Scene& scene, const LevelAssets& a, const glm::vec3& pos, float yaw) {
        Entity e = scene.CreateEntity("Hero");
        e.Get<TransformComponent>().Position = pos;
        e.Get<TransformComponent>().Rotation = glm::vec3(0.0f, yaw, 0.0f);
        auto& mr = e.Add<MeshRendererComponent>();
        if (a.Fox && a.Fox->IsSkinned()) {
            mr.Geometry = a.Fox;
            mr.LocalOffset = a.Fox->GetGroundedMatrix(1.4f);
            mr.UseModelMaterials = a.Fox->HasTexturedMaterials();
            auto& an = e.Add<AnimatorComponent>();
            an.Clip = "Survey";
            for (float t : { 0.10f, 0.45f }) an.Events.push_back({ "Walk", t, "sound:Sounds/step.wav" });
            for (float t : { 0.20f, 0.75f }) an.Events.push_back({ "Run", t, "sound:Sounds/step.wav" });
        }
        else {                                         // no fox model: a blue block
            mr.Geometry = a.Cube;
            SetLook(a, mr, "Fox block", glm::vec3(0.3f, 0.55f, 1.0f));
            mr.LocalOffset = BlockOffset(0.6f, 1.4f);
        }
    }

    // A part of a placeholder figure: a primitive under `parent`, placed in its space
    Entity AddPart(Scene& scene, const LevelAssets& a, Entity parent, const char* name, const std::shared_ptr<Renderable>& geometry,
        const glm::vec3& pos, const glm::vec3& scale, const glm::vec3& color, float roughness = 0.5f, float metallic = 0.0f,
        const glm::vec3& emissive = glm::vec3(0.0f)) {
        Entity e = scene.CreateEntity(name);
        auto& t = e.Get<TransformComponent>();
        t.Position = pos;
        t.Scale = scale;
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = geometry;
        SetLook(a, mr, name, color, roughness, metallic, emissive);
        e.Add<ParentComponent>(ParentComponent{ parent.Get<IDComponent>().ID });
        return e;
    }

    // A placeholder enemy (until there is art): a capsule body, a head with eyes on its +Z side (the way
    // it faces) and a pointed hat, all children of the "Enemy" entity, which stands on its origin.
    // e:flash() on the root flashes every part.
    void AddEnemy(Scene& scene, const LevelAssets& a, const glm::vec3& pos) {
        Entity e = scene.CreateEntity("Enemy");
        e.Get<TransformComponent>().Position = pos;
        e.Add<NpcComponent>().Id = "goblin";          // its stats and loot: the database (Data/database.json)
        e.Add<BehaviorTreeComponent>().Path = "BehaviorTrees/goblin.json";   // its turn (leaves in goblin.lua; tactics.lua lends the moves)
        e.Add<ScriptComponent>().Path = "Scripts/goblin.lua";
        const glm::vec3 red(0.78f, 0.16f, 0.12f), dark(0.35f, 0.08f, 0.07f);
        const auto& body = a.Capsule ? a.Capsule : a.Cube;
        AddPart(scene, a, e, "Body", body, glm::vec3(0.0f, 0.62f, 0.0f), glm::vec3(0.56f, 0.32f, 0.56f), red, 0.55f);
        AddPart(scene, a, e, "Head", a.Sphere, glm::vec3(0.0f, 1.3f, 0.0f), glm::vec3(0.42f), dark, 0.5f);
        for (float side : { -1.0f, 1.0f })
            AddPart(scene, a, e, "Eye", a.Sphere, glm::vec3(0.09f * side, 1.35f, 0.17f), glm::vec3(0.09f), glm::vec3(1.0f, 0.9f, 0.4f), 0.2f, 0.0f,
                glm::vec3(1.2f, 0.9f, 0.2f));
        if (a.Cone) AddPart(scene, a, e, "Hat", a.Cone, glm::vec3(0.0f, 1.62f, 0.0f), glm::vec3(0.36f, 0.32f, 0.36f), glm::vec3(0.25f, 0.22f, 0.3f), 0.6f, 0.3f);
    }

    // The camera (tactics_camera.lua) and the entity running tactics.lua
    void AddTacticsDirector(Scene& scene, const glm::vec3& cameraPos) {
        Entity cam = scene.CreateEntity("Main Camera");
        cam.Get<TransformComponent>().Position = cameraPos;
        cam.Get<TransformComponent>().Rotation = glm::vec3(-0.85f, 0.0f, 0.0f);
        cam.Add<CameraComponent>().FOV = 50.0f;
        cam.Add<ScriptComponent>().Path = "Scripts/tactics_camera.lua";
        scene.CreateEntity("Tactics").Add<ScriptComponent>().Path = "Scripts/tactics.lua";
        scene.CreateEntity("Inventory").Add<ScriptComponent>().Path = "Scripts/inventory.lua";   // the bag (in `game`)
    }

    // A glowing pad that takes the hero to another level (exit.lua reads the target from the name:
    // "Exit: <scene file> > <entry>"). No body: it doesn't block the nav grid.
    void AddExit(Scene& scene, const LevelAssets& a, const std::string& sceneFile, const std::string& entry, const glm::vec3& pos) {
        Entity e = scene.CreateEntity("Exit: " + sceneFile + " > " + entry);
        auto& t = e.Get<TransformComponent>();
        t.Position = pos + glm::vec3(0.0f, 0.02f, 0.0f);
        t.Scale = glm::vec3(1.0f, 0.04f, 1.0f);
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Cube;
        SetLook(a, mr, "Exit", glm::vec3(0.2f, 0.7f, 0.8f), 0.5f, 0.0f, glm::vec3(0.1f, 0.6f, 0.8f));
        e.Add<ScriptComponent>().Path = "Scripts/exit.lua";
    }

    // Where the party appears when it arrives by that entry (tactics.lua: "Entry: <name>")
    void AddEntry(Scene& scene, const std::string& name, const glm::vec3& pos, float yaw) {
        Entity e = scene.CreateEntity("Entry: " + name);
        e.Get<TransformComponent>().Position = pos;
        e.Get<TransformComponent>().Rotation = glm::vec3(0.0f, yaw, 0.0f);
    }

    // A chest with a hinged lid (chest.lua opens it when the hero comes close: gold into game.gold)
    void AddChest(Scene& scene, const LevelAssets& a, const glm::vec3& pos, float yaw, const std::string& loot = "") {
        const glm::vec3 wood(0.5f, 0.3f, 0.15f), trim(0.85f, 0.65f, 0.25f);
        Entity chest = scene.CreateEntity(loot.empty() ? std::string("Chest") : "Chest: " + loot);   // chest.lua gives that item
        chest.Get<TransformComponent>().Position = pos;
        chest.Get<TransformComponent>().Rotation = glm::vec3(0.0f, yaw, 0.0f);
        auto& mr = chest.Add<MeshRendererComponent>();
        mr.Geometry = a.Cube;
        SetLook(a, mr, "Chest", wood, 0.8f);
        mr.LocalOffset = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.275f, 0.0f)), glm::vec3(0.9f, 0.55f, 0.6f));
        auto& rb = chest.Add<RigidBodyComponent>();    // static: its cell is not walkable
        rb.Type = BodyType::Static;
        rb.Size = glm::vec3(0.9f, 0.55f, 0.6f);
        rb.Center = glm::vec3(0.0f, 0.275f, 0.0f);
        chest.Add<ScriptComponent>().Path = "Scripts/chest.lua";

        Entity hinge = scene.CreateEntity("Lid Hinge");    // along the back top edge: turning it opens the lid
        hinge.Get<TransformComponent>().Position = glm::vec3(0.0f, 0.55f, -0.3f);
        hinge.Add<ParentComponent>(ParentComponent{ chest.Get<IDComponent>().ID });
        Entity lid = scene.CreateEntity("Lid");
        auto& lt = lid.Get<TransformComponent>();
        lt.Position = glm::vec3(0.0f, 0.06f, 0.3f);
        lt.Scale = glm::vec3(0.94f, 0.12f, 0.62f);
        auto& lm = lid.Add<MeshRendererComponent>();
        lm.Geometry = a.Cube;
        SetLook(a, lm, "Chest lid", trim, 0.4f, 0.6f);
        lid.Add<ParentComponent>(ParentComponent{ hinge.Get<IDComponent>().ID });
    }

    // Someone to talk to (npc.lua plays Dialogues/sage.json: walk close, press T). A static body: its cell isn't walkable.
    void AddSage(Scene& scene, const LevelAssets& a, const glm::vec3& pos) {
        Entity e = scene.CreateEntity("Sage");
        e.Get<TransformComponent>().Position = pos;
        e.Add<NpcComponent>().Id = "sage";
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Cube;
        SetLook(a, mr, "Sage", glm::vec3(0.25f, 0.7f, 0.65f), 0.5f);
        mr.LocalOffset = BlockOffset(0.6f, 1.7f);
        auto& rb = e.Add<RigidBodyComponent>();
        rb.Type = BodyType::Static;
        rb.Size = glm::vec3(0.6f, 1.7f, 0.6f);
        rb.Center = glm::vec3(0.0f, 0.85f, 0.0f);
        e.Add<ScriptComponent>().Path = "Scripts/npc.lua";       // plays Dialogues/sage.json
        Entity hat = scene.CreateEntity("Hat");            // so you can tell which way it faces
        auto& ht = hat.Get<TransformComponent>();
        ht.Position = glm::vec3(0.0f, 1.82f, 0.08f);
        ht.Scale = glm::vec3(0.5f, 0.24f, 0.5f);
        auto& hm = hat.Add<MeshRendererComponent>();
        hm.Geometry = a.Cube;
        SetLook(a, hm, "Sage hat", glm::vec3(0.35f, 0.25f, 0.6f));
        hat.Add<ParentComponent>(ParentComponent{ e.Get<IDComponent>().ID });
    }

} // namespace

void BuildScriptDemo(Scene& scene, const LevelAssets& a, PrefabLibrary& prefabs) {
    scene.Clear();
    AddFloor(scene, a, 1.0f);
    AddSun(scene, 1.2f);

    AddPad(scene, a, "Pad", glm::vec3(2.5f, -0.97f, -1.5f), 2.0f, 2.0f, 1.0f,
        glm::vec3(0.25f, 0.3f, 0.4f), glm::vec3(0.0f), "Scripts/pad.lua");
    {
        Entity e = scene.CreateEntity("Spawner");
        e.Get<TransformComponent>().Position = glm::vec3(2.5f, 4.0f, -1.5f);
        e.Add<ScriptComponent>().Path = "Scripts/spawner.lua";
    }
    EnsureDropBallPrefab(scene, a, prefabs);
    const int coins = 6;
    for (int i = 0; i < coins; i++) {
        const float ang = i * 6.2831853f / coins;
        AddCoinPrefab(scene, a, prefabs, glm::vec3(std::cos(ang) * 4.0f - 1.0f, -0.5f, std::sin(ang) * 3.0f + 1.0f));
    }
    Entity player = AddPlayer(scene, a, glm::vec3(-1.0f, -0.6f, 1.0f));
    if (a.Fox && a.Fox->IsSkinned()) {
        // An animated fox walking a circle (wander.lua cross-fades its Walk / Run / Survey clips)
        Entity e = scene.CreateEntity("Fox");
        e.Get<TransformComponent>().Position = glm::vec3(-3.0f, -1.0f, -3.0f);
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Fox;
        mr.LocalOffset = a.Fox->GetGroundedMatrix(1.6f);
        mr.UseModelMaterials = a.Fox->HasTexturedMaterials();
        auto& an = e.Add<AnimatorComponent>();
        an.Clip = "Walk";
        // Footsteps: a sound event on each paw strike (two per Walk cycle, two per Run stride)
        for (float t : { 0.10f, 0.45f }) an.Events.push_back({ "Walk", t, "sound:Sounds/step.wav" });
        for (float t : { 0.20f, 0.75f }) an.Events.push_back({ "Run", t, "sound:Sounds/step.wav" });
        // An additive layer: Survey's head movement on the neck and head, added to whatever the body
        // is doing (wander.lua fades it in to look around while walking)
        AnimLayer look;
        look.Clip = "Survey";
        look.Mask = "b_Neck_04";
        look.Weight = 0.0f;
        look.Additive = true;
        // Look-at IK on the player ball: wander.lua fades it in when the ball comes close
        AnimIK watch;
        watch.Type = IKType::Look;
        watch.Bone = "b_Head_05";
        watch.TargetID = player.Get<IDComponent>().ID;
        watch.Weight = 0.0f;
        watch.MaxAngle = 75.0f;
        watch.Chain = 2;
        an.IK.push_back(watch);
        an.Layers.push_back(look);
        e.Add<ScriptComponent>().Path = "Scripts/wander.lua";
    }
    // See-through pieces: a cutout fence along the back edge and a stained-glass panel (both solid)
    if (a.Fence) {
        for (int i = 0; i < 5; i++) {
            Entity e = AddBox(scene, a, "Fence", glm::vec3(-4.4f + i * 2.2f, -0.35f, -5.6f), glm::vec3(2.2f, 1.3f, 0.04f), glm::vec3(1.0f));
            auto& mr = e.Get<MeshRendererComponent>();
            SetLook(a, mr, "Fence", glm::vec3(1.0f), 0.7f, 0.0f, glm::vec3(0.0f), "Textures/fence.png");
            mr.Alpha = AlphaMode::Cutout;
        }
    }
    if (a.Window) {
        Entity e = AddBox(scene, a, "Stained glass", glm::vec3(1.6f, 0.0f, -4.3f), glm::vec3(2.0f, 2.0f, 0.05f),
            glm::vec3(1.0f), BodyType::Static, glm::vec3(0.0f, glm::radians(-15.0f), 0.0f));
        auto& mr = e.Get<MeshRendererComponent>();
        SetLook(a, mr, "Stained glass", glm::vec3(1.0f), 0.1f, 0.0f, glm::vec3(0.0f), "Textures/window.png");
        mr.Alpha = AlphaMode::Blend;
    }
    MarkStatic(scene);
    LOG_INFO("Script demo built. Press Play (Ctrl+P).");
}

void BuildCoinRush(Scene& scene, const LevelAssets& a, PrefabLibrary& prefabs) {
    scene.Clear();

    // ---- arena: 24 x 24 floor at y = -1, walled in
    AddFloor(scene, a, 2.0f);
    AddSun(scene, 1.3f);
    const glm::vec3 wall(0.35f, 0.4f, 0.55f);
    AddBox(scene, a, "Wall N", glm::vec3(0.0f, -0.4f, -12.25f), glm::vec3(25.0f, 1.2f, 0.5f), wall);
    AddBox(scene, a, "Wall S", glm::vec3(0.0f, -0.4f, 12.25f), glm::vec3(25.0f, 1.2f, 0.5f), wall);
    AddBox(scene, a, "Wall W", glm::vec3(-12.25f, -0.4f, 0.0f), glm::vec3(0.5f, 1.2f, 24.0f), wall);
    AddBox(scene, a, "Wall E", glm::vec3(12.25f, -0.4f, 0.0f), glm::vec3(0.5f, 1.2f, 24.0f), wall);

    // ---- raised platform (top at y = 0.5, z from -8 to -1) and the ramp up to it
    const glm::vec3 stone(0.85f, 0.72f, 0.52f);
    AddBox(scene, a, "Platform", glm::vec3(0.0f, -0.25f, -4.5f), glm::vec3(9.0f, 1.5f, 7.0f), stone);
    {
        // Rises 1.5 m over 5 m: low end on the floor at z = 4, high end at the platform edge (z = -1)
        const float run = 5.0f, rise = 1.5f, thick = 0.3f;
        const float angle = std::atan(rise / run);
        const float length = std::sqrt(run * run + rise * rise) + 0.1f;
        const float yMid = -1.0f + rise * 0.5f - 0.5f * thick / std::cos(angle);   // top surface on the line
        AddBox(scene, a, "Ramp", glm::vec3(0.0f, yMid, 1.5f), glm::vec3(3.5f, thick, length), stone,
            BodyType::Static, glm::vec3(angle, 0.0f, 0.0f));
    }

    // ---- the sweeper: a kinematic bar spinning across the platform
    {
        Entity e = AddBox(scene, a, "Sweeper", glm::vec3(0.0f, 0.75f, -4.5f), glm::vec3(4.4f, 0.35f, 0.35f),
            glm::vec3(0.9f, 0.3f, 0.2f), BodyType::Kinematic);
        SetLook(a, e.Get<MeshRendererComponent>(), "Sweeper", glm::vec3(0.9f, 0.3f, 0.2f), 0.7f, 0.0f, glm::vec3(0.4f, 0.05f, 0.02f));
        e.Add<SpinComponent>().Speed = glm::vec3(0.0f, 1.4f, 0.0f);
    }

    // ---- hazards and helpers
    const glm::vec3 lava(0.35f, 0.03f, 0.01f), lavaGlow(1.4f, 0.12f, 0.01f);
    for (float x : { -4.5f, 4.5f }) {
        Entity e = AddPad(scene, a, "Lava", glm::vec3(x, -0.97f, 2.0f), 3.0f, 6.0f, 0.4f, lava, lavaGlow, "Scripts/hazard.lua");
        auto& snd = e.Add<AudioSourceComponent>();     // a low bubbling you hear as you get close
        snd.Clip = "Sounds/lava_loop.wav";
        snd.Volume = 0.6f;
        snd.MinDistance = 2.0f;
        snd.MaxDistance = 14.0f;
        // Embers drifting up off the lava (a box emitter the size of the pad)
        auto& embers = e.Add<ParticleEmitterComponent>();
        ApplyParticlePreset(embers, "Embers");
        embers.ShapeSize = glm::vec3(0.9f, 0.0f, 0.9f);
        embers.Rate = 22.0f;
        embers.Size = glm::vec2(0.07f, 0.13f);
        embers.Speed = glm::vec2(0.6f, 1.4f);
    }
    AddPad(scene, a, "Bouncer", glm::vec3(7.0f, -0.97f, -4.5f), 1.6f, 1.6f, 0.5f,
        glm::vec3(0.2f, 0.6f, 0.3f), glm::vec3(0.1f, 0.8f, 0.3f), "Scripts/bouncer.lua");
    AddPad(scene, a, "Goal", glm::vec3(0.0f, 0.53f, -7.5f), 2.0f, 1.0f, 1.0f,
        glm::vec3(0.9f), glm::vec3(0.3f), "Scripts/goal.lua");

    // ---- coins: start area, ramp, platform, above the bouncer, far corners
    for (const glm::vec3& p : {
             glm::vec3(0.0f, -0.5f, 7.0f), glm::vec3(-8.0f, -0.5f, 6.0f), glm::vec3(9.0f, -0.5f, 8.0f),
             glm::vec3(0.0f, -0.05f, 2.5f), glm::vec3(-3.0f, 1.0f, -2.5f), glm::vec3(3.0f, 1.0f, -6.5f),
             glm::vec3(7.0f, 1.8f, -4.5f), glm::vec3(-9.0f, -0.5f, -9.0f) })
        AddCoinPrefab(scene, a, prefabs, p);

    {
        Entity e = scene.CreateEntity("Platform Light");
        e.Get<TransformComponent>().Position = glm::vec3(0.0f, 3.0f, -4.5f);
        auto& l = e.Add<PointLightComponent>();
        l.Color = glm::vec3(1.0f, 0.75f, 0.45f);
        l.Intensity = 2.0f;
    }

    AddPlayer(scene, a, glm::vec3(0.0f, -0.6f, 9.0f));
    {
        Entity e = scene.CreateEntity("Main Camera");
        auto& t = e.Get<TransformComponent>();
        t.Position = glm::vec3(0.0f, 2.9f, 15.5f);
        t.Rotation = glm::vec3(-0.45f, 0.0f, 0.0f);
        e.Add<CameraComponent>();
        e.Add<ScriptComponent>().Path = "Scripts/follow.lua";
    }
    {
        Entity e = scene.CreateEntity("Game");
        e.Add<ScriptComponent>().Path = "Scripts/game.lua";
    }
    MarkStatic(scene);
    LOG_INFO("Coin Rush built. Press Play (Ctrl+P).");
}

void BuildTacticsTest(Scene& scene, const LevelAssets& a, PrefabLibrary&) {
    scene.Clear();

    // ---- 24 x 24 arena at y = -1, walled in. Everything is aligned to whole metres, so with
    // 1 m cells every cell centre sits in the middle of a tile (x.5, z.5).
    AddFloor(scene, a, 2.0f);
    AddSun(scene, 1.25f);
    const glm::vec3 wall(0.35f, 0.4f, 0.55f), stone(0.85f, 0.72f, 0.52f), wood(0.55f, 0.36f, 0.2f);
    AddBox(scene, a, "Wall N", glm::vec3(0.0f, -0.4f, -12.25f), glm::vec3(25.0f, 1.2f, 0.5f), wall);
    AddBox(scene, a, "Wall S", glm::vec3(0.0f, -0.4f, 12.25f), glm::vec3(25.0f, 1.2f, 0.5f), wall);
    AddBox(scene, a, "Wall W", glm::vec3(-12.25f, -0.4f, 0.0f), glm::vec3(0.5f, 1.2f, 24.0f), wall);
    AddBox(scene, a, "Wall E", glm::vec3(12.25f, -0.4f, 0.0f), glm::vec3(0.5f, 1.2f, 24.0f), wall);

    // ---- two high terraces (top y = 1.5) along the north wall, joined by a bridge. The ground under
    // the bridge stays walkable (2.2 m of head room): those columns have two layers.
    AddBox(scene, a, "Terrace W", glm::vec3(-8.0f, 0.25f, -9.0f), glm::vec3(8.0f, 2.5f, 6.0f), stone);
    AddBox(scene, a, "Terrace E", glm::vec3(8.0f, 0.25f, -9.0f), glm::vec3(8.0f, 2.5f, 6.0f), stone);
    AddBox(scene, a, "Bridge", glm::vec3(0.0f, 1.35f, -9.0f), glm::vec3(8.0f, 0.3f, 2.0f), wood);
    AddBox(scene, a, "Rail N", glm::vec3(0.0f, 1.9f, -10.05f), glm::vec3(8.0f, 0.8f, 0.1f), wood);
    AddBox(scene, a, "Rail S", glm::vec3(0.0f, 1.9f, -7.95f), glm::vec3(8.0f, 0.8f, 0.1f), wood);

    // ---- a ramp up to the west terrace: 2.5 m over 8 m (about 0.31 m per cell, under the 0.4 m step)
    {
        const float run = 8.0f, rise = 2.5f, thick = 0.3f;
        const float angle = std::atan(rise / run);
        const float length = std::sqrt(run * run + rise * rise) + 0.1f;
        const float yMid = -1.0f + rise * 0.5f - 0.5f * thick / std::cos(angle);
        AddBox(scene, a, "Ramp", glm::vec3(-8.0f, yMid, -2.0f), glm::vec3(4.0f, thick, length), stone,
            BodyType::Static, glm::vec3(angle, 0.0f, 0.0f));
    }

    // ---- a dais in the east, reached only by two 0.3 m steps on its west side
    AddBox(scene, a, "Step 1", glm::vec3(3.5f, -0.85f, 3.5f), glm::vec3(1.0f, 0.3f, 5.0f), stone);
    AddBox(scene, a, "Step 2", glm::vec3(4.5f, -0.7f, 3.5f), glm::vec3(1.0f, 0.6f, 5.0f), stone);
    AddBox(scene, a, "Dais", glm::vec3(7.5f, -0.55f, 3.5f), glm::vec3(5.0f, 0.9f, 5.0f), stone);

    // ---- a thin fence on a cell boundary (x = 0): the cells on both sides are walkable, the link
    // between them is not. And a few crates, one cell each.
    AddBox(scene, a, "Fence", glm::vec3(0.0f, -0.4f, 4.0f), glm::vec3(0.1f, 1.2f, 8.0f), wood);
    for (const glm::vec3& p : { glm::vec3(2.5f, -0.5f, 8.5f), glm::vec3(-6.5f, -0.5f, 6.5f),
             glm::vec3(6.5f, -0.5f, -2.5f), glm::vec3(-2.5f, -0.5f, -2.5f), glm::vec3(-3.5f, -0.5f, -2.5f) })
        AddBox(scene, a, "Crate", p, glm::vec3(1.0f), wood * 1.3f);

    {
        Entity e = scene.CreateEntity("Bridge Light");
        e.Get<TransformComponent>().Position = glm::vec3(0.0f, 4.0f, -6.0f);
        auto& l = e.Add<PointLightComponent>();
        l.Color = glm::vec3(1.0f, 0.8f, 0.55f);
        l.Intensity = 2.0f;
    }

    // ---- the way down to the cellar (a second level), where you arrive from it, and a chest
    AddExit(scene, a, "tactics_cellar.json", "From Yard", glm::vec3(-10.5f, -1.0f, 10.5f));
    AddEntry(scene, "From Cellar", glm::vec3(-8.5f, -1.0f, 10.5f), 1.5708f);
    AddChest(scene, a, glm::vec3(10.5f, -1.0f, 10.5f), 3.14159f, "gem");
    AddSage(scene, a, glm::vec3(-4.5f, -1.0f, 7.5f));

    // ---- the units. They have no rigid body: tactics.lua moves them along nav paths.
    AddHero(scene, a, glm::vec3(-2.5f, -1.0f, 9.5f), 3.14159265f);
    for (const glm::vec3& p : { glm::vec3(7.5f, -0.1f, 2.5f), glm::vec3(8.5f, -0.1f, 4.5f), glm::vec3(9.5f, 1.5f, -9.5f) })
        AddEnemy(scene, a, p);
    AddTacticsDirector(scene, glm::vec3(-2.5f, 8.0f, 17.0f));
    MarkStatic(scene);
    LOG_INFO("Tactics test built. Press Play (Ctrl+P), then click the ground to move; C starts combat.");
}

void BuildTacticsCellar(Scene& scene, const LevelAssets& a, PrefabLibrary&) {
    scene.Clear();

    // ---- a 12 x 12 room at y = -1 with four pillars, dimly lit
    AddFloor(scene, a, 1.0f);
    AddSun(scene, 0.35f);
    const glm::vec3 wall(0.3f, 0.28f, 0.32f), stone(0.55f, 0.5f, 0.45f);
    AddBox(scene, a, "Wall N", glm::vec3(0.0f, 0.0f, -6.25f), glm::vec3(13.0f, 2.0f, 0.5f), wall);
    AddBox(scene, a, "Wall S", glm::vec3(0.0f, 0.0f, 6.25f), glm::vec3(13.0f, 2.0f, 0.5f), wall);
    AddBox(scene, a, "Wall W", glm::vec3(-6.25f, 0.0f, 0.0f), glm::vec3(0.5f, 2.0f, 12.0f), wall);
    AddBox(scene, a, "Wall E", glm::vec3(6.25f, 0.0f, 0.0f), glm::vec3(0.5f, 2.0f, 12.0f), wall);
    for (const glm::vec3& p : { glm::vec3(-2.5f, 0.25f, -2.5f), glm::vec3(2.5f, 0.25f, -2.5f),
             glm::vec3(-2.5f, 0.25f, 2.5f), glm::vec3(2.5f, 0.25f, 2.5f) })
        AddBox(scene, a, "Pillar", p, glm::vec3(1.0f, 2.5f, 1.0f), stone);
    for (const glm::vec3& p : { glm::vec3(0.5f, -0.5f, -4.5f), glm::vec3(4.5f, -0.5f, 0.5f) })
        AddBox(scene, a, "Crate", p, glm::vec3(1.0f), glm::vec3(0.55f, 0.36f, 0.2f) * 1.3f);
    for (const glm::vec3& p : { glm::vec3(0.0f, 2.2f, 0.0f), glm::vec3(-4.0f, 1.6f, 4.0f) }) {
        Entity e = scene.CreateEntity("Lamp");
        e.Get<TransformComponent>().Position = p;
        auto& l = e.Add<PointLightComponent>();
        l.Color = glm::vec3(1.0f, 0.65f, 0.35f);
        l.Intensity = 2.5f;
    }

    AddExit(scene, a, "tactics_test.json", "From Cellar", glm::vec3(-4.5f, -1.0f, 4.5f));
    AddEntry(scene, "From Yard", glm::vec3(-4.5f, -1.0f, 2.5f), 3.14159f);
    AddChest(scene, a, glm::vec3(4.5f, -1.0f, -4.5f), 0.0f, "helmet");

    AddHero(scene, a, glm::vec3(-4.5f, -1.0f, 2.5f), 3.14159265f);
    AddEnemy(scene, a, glm::vec3(3.5f, -1.0f, -1.5f));
    AddTacticsDirector(scene, glm::vec3(-4.5f, 7.0f, 9.0f));
    MarkStatic(scene);
    LOG_INFO("Tactics cellar built (the yard's stairs lead here: tactics_test.json).");
}

// The four layers of the terrain examples: textures + maps from Tools/terrain_textures.py, and the same look as a
// material file (Assets/Materials/Terrain), which wins when it loads
static void SetupTerrainLayers(TerrainComponent& t, const LevelAssets& a) {
    for (int i = 0; i < 4; i++) {
        if (!a.TerrainLayers[i]) continue;
        t.Layers[i].Texture = a.TerrainLayers[i];
        t.Layers[i].Color = glm::vec3(1.0f);     // the textures carry the colour
        static const char* kNames[4] = { "grass", "earth", "rock", "sand" };
        const std::string base = std::string("Textures/Terrain/") + kNames[i];
        t.Layers[i].NormalMap = base + "_normal.png";
        t.Layers[i].RoughnessMap = base + "_rough.png";
        t.Layers[i].HeightMap = base + "_height.png";
        t.Layers[i].Roughness = 1.0f;
        if (a.TerrainSurface) t.Layers[i].Surface = a.TerrainSurface(t.Layers[i]);
        t.Layers[i].LayerMaterial.Path = std::string("Materials/Terrain/") + kNames[i] + ".mat";
        if (a.LoadMaterial) t.Layers[i].LayerMaterial.Asset = a.LoadMaterial(t.Layers[i].LayerMaterial.Path);
    }
    t.Layers[0].Tiling = 3.0f;
    t.Layers[2].Tiling = 7.0f;
}

void BuildTerrainDemo(Scene& scene, const LevelAssets& a, PrefabLibrary&) {
    scene.Clear();
    AddSun(scene, 2.2f).Get<TransformComponent>().Rotation = glm::vec3(-0.75f, 0.9f, 0.0f);

    // 120 x 120 m of fractal hills, painted by their shape: grass, rock on the slopes, sand down by the water
    Entity ground = scene.CreateEntity("Terrain");
    auto& t = ground.Add<TerrainComponent>();
    t.Size = glm::vec2(120.0f, 120.0f);
    t.DataPath = "Terrains/terrain.terrain";
    t.Data = std::make_shared<TerrainData>(257);
    TerrainNoise hills;
    hills.Height = 16.0f;
    hills.FeatureSize = 55.0f;
    hills.Octaves = 5;
    hills.Roughness = 0.42f;
    hills.Ridges = 0.35f;
    hills.Seed = 7;
    t.Data->Generate(hills, t.Size);
    // A level meadow in the middle (the brush, as the editor uses it)
    TerrainBrush flat;
    flat.Mode = TerrainBrushMode::Flatten;
    flat.Radius = 14.0f;
    flat.Falloff = 0.8f;
    flat.Strength = 1.0f;
    float meadow = 0.0f;
    t.Data->HeightAt(t.Size, 0.0f, 0.0f, meadow);
    flat.Target = std::max(meadow, 4.0f);
    for (int i = 0; i < 40; i++) t.Data->ApplyBrush(flat, t.Size, glm::vec2(0.0f), 0.05f);
    TerrainData::AutoPaintRules rules;
    rules.BaseLayer = 0;
    rules.SteepLayer = 2;  rules.SteepDegrees = 34.0f;
    rules.LowLayer = 3;    rules.LowHeight = 2.2f;
    t.Data->AutoPaint(t.Size, rules);
    SetupTerrainLayers(t, a);
    auto& rb = ground.Add<RigidBodyComponent>();
    rb.Type = BodyType::Static;
    rb.Shape = ColliderShape::Terrain;
    rb.Friction = 0.8f;
    rb.Restitution = 0.0f;

    // Water over the lowest ground
    {
        Entity w = scene.CreateEntity("Water");
        auto& tr = w.Get<TransformComponent>();
        tr.Position = glm::vec3(0.0f, 1.3f, 0.0f);
        tr.Scale = glm::vec3(10.0f, 1.0f, 10.0f);          // the 12 m plane: 120 m
        auto& mr = w.Add<MeshRendererComponent>();
        mr.Geometry = a.Grid ? a.Grid : a.Plane;            // the water graph's waves move its vertices
        mr.Materials = { MaterialSlot{ "Materials/water.mat", a.LoadMaterial ? a.LoadMaterial("Materials/water.mat") : nullptr } };
        mr.Alpha = AlphaMode::Blend;
        mr.CastShadows = false;
    }

    // Grass only where layer 1 (grass) is painted, standing on the hills
    {
        Entity g = scene.CreateEntity("Meadow grass");
        auto& f = g.Add<FoliageComponent>();
        f.Size = glm::vec2(110.0f, 110.0f);
        f.Density = 4.0f;
        f.TerrainLayer = 0;
        f.FollowTerrain = true;
        f.DrawDistance = 55.0f;
    }

    // Balls dropped on the slopes roll down to the meadow and the water
    for (int i = 0; i < 6; i++) {
        const float ang = i * 1.047f + 0.3f;
        const glm::vec3 p(std::cos(ang) * 24.0f, 0.0f, std::sin(ang) * 24.0f);
        float y = 0.0f;
        TerrainSurfaceAt(scene, p.x, p.z, y);
        Entity b = AddBox(scene, a, "Ball", glm::vec3(p.x, y + 3.0f, p.z), glm::vec3(1.0f), glm::vec3(0.9f, 0.35f + 0.1f * i, 0.2f), BodyType::Dynamic);
        b.Get<MeshRendererComponent>().Geometry = a.Sphere;
        auto& brb = b.Get<RigidBodyComponent>();
        brb.Shape = ColliderShape::Sphere;
        brb.Mass = 5.0f;
    }

    // A fox wandering a hillside west of the meadow: foot placement keeps its paws on the slope
    if (a.Fox && a.Fox->IsSkinned()) {
        const glm::vec2 at(-18.0f, 12.0f);
        float y = 0.0f;
        TerrainSurfaceAt(scene, at.x, at.y, y);
        Entity e = scene.CreateEntity("Hillside Fox");
        e.Get<TransformComponent>().Position = glm::vec3(at.x, y, at.y);
        auto& mr = e.Add<MeshRendererComponent>();
        mr.Geometry = a.Fox;
        mr.LocalOffset = a.Fox->GetGroundedMatrix(1.6f);
        mr.UseModelMaterials = a.Fox->HasTexturedMaterials();
        auto& an = e.Add<AnimatorComponent>();
        an.Graph = "AnimGraphs/fox.json";
        an.Feet.Enabled = true;
        for (const char* bone : { "b_LeftFoot01_017", "b_RightFoot01_021", "b_LeftHand_011", "b_RightHand_08" })
            an.Feet.Feet.push_back(FootIKLeg{ bone });
        e.Add<ScriptComponent>().Path = "Scripts/wander_graph.lua";
    }

    {
        Entity cam = scene.CreateEntity("Main Camera");
        auto& tr = cam.Get<TransformComponent>();
        tr.Position = glm::vec3(0.0f, flat.Target + 14.0f, 42.0f);
        tr.Rotation = glm::vec3(-0.32f, 0.0f, 0.0f);
        cam.Add<CameraComponent>().FOV = 55.0f;
    }
    LOG_INFO("Terrain demo built: select the Terrain for its brushes (Inspector > Terrain).");
}

void BuildRoadsDemo(Scene& scene, const LevelAssets& a, PrefabLibrary&) {
    scene.Clear();
    AddSun(scene, 2.2f).Get<TransformComponent>().Rotation = glm::vec3(-0.7f, 2.2f, 0.0f);

    // 160 x 160 m of hills
    Entity ground = scene.CreateEntity("Terrain");
    auto& t = ground.Add<TerrainComponent>();
    t.Size = glm::vec2(160.0f, 160.0f);
    t.DataPath = "Terrains/roads.terrain";
    t.Data = std::make_shared<TerrainData>(257);
    TerrainNoise hills;
    hills.Height = 14.0f;
    hills.FeatureSize = 60.0f;
    hills.Octaves = 5;
    hills.Roughness = 0.45f;
    hills.Ridges = 0.25f;
    hills.Seed = 11;
    t.Data->Generate(hills, t.Size);
    SetupTerrainLayers(t, a);
    auto& rb = ground.Add<RigidBodyComponent>();
    rb.Type = BodyType::Static;
    rb.Shape = ColliderShape::Terrain;
    rb.Friction = 0.8f;
    rb.Restitution = 0.0f;

    // A river from the north-west hills down to a lake in the south-east: its surface falls evenly along the way
    const std::vector<glm::vec2> path = { { -62.0f, -58.0f }, { -46.0f, -38.0f }, { -38.0f, -14.0f }, { -20.0f, 2.0f },
                                          { 0.0f, 9.0f }, { 18.0f, 24.0f }, { 32.0f, 42.0f }, { 42.0f, 55.0f } };
    const float top = 9.0f, low = 1.6f;
    std::vector<float> along(path.size(), 0.0f);
    for (size_t i = 1; i < path.size(); i++) along[i] = along[i - 1] + glm::length(path[i] - path[i - 1]);
    Entity river = scene.CreateEntity("River");
    auto& rs = river.Add<SplineComponent>();
    rs.Points.clear();
    for (size_t i = 0; i < path.size(); i++)
        rs.Points.push_back(glm::vec3(path[i].x, glm::mix(top, low, along[i] / along.back()), path[i].y));
    auto& rr = river.Add<RoadComponent>();
    rr.Kind = RoadKind::River;
    rr.Width = 6.0f;
    rr.Depth = 1.6f;
    rr.Flow = 1.8f;
    rr.Falloff = 5.0f;
    rr.UVLength = 6.0f;
    {
        auto& mr = river.Add<MeshRendererComponent>();
        mr.Materials = { MaterialSlot{ "Materials/water.mat", a.LoadMaterial ? a.LoadMaterial("Materials/water.mat") : nullptr } };
        mr.Alpha = AlphaMode::Blend;
        mr.CastShadows = false;
        auto& w = river.Add<WaterComponent>();
        w.Caustics = 0.0f;                                  // (it falls 7 m: see Scene/Spline)
        w.SplashSound = "Sounds/splash.wav";
        river.Add<ScriptComponent>().Path = "Scripts/river_crates.lua";
    }
    // A valley for it: the ground near its course eases towards a bank a metre over the water, and a basin for the lake
    const SplineCurve riverCurve = SplineWorldCurve(scene, river.GetHandle());
    const glm::vec2 lake(50.0f, 63.0f);
    {
        const int res = (int)t.Data->Resolution();
        for (int z = 0; z < res; z++)
            for (int x = 0; x < res; x++) {
                const float wx = ((float)x / (res - 1) - 0.5f) * t.Size.x, wz = ((float)z / (res - 1) - 0.5f) * t.Size.y;
                float h = t.Data->At(x, z);
                SplineHit hit;
                if (SplineClosest(riverCurve, glm::vec3(wx, h, wz), hit, true)) {
                    const float k = std::exp(-(hit.Gap * hit.Gap) / (18.0f * 18.0f));
                    h = glm::mix(h, hit.Point.y + 1.0f, k * 0.92f);
                }
                const float dl = glm::length(glm::vec2(wx, wz) - lake);
                h = glm::mix(h, low - 2.6f, 1.0f - glm::smoothstep(10.0f, 24.0f, dl));
                t.Data->Set(x, z, h);
            }
    }
    CarveTerrain(scene, river.GetHandle());

    // A road along the valley side, 15 m east of the river, its height eased along the ground
    Entity road = scene.CreateEntity("Road");
    {
        auto& s = road.Add<SplineComponent>();
        s.Points.clear();
        for (size_t i = 0; i + 1 < path.size(); i++) {
            const glm::vec2 d = glm::normalize((i + 1 < path.size() ? path[i + 1] : path[i]) - (i > 0 ? path[i - 1] : path[i]));
            const glm::vec2 right(-d.y, d.x);                   // facing +Z, right is -X (Scene/Spline SplineRight)
            const glm::vec2 p = path[i] + right * -15.0f;
            float y = 0.0f;
            TerrainSurfaceAt(scene, p.x, p.y, y);
            s.Points.push_back(glm::vec3(p.x, y, p.y));
        }
        for (int pass = 0; pass < 2; pass++) {                  // a gentler climb
            std::vector<glm::vec3> eased = s.Points;
            for (size_t i = 1; i + 1 < s.Points.size(); i++) eased[i].y = (s.Points[i - 1].y + 2.0f * s.Points[i].y + s.Points[i + 1].y) * 0.25f;
            s.Points = eased;
        }
        auto& r = road.Add<RoadComponent>();
        r.Width = 4.5f;
        r.Falloff = 5.0f;
        r.UVLength = 4.5f;
        road.Add<MeshRendererComponent>().Materials = { MaterialSlot{ "Materials/road.mat", a.LoadMaterial ? a.LoadMaterial("Materials/road.mat") : nullptr } };
    }
    CarveTerrain(scene, road.GetHandle());

    // Paint: sand by the water, rock on steep cuts, earth under the road
    TerrainData::AutoPaintRules rules;
    rules.BaseLayer = 0;
    rules.SteepLayer = 2;  rules.SteepDegrees = 34.0f;
    rules.LowLayer = 3;    rules.LowHeight = 2.4f;
    t.Data->AutoPaint(t.Size, rules);
    {
        TerrainBrush paint;
        paint.Mode = TerrainBrushMode::Paint;
        paint.Layer = 1;
        paint.Radius = 3.6f;
        paint.Falloff = 0.5f;
        paint.Strength = 1.0f;
        const SplineCurve rc = SplineWorldCurve(scene, road.GetHandle());
        for (float d = 0.0f; d <= rc.Length; d += 1.0f) {
            const glm::vec3 p = SplineAt(rc, d).Position;
            for (int k = 0; k < 6; k++) t.Data->ApplyBrush(paint, t.Size, glm::vec2(p.x, p.z), 0.05f);
        }
        paint.Layer = 3;                                        // a sandy bed and banks
        paint.Radius = 5.0f;
        for (float d = 0.0f; d <= riverCurve.Length; d += 1.0f) {
            const glm::vec3 p = SplineAt(riverCurve, d).Position;
            for (int k = 0; k < 6; k++) t.Data->ApplyBrush(paint, t.Size, glm::vec2(p.x, p.z), 0.05f);
        }
    }

    // The lake the river runs into
    {
        Entity w = scene.CreateEntity("Lake");
        auto& tr = w.Get<TransformComponent>();
        tr.Position = glm::vec3(lake.x, low, lake.y);
        tr.Scale = glm::vec3(3.0f, 1.0f, 3.0f);            // the 12 m grid: 36 m
        auto& mr = w.Add<MeshRendererComponent>();
        mr.Geometry = a.Grid ? a.Grid : a.Plane;
        mr.Materials = { MaterialSlot{ "Materials/water.mat", a.LoadMaterial ? a.LoadMaterial("Materials/water.mat") : nullptr } };
        mr.Alpha = AlphaMode::Blend;
        mr.CastShadows = false;
        auto& wc = w.Add<WaterComponent>();
        wc.Depth = 4.0f;
        wc.SplashSound = "Sounds/splash.wav";
    }

    // A swimmer walking from the south-east shore out into the lake and back (swimmer.lua), and a sheet afloat
    {
        const glm::vec2 shore(66.0f, 76.0f);
        float y = 0.0f;
        TerrainSurfaceAt(scene, shore.x, shore.y, y);
        Entity e = scene.CreateEntity("Swimmer");
        e.Get<TransformComponent>().Position = glm::vec3(shore.x, y + 0.05f, shore.y);
        auto& c = e.Add<CharacterControllerComponent>();
        c.Center = glm::vec3(0.0f, 0.5f * c.Height, 0.0f);       // the origin at its feet
        e.Add<ScriptComponent>().Path = "Scripts/swimmer.lua";
        Entity model = scene.CreateEntity("Model");
        auto& mr = model.Add<MeshRendererComponent>();
        mr.Geometry = a.Capsule;
        SetLook(a, mr, "Swimmer", glm::vec3(0.95f, 0.55f, 0.15f), 0.6f);
        auto& mt = model.Get<TransformComponent>();
        mt.Position = c.Center;
        mt.Scale = glm::vec3(2.0f * c.Radius, 0.5f * c.Height, 2.0f * c.Radius);
        scene.SetParent(model.GetHandle(), e.GetHandle(), false);
        Entity nose = scene.CreateEntity("Nose");
        auto& nr = nose.Add<MeshRendererComponent>();
        nr.Geometry = a.Cube;
        SetLook(a, nr, "Swimmer nose", glm::vec3(0.2f, 0.2f, 0.25f), 0.6f);
        auto& nt = nose.Get<TransformComponent>();
        nt.Position = glm::vec3(0.0f, 1.45f, 0.38f);
        nt.Scale = glm::vec3(0.25f, 0.12f, 0.2f);
        scene.SetParent(nose.GetHandle(), e.GetHandle(), false);
    }
    {
        Entity s = scene.CreateEntity("Lake Sheet");
        s.Get<TransformComponent>().Position = glm::vec3(lake.x - 4.0f, low + 1.6f, lake.y + 3.0f);
        auto& cl = s.Add<ClothComponent>();
        cl.Size = glm::vec2(2.5f, 2.5f);
        cl.Pin = ClothPin::None;
        cl.Wind = 0.3f;
        auto& mr = s.Add<MeshRendererComponent>();
        mr.DoubleSided = true;
        SetLook(a, mr, "Lake Sheet", glm::vec3(0.85f, 0.8f, 0.65f), 0.9f);
    }

    // Grass on the grass layer
    {
        Entity g = scene.CreateEntity("Meadow grass");
        auto& f = g.Add<FoliageComponent>();
        f.Size = glm::vec2(150.0f, 150.0f);
        f.Density = 3.0f;
        f.TerrainLayer = 0;
        f.FollowTerrain = true;
        f.DrawDistance = 50.0f;
    }

    // A camera that drives along the road (spline_ride.lua)
    {
        Entity cam = scene.CreateEntity("Main Camera");
        auto& tr = cam.Get<TransformComponent>();
        tr.Position = glm::vec3(-20.0f, 30.0f, 60.0f);
        tr.Rotation = glm::vec3(-0.4f, -0.5f, 0.0f);
        cam.Add<CameraComponent>().FOV = 60.0f;
        cam.Add<ScriptComponent>().Path = "Scripts/spline_ride.lua";
    }
    LOG_INFO("Roads and rivers built: select the Road or the River for their splines (drag the points; Inspector > Carve the terrain).");
}
