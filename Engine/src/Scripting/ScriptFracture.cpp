// Destruction: FractureComponent's runtime (breaking on impacts, pieces, their fading) and its Lua bindings: e.fracture,
// e:add_fracture, fracture.* (part of ScriptEngine: see ScriptEngineImpl.h; the geometry is Scene/Fracture.h)
#include "Scripting/ScriptEngineImpl.h"
#include "Scene/Fracture.h"

namespace Engine {

    // Break e at point (world) with impulse (N*s, world: the push it took). Returns the pieces (none: it can't break:
    // no fracture, broken already, no geometry, or a skinned one). The entity is destroyed when nothing iterates.
    std::vector<entt::entity> ScriptEngine::Impl::Shatter(Scene& scene, entt::entity e, const glm::vec3& point, const glm::vec3& impulse) {
        std::vector<entt::entity> out;
        auto& reg = scene.Registry();
        if (!reg.valid(e)) return out;
        auto* fc = reg.try_get<FractureComponent>(e);
        auto* mr = reg.try_get<MeshRendererComponent>(e);
        if (!fc || fc->Broken || !mr || !mr->Geometry) return out;
        const auto t0 = std::chrono::steady_clock::now();
        const Renderable* g = mr->Geometry.get();
        const std::string name = reg.get<TagComponent>(e).Tag;

        // The geometry in the entity's space, by part when its parts have materials of their own
        const bool split = (mr->UseModelMaterials || !mr->Materials.empty()) && g->SubmeshCount() > 1;
        FractureSource src;
        src.Parts = split ? g->SubmeshCount() : 1;
        for (uint32_t part = 0; part < src.Parts; part++) {
            const size_t before = src.Indices.size();
            if (!g->GetPartVertices(split ? (int32_t)part : -1, src.Vertices, src.Indices)) {
                ENGINE_WARN("fracture: '{}' can't break: its geometry has no vertices to cut (skinned?)", name);
                fc->Broken = true;   // don't ask again
                return out;
            }
            for (size_t k = before; k + 2 < src.Indices.size(); k += 3) src.PartOf.push_back(part);
        }
        const glm::mat4 lo = mr->LocalOffset;
        const glm::mat3 nm = glm::transpose(glm::inverse(glm::mat3(lo)));
        for (Vertex& v : src.Vertices) {
            v.Position = glm::vec3(lo * glm::vec4(v.Position, 1.0f));
            const glm::vec3 n = nm * v.Normal;
            if (glm::dot(n, n) > 1e-12f) v.Normal = glm::normalize(n);
        }

        const glm::mat4 world = scene.GetWorldMatrix(e);
        glm::vec3 wp, ws;
        glm::quat wq;
        Scene::Decompose(world, wp, wq, ws);
        FractureOptions opt;
        opt.Pieces = fc->Pieces;
        opt.Seed = fc->Seed;
        opt.Concentrate = fc->Concentrate;
        opt.Focus = glm::vec3(glm::inverse(world) * glm::vec4(point, 1.0f));
        opt.InnerUVScale = fc->InnerScale * (std::abs(ws.x) + std::abs(ws.y) + std::abs(ws.z)) / 3.0f;
        std::vector<FracturePiece> pieces = FractureGeometry(src, opt);
        if (pieces.empty()) return out;

        // Materials: the source's slots, then the cut faces' (InnerMaterial, else the first part's)
        std::vector<MaterialSlot> slots = mr->Materials;
        slots.resize(src.Parts);
        MaterialSlot inner = slots[0];
        if (!fc->InnerMaterial.empty()) {
            inner.Path = fc->InnerMaterial;
            inner.Asset = Resources.LoadMaterial ? Resources.LoadMaterial(fc->InnerMaterial) : nullptr;
        }
        slots.push_back(inner);
        bool anySlot = false;
        for (const MaterialSlot& s : slots) anySlot = anySlot || !s.Path.empty() || s.Asset;
        std::vector<Material> modelMats;
        if (mr->UseModelMaterials) {
            for (uint32_t part = 0; part < src.Parts; part++) {
                const Material* m = g->GetSubmeshMaterial(part);
                modelMats.push_back(m ? *m : Material{});
            }
            modelMats.push_back(modelMats[0]);
        }

        // Mass and motion
        const auto* rb = reg.try_get<RigidBodyComponent>(e);
        const bool dynamic = rb && rb->Type == BodyType::Dynamic && !rb->IsTrigger;
        const float volScale = std::abs(ws.x * ws.y * ws.z);
        double volume = 0.0;
        for (const FracturePiece& p : pieces) volume += p.Volume;
        const float totalVolume = (float)volume * volScale;
        const float totalMass = std::max(dynamic ? rb->Mass : fc->Density * totalVolume, 0.01f);
        const glm::vec3 baseVel = dynamic && Physics ? Physics->GetLinearVelocity(e) : glm::vec3(0.0f);
        glm::vec3 bmn, bmx;
        g->GetLocalBounds(bmn, bmx);
        const float reach = std::max(0.5f * glm::length((bmx - bmn) * glm::abs(ws)), 0.05f);

        const FractureComponent settings = *fc;
        fc->Broken = true;
        for (size_t i = 0; i < pieces.size(); i++) {
            const FracturePiece& piece = pieces[i];
            const glm::vec3 c = glm::vec3(world * glm::vec4(piece.Center, 1.0f));
            Entity p = scene.CreateEntity(name + " piece");
            p.Add<TransientComponent>();
            auto& t = p.Get<TransformComponent>();
            t.Position = c;
            t.Rotation = Scene::EulerFromQuat(wq);
            t.Scale = ws;

            auto& pm = p.Add<MeshRendererComponent>();
            pm.Geometry = MakePieceMesh(piece, mr->UseModelMaterials ? &modelMats : nullptr);
            if (anySlot) pm.Materials = slots;
            pm.UseModelMaterials = mr->UseModelMaterials;
            pm.Overrides = mr->Overrides;
            pm.Alpha = mr->Alpha;
            pm.Opacity = mr->Opacity;
            pm.AlphaCutoff = mr->AlphaCutoff;
            pm.CastShadows = mr->CastShadows;
            pm.DoubleSided = mr->DoubleSided || !piece.Closed;   // an open shell is seen from inside too

            auto& prb = p.Add<RigidBodyComponent>();
            prb.Type = BodyType::Dynamic;
            prb.Mass = std::max(totalMass * (float)(piece.Volume / std::max(volume, 1e-12)), 0.01f);
            if (rb) { prb.Friction = rb->Friction; prb.Restitution = rb->Restitution; prb.Buoyancy = rb->Buoyancy; }
            const glm::vec3 ext = (piece.Max - piece.Min) * glm::abs(ws);
            if (std::min({ ext.x, ext.y, ext.z }) < 0.02f * std::max({ ext.x, ext.y, ext.z })) {
                prb.Shape = ColliderShape::Box;          // flat (a cut sheet): a hull of points in a plane can't be built
                prb.Size = glm::max(piece.Max - piece.Min, glm::vec3(0.002f) / glm::max(glm::abs(ws), glm::vec3(1e-4f)));
                prb.Center = 0.5f * (piece.Max + piece.Min);
            }
            else prb.Shape = ColliderShape::ConvexHull;
            const glm::vec3 away = c - point;
            const float d = glm::length(away);
            const float falloff = std::clamp(1.0f - d / (2.0f * reach), 0.25f, 1.0f);
            const glm::vec3 dir = d > 1e-4f ? away / d : glm::vec3(0.0f, 1.0f, 0.0f);
            prb.InitialVelocity = baseVel + dir * settings.Spread * falloff + impulse / totalMass * falloff;

            if (settings.Depth > 1) {                    // pieces that break again
                FractureComponent child = settings;
                child.Depth = settings.Depth - 1;
                child.Pieces = std::max(2, settings.Pieces / 2);
                child.Seed = settings.Seed * 31u + (uint32_t)i + 1u;
                child.Broken = false;
                child.Armed = 0.3f;
                child.Sound.clear();
                p.Add<FractureComponent>(child);
            }
            if (settings.PieceLifetime > 0.0f)            // staggered a little, so they don't all go at once
                FracturePieces.push_back({ p.GetHandle(), 0.0f, settings.PieceLifetime * (1.0f + 0.25f * (float)((i * 7) % 8) / 8.0f), std::max(settings.FadeTime, 0.0f) });
            out.push_back(p.GetHandle());
        }

        if (settings.Dust) {
            Entity s = scene.CreateEntity("Break dust");
            s.Get<TransformComponent>().Position = point;
            auto& pe = s.Add<ParticleEmitterComponent>();
            ApplyParticlePreset(pe, "Dust");
            pe.Emitting = false;
            pe.Burst = (int)std::clamp(10.0f + 4.0f * (float)pieces.size() * std::cbrt(std::max(totalVolume, 0.001f)), 10.0f, 120.0f);
            pe.DestroyWhenDone = true;
            s.Add<TransientComponent>();
        }
        if (!settings.Sound.empty() && Audio)
            Audio->PlayAt(settings.Sound, point, std::clamp(0.4f + glm::length(impulse) / std::max(settings.Strength * 4.0f, 1.0f), 0.4f, 1.0f), 1.0f, AudioBus::SFX);

        FractureBroken++;
        FracturePiecesMade += out.size();
        FractureLastMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();

        // on_break(self, point, impulse) on it, "fractured" { entity, pieces, point, impulse } to everyone
        if (Lua) {
            if (auto it = Instances.find(e); it != Instances.end() && it->second.Enabled) {
                sol::protected_function fn = it->second.Env["on_break"];
                if (fn.valid()) Check(fn(it->second.Self, point, impulse), it->second, "on_break");
            }
            if (Events.size() < 1024) {
                sol::table d = Lua->create_table();
                d["entity"] = MakeEntity(e);
                d["name"] = name;
                sol::table list = Lua->create_table();
                for (size_t i = 0; i < out.size(); i++) list[i + 1] = MakeEntity(out[i]);
                d["pieces"] = list;
                d["point"] = point;
                d["impulse"] = glm::length(impulse);
                Events.push_back({ "fractured", d });
            }
        }
        PendingDestroy.push_back(e);
        return out;
    }

    // Breakables hit hard enough this step break (each once; the strongest impact wins)
    void ScriptEngine::Impl::HandleImpacts(Scene& scene) {
        if (!Physics) return;
        auto& reg = scene.Registry();
        struct Hit { glm::vec3 Point, Impulse; float Size = 0.0f; };
        std::vector<std::pair<entt::entity, Hit>> hits;
        auto note = [&](entt::entity e, const glm::vec3& p, const glm::vec3& imp, float size) {
            if (!reg.valid(e)) return;
            const auto* fc = reg.try_get<FractureComponent>(e);
            if (!fc || !fc->Enabled || fc->Broken || fc->Armed > 0.0f || fc->Strength <= 0.0f || size < fc->Strength) return;
            for (auto& [h, hit] : hits) if (h == e) { if (size > hit.Size) hit = { p, imp, size }; return; }
            hits.push_back({ e, { p, imp, size } });
        };
        for (const ImpactEvent& ev : Physics->Impacts()) {
            note(ev.A, ev.Point, -ev.Normal * ev.Impulse, ev.Impulse);   // the normal points A -> B: A is pushed back
            note(ev.B, ev.Point, ev.Normal * ev.Impulse, ev.Impulse);
        }
        for (auto& [e, hit] : hits) Shatter(scene, e, hit.Point, hit.Impulse);
    }

    // Pieces age and fade out; fresh breakables arm
    void ScriptEngine::Impl::UpdateFracture(Scene& scene, float dt) {
        auto& reg = scene.Registry();
        for (auto [e, fc] : reg.view<FractureComponent>().each())
            if (fc.Armed > 0.0f) fc.Armed = std::max(0.0f, fc.Armed - dt);
        for (size_t i = 0; i < FracturePieces.size();) {
            FracturePieceLife& l = FracturePieces[i];
            auto* mr = reg.valid(l.E) ? reg.try_get<MeshRendererComponent>(l.E) : nullptr;
            if (!mr) { FracturePieces.erase(FracturePieces.begin() + i); continue; }
            l.Age += dt;
            if (l.Age >= l.Life) {
                const float k = l.Fade > 0.0f ? 1.0f - (l.Age - l.Life) / l.Fade : 0.0f;
                if (k <= 0.0f) {
                    PendingDestroy.push_back(l.E);
                    FracturePieces.erase(FracturePieces.begin() + i);
                    continue;
                }
                mr->Opacity = std::min(mr->Opacity, k);
                if (mr->Alpha == AlphaMode::Opaque) mr->Alpha = AlphaMode::Blend;
            }
            i++;
        }
    }

    std::vector<entt::entity> ScriptEngine::Shatter(Scene& scene, entt::entity e, const glm::vec3& point, const glm::vec3& impulse) {
        m_Impl->ActiveScene = &scene;
        return m_Impl->Shatter(scene, e, point, impulse);
    }

    void ScriptEngine::Impl::BindFractureApi() {
        sol::state& lua = *Lua;
        auto scene = [this]() -> Scene& {
            if (!ActiveScene) throw std::runtime_error("fracture: no scene");
            return *ActiveScene;
        };
        auto comp = [](const FractureRef& f) -> FractureComponent& { return f.E.Get<FractureComponent>(); };
        auto pieceList = [this](const std::vector<entt::entity>& v) {
            sol::table t = Lua->create_table();
            for (size_t i = 0; i < v.size(); i++) t[i + 1] = MakeEntity(v[i]);
            return t;
        };
        // where to break when no point is given: the middle of its bounds
        auto middle = [](const ScriptEntity& e) {
            const glm::mat4 w = e.Owner->GetWorldMatrix(e.Handle);
            glm::vec3 mn(-0.5f), mx(0.5f);
            if (const auto* mr = e.Owner->Registry().try_get<MeshRendererComponent>(e.Handle); mr && mr->Geometry) {
                mr->Geometry->GetLocalBounds(mn, mx);
                return glm::vec3(w * mr->LocalOffset * glm::vec4(0.5f * (mn + mx), 1.0f));
            }
            return glm::vec3(w[3]);
        };
        auto shatter = [this, scene, pieceList, middle](const ScriptEntity& e, sol::optional<glm::vec3> point, sol::optional<glm::vec3> impulse) {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            if (!e.Has<FractureComponent>()) throw std::runtime_error("shatter: the entity has no fracture (add_fracture)");
            return pieceList(Shatter(scene(), e.Handle, point.value_or(middle(e)), impulse.value_or(glm::vec3(0.0f))));
        };

        lua.new_usertype<FractureRef>("Fracture", sol::no_constructor,
            "enabled", sol::property([comp](const FractureRef& f) { return comp(f).Enabled; }, [comp](const FractureRef& f, bool v) { comp(f).Enabled = v; }),
            "pieces", sol::property([comp](const FractureRef& f) { return comp(f).Pieces; }, [comp](const FractureRef& f, int v) { comp(f).Pieces = std::clamp(v, 2, 64); }),
            "seed", sol::property([comp](const FractureRef& f) { return comp(f).Seed; }, [comp](const FractureRef& f, uint32_t v) { comp(f).Seed = v; }),
            // N*s: impacts at least this strong break it (0 = only scripts)
            "strength", sol::property([comp](const FractureRef& f) { return comp(f).Strength; }, [comp](const FractureRef& f, float v) { comp(f).Strength = std::max(v, 0.0f); }),
            "concentrate", sol::property([comp](const FractureRef& f) { return comp(f).Concentrate; }, [comp](const FractureRef& f, float v) { comp(f).Concentrate = std::clamp(v, 0.0f, 1.0f); }),
            "spread", sol::property([comp](const FractureRef& f) { return comp(f).Spread; }, [comp](const FractureRef& f, float v) { comp(f).Spread = std::max(v, 0.0f); }),
            "density", sol::property([comp](const FractureRef& f) { return comp(f).Density; }, [comp](const FractureRef& f, float v) { comp(f).Density = std::max(v, 1.0f); }),
            "piece_lifetime", sol::property([comp](const FractureRef& f) { return comp(f).PieceLifetime; }, [comp](const FractureRef& f, float v) { comp(f).PieceLifetime = std::max(v, 0.0f); }),
            "fade_time", sol::property([comp](const FractureRef& f) { return comp(f).FadeTime; }, [comp](const FractureRef& f, float v) { comp(f).FadeTime = std::max(v, 0.0f); }),
            "depth", sol::property([comp](const FractureRef& f) { return comp(f).Depth; }, [comp](const FractureRef& f, int v) { comp(f).Depth = std::clamp(v, 1, 3); }),
            "inner_material", sol::property([comp](const FractureRef& f) { return comp(f).InnerMaterial; }, [comp](const FractureRef& f, const std::string& v) { comp(f).InnerMaterial = v; }),
            "inner_scale", sol::property([comp](const FractureRef& f) { return comp(f).InnerScale; }, [comp](const FractureRef& f, float v) { comp(f).InnerScale = std::max(v, 0.01f); }),
            "sound", sol::property([comp](const FractureRef& f) { return comp(f).Sound; }, [comp](const FractureRef& f, const std::string& v) { comp(f).Sound = v; }),
            "dust", sol::property([comp](const FractureRef& f) { return comp(f).Dust; }, [comp](const FractureRef& f, bool v) { comp(f).Dust = v; }),
            "broken", sol::readonly_property([comp](const FractureRef& f) { return comp(f).Broken; }),
            // f:shatter([point [, impulse]]) -> the pieces (empty: it can't break)
            "shatter", [shatter](const FractureRef& f, sol::optional<glm::vec3> point, sol::optional<glm::vec3> impulse) { return shatter(f.E, point, impulse); });

        sol::usertype<ScriptEntity> ent = lua["Entity"];
        ent["fracture"] = sol::readonly_property([](const ScriptEntity& e) -> sol::optional<FractureRef> {
            if (e.Has<FractureComponent>()) return FractureRef{ e };
            return sol::nullopt;
        });
        // e:add_fracture{ pieces, seed, strength, concentrate, spread, density, piece_lifetime, fade_time, depth,
        // inner_material, inner_scale, sound, dust, enabled }
        ent["add_fracture"] = [](const ScriptEntity& e, sol::optional<sol::table> opts) {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            FractureComponent f;
            if (opts) {
                static const char* known[] = { "pieces", "seed", "strength", "concentrate", "spread", "density", "piece_lifetime",
                    "fade_time", "depth", "inner_material", "inner_scale", "sound", "dust", "enabled" };
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : std::string("?");
                    if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return key == n; }) == std::end(known))
                        throw std::runtime_error("add_fracture: unknown key '" + key + "'");
                }
                const sol::table& o = *opts;
                f.Pieces = std::clamp(o.get<sol::optional<int>>("pieces").value_or(f.Pieces), 2, 64);
                f.Seed = o.get<sol::optional<uint32_t>>("seed").value_or(f.Seed);
                f.Strength = std::max(o.get<sol::optional<float>>("strength").value_or(f.Strength), 0.0f);
                f.Concentrate = std::clamp(o.get<sol::optional<float>>("concentrate").value_or(f.Concentrate), 0.0f, 1.0f);
                f.Spread = std::max(o.get<sol::optional<float>>("spread").value_or(f.Spread), 0.0f);
                f.Density = std::max(o.get<sol::optional<float>>("density").value_or(f.Density), 1.0f);
                f.PieceLifetime = std::max(o.get<sol::optional<float>>("piece_lifetime").value_or(f.PieceLifetime), 0.0f);
                f.FadeTime = std::max(o.get<sol::optional<float>>("fade_time").value_or(f.FadeTime), 0.0f);
                f.Depth = std::clamp(o.get<sol::optional<int>>("depth").value_or(f.Depth), 1, 3);
                f.InnerMaterial = o.get<sol::optional<std::string>>("inner_material").value_or("");
                f.InnerScale = std::max(o.get<sol::optional<float>>("inner_scale").value_or(f.InnerScale), 0.01f);
                f.Sound = o.get<sol::optional<std::string>>("sound").value_or("");
                f.Dust = o.get<sol::optional<bool>>("dust").value_or(true);
                f.Enabled = o.get<sol::optional<bool>>("enabled").value_or(true);
            }
            e.Owner->Registry().emplace_or_replace<FractureComponent>(e.Handle, f);
            return FractureRef{ e };
        };

        sol::table fracture = lua.create_named_table("fracture");
        // fracture.shatter(e [, point [, impulse]]) -> the pieces
        fracture.set_function("shatter", [shatter](const ScriptEntity& e, sol::optional<glm::vec3> point, sol::optional<glm::vec3> impulse) {
            return shatter(e, point, impulse);
        });
        // fracture.explode(pos, radius, impulse [, { push = true }]) -> how many broke: every breakable within radius
        // that takes at least its strength (impulse x (1 - distance / radius)) breaks from pos; with push, dynamic bodies
        // in reach are pushed away too
        fracture.set_function("explode", [this, scene, middle](const glm::vec3& pos, float radius, float impulse, sol::optional<sol::table> opts) {
            if (radius <= 0.0f) throw std::runtime_error("fracture.explode: radius must be more than 0");
            bool push = true;
            if (opts) {
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                    if (key != "push") throw std::runtime_error("fracture.explode: unknown key '" + key + "'");
                }
                push = opts->get<sol::optional<bool>>("push").value_or(true);
            }
            Scene& sc = scene();
            auto& reg = sc.Registry();
            std::vector<std::pair<entt::entity, float>> targets;
            for (auto [e, fc] : reg.view<FractureComponent>().each()) {
                if (!fc.Enabled || fc.Broken) continue;
                const glm::vec3 c = middle(ScriptEntity{ e, &sc });
                const float d = glm::distance(c, pos);
                if (d >= radius) continue;
                const float got = impulse * (1.0f - d / radius);
                if (got >= fc.Strength && fc.Strength >= 0.0f) targets.push_back({ e, got });
            }
            int broken = 0;
            for (auto& [e, got] : targets) {
                const glm::vec3 c = middle(ScriptEntity{ e, &sc });
                const glm::vec3 dir = glm::length(c - pos) > 1e-4f ? glm::normalize(c - pos) : glm::vec3(0, 1, 0);
                if (!Shatter(sc, e, pos, dir * got).empty()) broken++;
            }
            if (push && Physics)
                for (auto [e, rb] : reg.view<RigidBodyComponent>().each()) {
                    if (rb.Type != BodyType::Dynamic || rb.IsTrigger || !Physics->HasBody(e)) continue;
                    if (const auto* fc = reg.try_get<FractureComponent>(e); fc && fc->Broken) continue;
                    const glm::vec3 c = glm::vec3(sc.GetWorldMatrix(e)[3]);
                    const float d = glm::distance(c, pos);
                    if (d >= radius) continue;
                    const glm::vec3 dir = d > 1e-4f ? (c - pos) / d : glm::vec3(0, 1, 0);
                    Physics->AddImpulse(e, dir * impulse * (1.0f - d / radius));
                }
            return broken;
        });
        // fracture.pieces() -> the pieces still there that will fade
        fracture.set_function("pieces", [this, scene, pieceList]() {
            std::vector<entt::entity> v;
            for (const auto& l : FracturePieces) if (scene().Registry().valid(l.E)) v.push_back(l.E);
            return pieceList(v);
        });
        // fracture.clear(): every fading piece goes now
        fracture.set_function("clear", [this]() {
            for (const auto& l : FracturePieces) PendingDestroy.push_back(l.E);
            FracturePieces.clear();
        });
        // fracture.stats() -> { broken, pieces, live, last_ms }
        fracture.set_function("stats", [this]() {
            sol::table t = Lua->create_table();
            t["broken"] = FractureBroken;
            t["pieces"] = FracturePiecesMade;
            t["live"] = FracturePieces.size();
            t["last_ms"] = FractureLastMs;
            return t;
        });
        // fracture.geometry(e [, { pieces, seed, point, concentrate }]) -> what breaking it would give, without breaking:
        // { count, volume (the pieces' together, world m3), closed (every piece capped), pieces = { { volume, center,
        // triangles, inner_triangles, closed } } }
        fracture.set_function("geometry", [this, scene](const ScriptEntity& e, sol::optional<sol::table> opts) {
            if (!e.Valid()) throw std::runtime_error("entity no longer exists");
            const auto* mr = e.Owner->Registry().try_get<MeshRendererComponent>(e.Handle);
            if (!mr || !mr->Geometry) throw std::runtime_error("fracture.geometry: the entity has no mesh");
            const auto* fc = e.Owner->Registry().try_get<FractureComponent>(e.Handle);
            FractureOptions opt;
            if (fc) { opt.Pieces = fc->Pieces; opt.Seed = fc->Seed; opt.Concentrate = fc->Concentrate; }
            const glm::mat4 world = e.Owner->GetWorldMatrix(e.Handle);
            if (opts) {
                for (auto& [k, v] : *opts) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                    if (key != "pieces" && key != "seed" && key != "point" && key != "concentrate")
                        throw std::runtime_error("fracture.geometry: unknown key '" + key + "'");
                }
                opt.Pieces = std::clamp(opts->get<sol::optional<int>>("pieces").value_or(opt.Pieces), 2, 64);
                opt.Seed = opts->get<sol::optional<uint32_t>>("seed").value_or(opt.Seed);
                opt.Concentrate = std::clamp(opts->get<sol::optional<float>>("concentrate").value_or(opt.Concentrate), 0.0f, 1.0f);
                if (auto p = opts->get<sol::optional<glm::vec3>>("point")) opt.Focus = glm::vec3(glm::inverse(world) * glm::vec4(*p, 1.0f));
            }
            FractureSource src;
            if (!mr->Geometry->GetPartVertices(-1, src.Vertices, src.Indices)) throw std::runtime_error("fracture.geometry: no vertices to cut");
            for (Vertex& v : src.Vertices) v.Position = glm::vec3(mr->LocalOffset * glm::vec4(v.Position, 1.0f));
            src.PartOf.assign(src.Indices.size() / 3, 0);
            const auto pieces = FractureGeometry(src, opt);
            glm::vec3 wp, ws;
            glm::quat wq;
            Scene::Decompose(world, wp, wq, ws);
            const float volScale = std::abs(ws.x * ws.y * ws.z);
            sol::table t = Lua->create_table(), list = Lua->create_table();
            double total = 0.0;
            bool closed = true;
            for (size_t i = 0; i < pieces.size(); i++) {
                const auto& p = pieces[i];
                sol::table pt = Lua->create_table();
                pt["volume"] = p.Volume * volScale;
                pt["center"] = glm::vec3(world * glm::vec4(p.Center, 1.0f));
                pt["triangles"] = p.Vertices.size() / 3;
                pt["inner_triangles"] = p.PartIndices.back().size() / 3;
                pt["closed"] = p.Closed;
                list[i + 1] = pt;
                total += p.Volume * volScale;
                closed = closed && p.Closed;
            }
            t["count"] = pieces.size();
            t["volume"] = total;
            t["closed"] = closed;
            t["pieces"] = list;
            return t;
        });
    }

} // namespace Engine
