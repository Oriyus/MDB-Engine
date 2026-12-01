#include "Scene/Ragdoll.h"
#include "Scene/Scene.h"
#include "Renderer/Model.h"

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace Engine {

    const char* RagdollShapeName(RagdollShape s) {
        switch (s) {
            case RagdollShape::Box: return "box";
            case RagdollShape::Sphere: return "sphere";
            default: return "capsule";
        }
    }

    bool RagdollShapeFromName(const std::string& name, RagdollShape& out) {
        if (name == "capsule") { out = RagdollShape::Capsule; return true; }
        if (name == "box") { out = RagdollShape::Box; return true; }
        if (name == "sphere") { out = RagdollShape::Sphere; return true; }
        return false;
    }

    namespace {
        glm::vec3 Normalized(const glm::vec3& v, const glm::vec3& fallback) {
            const float l = glm::length(v);
            return l > 1e-6f ? v / l : fallback;
        }
    }

    void RagdollBodies(const Model& model, const std::vector<glm::mat4>& globals, const glm::mat4& modelToWorld,
                       float worldScale, const RagdollComponent& rc, std::vector<RagdollBodyDesc>& out) {
        out.clear();
        const int N = model.NodeCount();
        if (N == 0 || (int)globals.size() < N) return;

        // The parts that name a bone (each bone once), parents first: node order is parents first
        std::vector<std::pair<int, int>> parts;           // (node, part)
        for (int i = 0; i < (int)rc.Parts.size(); i++) {
            const int n = model.FindNode(rc.Parts[i].Bone);
            if (n < 0) continue;
            bool dup = false;
            for (auto& p : parts) if (p.first == n) dup = true;
            if (!dup) parts.emplace_back(n, i);
        }
        if (parts.empty()) return;
        std::sort(parts.begin(), parts.end());

        std::vector<int> descOfNode(N, -1);
        for (int k = 0; k < (int)parts.size(); k++) descOfNode[parts[k].first] = k;
        out.resize(parts.size());
        std::vector<std::vector<int>> kids(parts.size());
        for (int k = 0; k < (int)parts.size(); k++) {
            RagdollBodyDesc& d = out[k];
            d.Node = parts[k].first;
            d.Part = parts[k].second;
            int a = model.NodeParent(d.Node);
            while (a >= 0 && descOfNode[a] < 0) a = model.NodeParent(a);
            d.Parent = k == 0 ? -1 : (a >= 0 ? descOfNode[a] : 0);
            if (d.Parent >= 0) kids[d.Parent].push_back(k);
            d.BoneWorld = modelToWorld * globals[d.Node];
            d.Joint = glm::vec3(d.BoneWorld[3]);
        }
        // How many parts hang below each (the root's body runs towards its biggest branch: the spine, not a leg)
        std::vector<int> below(parts.size(), 1);
        for (int k = (int)parts.size() - 1; k > 0; k--) below[out[k].Parent] += below[k];

        static thread_local std::vector<uint8_t> mask;
        float shareSum = 0.0f;
        for (int k = 0; k < (int)parts.size(); k++) {
            RagdollBodyDesc& d = out[k];
            const RagdollPart& p = rc.Parts[d.Part];
            const glm::vec3 boneY = Normalized(glm::mat3(d.BoneWorld)[1], glm::vec3(0, 1, 0));
            const glm::vec3 inDir = d.Parent >= 0 ? Normalized(d.Joint - out[d.Parent].Joint, boneY) : boneY;

            glm::vec3 end = d.Joint;
            if (kids[k].size() == 1) {
                end = out[kids[k][0]].Joint;
            }
            else if (kids[k].size() > 1) {
                int best = -1;
                float bestScore = -FLT_MAX;
                for (int c : kids[k]) {
                    const glm::vec3 to = out[c].Joint - d.Joint;
                    // The root: the branch holding the most parts (ties: the farther); others: the one that carries on
                    // the line from the parent (a chest's head rather than its arms)
                    const float score = d.Parent < 0 ? below[c] * 1000.0f + glm::length(to)
                                                     : glm::dot(Normalized(to, glm::vec3(0.0f)), inDir);
                    if (score > bestScore) { bestScore = score; best = c; }
                }
                end = out[best].Joint;
            }
            else {
                // A last part (a hand, a head, a foot): to the farthest node below its bone
                model.SubtreeMask(d.Node, mask);
                float far2 = 0.0f;
                for (int n = d.Node + 1; n < N; n++) {
                    if (!mask[n]) continue;
                    const glm::vec3 q = glm::vec3(modelToWorld * globals[n][3]);
                    const float l2 = glm::dot(q - d.Joint, q - d.Joint);
                    if (l2 > far2) { far2 = l2; end = q; }
                }
            }
            const float radius = std::max(0.005f, p.Radius * worldScale);
            if (glm::length(end - d.Joint) < 1e-4f) end = d.Joint + inDir * std::max(radius * 2.0f, 0.05f);
            if (p.Length > 0.0f) end = d.Joint + Normalized(end - d.Joint, inDir) * (p.Length * worldScale);

            const float len = glm::length(end - d.Joint);
            const glm::vec3 y = (end - d.Joint) / len;
            glm::vec3 x = glm::mat3(d.BoneWorld)[0];
            x -= y * glm::dot(x, y);
            if (glm::length(x) < 1e-4f) { x = glm::mat3(d.BoneWorld)[2]; x -= y * glm::dot(x, y); }
            if (glm::length(x) < 1e-4f) x = std::abs(y.y) < 0.9f ? glm::cross(glm::vec3(0, 1, 0), y) : glm::cross(glm::vec3(1, 0, 0), y);
            x = glm::normalize(x);
            const glm::vec3 z = glm::cross(x, y);

            d.End = end;
            d.Rotation = glm::normalize(glm::quat_cast(glm::mat3(x, y, z)));
            d.Center = (d.Joint + end) * 0.5f;
            d.HalfLength = len * 0.5f;
            d.Radius = radius;
            d.Shape = p.Shape;
            shareSum += std::max(p.Mass, 0.0f);
        }
        for (auto& d : out) {
            const float share = shareSum > 0.0f ? std::max(rc.Parts[d.Part].Mass, 0.0f) / shareSum : 1.0f / out.size();
            d.Mass = std::max(0.05f, rc.Mass * share);
        }
    }

    int FitRagdoll(const Model& model, const glm::mat4& localOffset, RagdollComponent& rc) {
        const int N = model.NodeCount();
        if (!model.IsSkinned() || N == 0) return 0;
        std::vector<Model::NodePose> pose;
        std::vector<glm::mat4> G;
        model.SamplePose(-1, 0.0f, pose);
        model.PoseToGlobals(pose, G);

        std::vector<glm::vec3> P(N);
        std::vector<uint8_t> isBone(N), hasBone(N);
        for (int n = 0; n < N; n++) {
            P[n] = glm::vec3(localOffset * G[n][3]);
            isBone[n] = model.IsBoneNode(n);
            hasBone[n] = isBone[n];
        }
        for (int n = N - 1; n > 0; n--) { const int p = model.NodeParent(n); if (p >= 0 && hasBone[n]) hasBone[p] = 1; }
        std::vector<std::vector<int>> children(N);
        for (int n = 0; n < N; n++) { const int p = model.NodeParent(n); if (p >= 0 && hasBone[n]) children[p].push_back(n); }

        glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
        for (int n = 0; n < N; n++) if (isBone[n]) { mn = glm::min(mn, P[n]); mx = glm::max(mx, P[n]); }
        const float H = glm::length(mx - mn);
        if (!(H > 1e-4f)) return 0;

        // How far each node's subtree reaches from it
        std::vector<float> reach(N, 0.0f);
        for (int n = 0; n < N; n++) {
            for (int a = model.NodeParent(n); a >= 0; a = model.NodeParent(a))
                if (hasBone[n]) reach[a] = std::max(reach[a], glm::length(P[n] - P[a]));
        }

        float minLen = 0.06f * H;
        std::vector<int> chosen;
        int root = 0;
        for (int attempt = 0; attempt < 6; attempt++) {
            // A child that leads somewhere (not a finger, an eye or an end marker)
            auto significant = [&](int c, int from) { return reach[c] >= minLen * 0.5f || glm::length(P[c] - P[from]) >= minLen * 0.5f; };
            auto branches = [&](int n) {
                int s = 0;
                for (int c : children[n]) if (significant(c, n)) s++;
                return s;
            };
            // The root: from the top, down the single line until the skeleton branches (the pelvis)
            root = 0;
            while (!hasBone[root] && root + 1 < N) root++;
            for (;;) {
                int only = -1, count = 0;
                for (int c : children[root]) if (significant(c, root)) { only = c; count++; }
                if (count != 1) break;
                root = only;
            }
            std::vector<uint8_t> inRoot;
            model.SubtreeMask(root, inRoot);
            chosen.assign(1, root);
            for (int n = root + 1; n < N; n++) {
                if (!inRoot[n] || !hasBone[n]) continue;
                float seg = 0.0f;
                for (int c : children[n]) seg = std::max(seg, glm::length(P[c] - P[n]));
                const bool branching = branches(n) >= 2;
                if (!branching && seg < minLen) continue;
                int a = model.NodeParent(n);                 // the part above
                while (a >= 0 && std::find(chosen.begin(), chosen.end(), a) == chosen.end()) a = model.NodeParent(a);
                if (!branching && a >= 0 && glm::length(P[n] - P[a]) < 0.25f * minLen) continue;   // twist bones, helpers
                chosen.push_back(n);
            }
            if (chosen.size() <= 24) break;
            minLen *= 1.3f;                                  // too many: only the longer segments
        }

        const std::vector<std::string> names = model.NodeNames();
        RagdollComponent fit = rc;
        fit.Parts.clear();
        for (int n : chosen) {
            RagdollPart p;
            p.Bone = names[n];
            int branchesN = 0;
            for (int c : children[n]) if (reach[c] >= minLen * 0.5f || glm::length(P[c] - P[n]) >= minLen * 0.5f) branchesN++;
            if (n != root && branchesN >= 2) { p.SwingLimit = 20.0f; p.TwistMin = -15.0f; p.TwistMax = 15.0f; }   // a chest
            fit.Parts.push_back(p);
        }
        fit.Mass = 1.0f;

        // Radii from the skinned vertices each part moves (the median distance from its body's axis)
        std::vector<RagdollBodyDesc> bodies;
        RagdollBodies(model, G, localOffset, 1.0f, fit, bodies);
        if (bodies.empty()) return 0;
        std::vector<int> descOfNode(N, -1);
        for (int k = 0; k < (int)bodies.size(); k++) descOfNode[bodies[k].Node] = k;
        std::vector<std::vector<float>> dist(bodies.size());
        for (const auto& s : model.SkinSamples()) {
            int a = s.Node;
            while (a >= 0 && descOfNode[a] < 0) a = model.NodeParent(a);
            const int k = a >= 0 ? descOfNode[a] : 0;
            const glm::vec3 q = glm::vec3(localOffset * glm::vec4(s.Position, 1.0f));
            const glm::vec3 j = bodies[k].Joint, e = bodies[k].End, je = e - j;
            const float t = glm::clamp(glm::dot(q - j, je) / std::max(glm::dot(je, je), 1e-12f), 0.0f, 1.0f);
            dist[k].push_back(glm::length(q - (j + je * t)));
        }
        float volume = 0.0f;
        for (int k = 0; k < (int)bodies.size(); k++) {
            RagdollPart& p = fit.Parts[bodies[k].Part];
            const float len = bodies[k].HalfLength * 2.0f;
            float r = 0.2f * len;
            if (!dist[k].empty()) {
                auto mid = dist[k].begin() + dist[k].size() / 2;
                std::nth_element(dist[k].begin(), mid, dist[k].end());
                r = *mid;
            }
            r = glm::clamp(r, 0.012f * H, 0.2f * H);
            p.Radius = r;
            const float v = 3.14159265f * r * r * std::max(len - 2.0f * r, 0.0f) + 4.18879f * r * r * r;
            p.Mass = std::max(v, 1e-6f);                     // a share: by volume
            volume += v;
        }
        // Normalise the shares to sum to 1 (tidier numbers in the Inspector); mass as half water: the capsules overlap
        // at the joints and round the mesh off generously
        for (auto& p : fit.Parts) p.Mass = std::round(p.Mass / volume * 1000.0f) / 1000.0f;
        fit.Mass = std::max(1.0f, std::round(volume * 500.0f));
        rc.Parts = std::move(fit.Parts);
        rc.Mass = fit.Mass;
        return (int)rc.Parts.size();
    }

    bool ApplyRagdollPose(const Model& model, const glm::mat4& worldToModel, const RagdollComponent& rc,
                          std::vector<glm::mat4>& globals) {
        const int N = model.NodeCount();
        const float w = std::clamp(rc.Weight, 0.0f, 1.0f);
        if (w <= 0.0f || (int)rc.AnimGlobals.size() < N || rc.PartWorld.empty() || rc.PartWorld.size() != rc.PartNodes.size())
            return false;
        static thread_local std::vector<int> partAt;
        static thread_local std::vector<uint8_t> moved;
        partAt.assign(N, -1);
        moved.assign(N, 0);
        for (int k = 0; k < (int)rc.PartNodes.size(); k++)
            if (rc.PartNodes[k] >= 0 && rc.PartNodes[k] < N) partAt[rc.PartNodes[k]] = k;
        globals.resize(N);
        for (int n = 0; n < N; n++) {
            const glm::mat4& anim = rc.AnimGlobals[n];
            const int p = model.NodeParent(n);
            if (partAt[n] >= 0) {
                glm::mat4 target = worldToModel * rc.PartWorld[partAt[n]];
                if (w < 1.0f) {                              // fading back to the animation
                    glm::vec3 ta, sa, tb, sb;
                    glm::quat ra, rb;
                    Scene::Decompose(anim, ta, ra, sa);
                    Scene::Decompose(target, tb, rb, sb);
                    target = glm::translate(glm::mat4(1.0f), glm::mix(ta, tb, w)) * glm::mat4_cast(glm::slerp(ra, rb, w))
                           * glm::scale(glm::mat4(1.0f), glm::mix(sa, sb, w));
                }
                globals[n] = target;
                moved[n] = 1;
            }
            else if (p >= 0 && moved[p]) {                   // below a part: its animated place relative to the parent
                globals[n] = globals[p] * glm::inverse(rc.AnimGlobals[p]) * anim;
                moved[n] = 1;
            }
            else {
                globals[n] = anim;
            }
        }
        return true;
    }

} // namespace Engine
