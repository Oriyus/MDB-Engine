#include "Animation/MotionMatching.h"
#include "Renderer/Model.h"
#include "Scene/Components.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>

namespace Engine {

    namespace {
        std::string Lower(std::string s) {
            for (char& c : s) c = (char)std::tolower((unsigned char)c);
            return s;
        }
        bool FootLike(const std::string& lower) {
            return lower.find("foot") != std::string::npos || lower.find("paw") != std::string::npos ||
                   lower.find("ankle") != std::string::npos || lower.find("hand") != std::string::npos;
        }
        glm::vec3 Level(glm::vec3 v) { v.y = 0.0f; return v; }
        // Turn a level vector by -yaw (yaw: the angle of the facing from +Z towards +X), so the facing becomes +Z
        glm::vec3 Unturn(const glm::vec3& v, float yaw) {
            const float c = std::cos(yaw), s = std::sin(yaw);
            return glm::vec3(v.x * c - v.z * s, v.y, v.x * s + v.z * c);
        }
        float YawOf(const glm::vec3& f) { return std::atan2(f.x, f.z); }
    }

    std::vector<int> AutoMotionBones(const Model& model) {
        std::vector<int> out;
        const auto names = model.NodeNames();
        for (int i = 0; i < (int)names.size(); i++) {
            const std::string n = Lower(names[i]);
            if (!FootLike(n)) continue;
            const int p = model.NodeParent(i);
            if (p >= 0 && FootLike(Lower(names[p]))) continue;      // only the topmost of a chain
            out.push_back(i);
        }
        for (int i = 0; i < (int)names.size(); i++) {
            const std::string n = Lower(names[i]);
            if (n.find("hip") != std::string::npos || n.find("pelvis") != std::string::npos) { out.push_back(i); break; }
        }
        return out;
    }

    int MotionDatabase::Nearest(const float* q, float& cost) const {
        int best = -1;
        float bestCost = FLT_MAX;
        const size_t n = Frames.size();
        for (size_t f = 0; f < n; f++) {
            const float* x = &Features[f * Dim];
            float c = 0.0f;
            for (int d = 0; d < Dim && c < bestCost; d++) { const float e = x[d] - q[d]; c += e * e; }
            if (c < bestCost) { bestCost = c; best = (int)f; }
        }
        cost = bestCost;
        return best;
    }

    float MotionDatabase::Cost(int frame, const float* q) const {
        if (frame < 0 || frame >= (int)Frames.size()) return FLT_MAX;
        const float* x = &Features[(size_t)frame * Dim];
        float c = 0.0f;
        for (int d = 0; d < Dim; d++) { const float e = x[d] - q[d]; c += e * e; }
        return c;
    }

    int MotionDatabase::FrameAt(int clip, float time) const {
        if (clip < 0 || clip >= (int)Clips.size() || Clips[clip].Count == 0) return -1;
        const ClipInfo& c = Clips[clip];
        int k = (int)std::lround(time * kFps) % c.Count;
        if (k < 0) k += c.Count;
        return c.First + k;
    }

    int MotionDatabase::ClipByName(const std::string& name) const {
        for (int i = 0; i < (int)Clips.size(); i++) if (Clips[i].Name == name) return i;
        return -1;
    }

    void MotionDatabase::NormaliseTrajectory(const float* raw, float* out) const {
        const int o = TrajectoryOffset();
        for (int d = 0; d < kFuture * 4; d++) out[o + d] = (raw[d] - Mean[o + d]) * Scale[o + d];
    }

    std::shared_ptr<const MotionDatabase> BuildMotionDatabase(const Model& model, const glm::mat4& localOffset,
        const MotionMatchingComponent& mm, std::string& error) {
        if (!model.IsSkinned()) { error = "the model has no skeleton"; return nullptr; }
        auto db = std::make_shared<MotionDatabase>();

        // Feature bones
        if (mm.Bones.empty()) db->Bones = AutoMotionBones(model);
        else
            for (const std::string& b : mm.Bones) {
                const int n = model.FindNode(b);
                if (n < 0) { error = "the model has no bone '" + b + "'"; return nullptr; }
                db->Bones.push_back(n);
            }
        if (db->Bones.empty()) { error = "no feature bones (none named like feet, paws or hips: name them)"; return nullptr; }
        const auto names = model.NodeNames();
        for (int b : db->Bones) db->BoneNames.push_back(names[b]);
        const int nb = (int)db->Bones.size();

        // Clips
        std::vector<std::string> clipNames = mm.Clips.empty() ? model.AnimationNames() : mm.Clips;
        for (const std::string& name : clipNames) {
            const int idx = model.FindAnimation(name);
            if (idx < 0) { error = "the model has no clip '" + name + "'"; return nullptr; }
            MotionDatabase::ClipInfo c;
            c.Name = name;
            c.Index = idx;
            c.Duration = model.AnimationDuration(idx);
            if (c.Duration <= 0.0f) continue;
            db->Clips.push_back(c);
        }
        if (db->Clips.empty()) { error = "no clips with any length"; return nullptr; }

        glm::vec3 bmn, bmx;
        model.GetLocalBounds(bmn, bmx);
        const float height = std::max(std::abs((glm::mat3(localOffset) * (bmx - bmn)).y), 0.05f);
        const float h = 1.0f / MotionDatabase::kFps;

        // Bone positions (entity space) of a clip at a time, and the root's global rotation
        std::vector<Model::NodePose> pose;
        std::vector<glm::mat4> globals;
        auto sample = [&](int clipIndex, float t, std::vector<glm::vec3>& pos, glm::mat4* root, int rootNode) {
            model.SamplePose(clipIndex, t, pose);
            model.PoseToGlobals(pose, globals);
            pos.resize(nb);
            for (int i = 0; i < nb; i++) pos[i] = glm::vec3(localOffset * globals[db->Bones[i]][3]);
            if (root && rootNode >= 0) *root = localOffset * globals[rootNode];
        };

        // Root motion or in place; in place clips' velocity from the planted feet (or given)
        const int hips = [&] { for (int i = 0; i < nb; i++) { const std::string n = Lower(db->BoneNames[i]); if (n.find("hip") != std::string::npos || n.find("pelvis") != std::string::npos) return i; } return -1; }();
        std::vector<int> rootNodes(db->Clips.size(), -1);
        for (size_t ci = 0; ci < db->Clips.size(); ci++) {
            auto& c = db->Clips[ci];
            const int rn = model.RootMotionNode(c.Index);
            if (rn >= 0) {
                const glm::mat3 toEntity = glm::mat3(localOffset * model.ParentRestGlobal(rn));
                const glm::vec3 travel = Level(toEntity * (model.SampleNodeTranslation(c.Index, rn, c.Duration) - model.SampleNodeTranslation(c.Index, rn, 0.0f)));
                if (glm::length(travel) > 0.25f * height) {
                    c.RootMotion = true;
                    c.Speed = glm::length(travel) / c.Duration;
                    rootNodes[ci] = rn;
                }
            }
            if (c.RootMotion) continue;
            bool given = false;
            for (const auto& [name, speed] : mm.ClipSpeeds) if (name == c.Name) { c.Speed = speed; given = true; }
            if (given) { c.Velocity = glm::vec3(0.0f, 0.0f, 1.0f) * c.Speed; continue; }   // turned to Forward below
            // The body's speed from the feet: while a foot is in the lowest quarter of its swing (on the ground, or about
            // to be) it sweeps back as fast as the body goes forward; its travel there over the time there. (Only the
            // samples within 1-2% of its lowest point were too few in a run, and the speeds came out in the wrong order.)
            const int n = std::max(1, (int)std::lround(c.Duration * MotionDatabase::kFps));
            std::vector<std::vector<glm::vec3>> pos(n + 1);
            for (int k = 0; k <= n; k++) sample(c.Index, std::min(k * h, c.Duration), pos[k], nullptr, -1);
            glm::vec3 travel(0.0f);
            float time = 0.0f;
            for (int b = 0; b < nb; b++) {
                if (b == hips) continue;
                float low = FLT_MAX, high = -FLT_MAX;
                for (int k = 0; k <= n; k++) { low = std::min(low, pos[k][b].y); high = std::max(high, pos[k][b].y); }
                const float limit = low + 0.25f * std::max(high - low, 0.0f);
                for (int k = 0; k < n; k++)
                    if (pos[k][b].y <= limit && pos[k + 1][b].y <= limit) {
                        travel -= Level(pos[k + 1][b] - pos[k][b]);
                        time += h;
                    }
            }
            c.Velocity = time > 0.0f ? travel / time : glm::vec3(0.0f);
            if (glm::length(c.Velocity) < 0.05f * height) c.Velocity = glm::vec3(0.0f);   // standing
            c.Speed = glm::length(c.Velocity);
        }
        // The way it walks: the fastest in-place clip's (else +Z); given speeds point that way
        float fastest = 0.0f;
        for (const auto& c : db->Clips)
            if (!c.RootMotion && c.Speed > fastest && glm::length(c.Velocity) > 0.0f) { fastest = c.Speed; db->Forward = glm::normalize(c.Velocity); }
        for (auto& c : db->Clips) {
            if (c.RootMotion) continue;
            bool given = false;
            for (const auto& [name, speed] : mm.ClipSpeeds) if (name == c.Name) given = true;
            if (given) c.Velocity = db->Forward * c.Speed;
        }
        const float baseYaw = YawOf(db->Forward);

        // The raw features of every frame
        db->Dim = nb * 6 + MotionDatabase::kFuture * 4;
        std::vector<float> raw;
        std::vector<glm::vec3> p0, p1;
        glm::mat4 r0(1.0f), r1(1.0f);
        for (size_t ci = 0; ci < db->Clips.size(); ci++) {
            auto& c = db->Clips[ci];
            const int rn = rootNodes[ci];
            c.First = (int)db->Frames.size();
            c.Count = std::max(1, (int)std::lround(c.Duration * MotionDatabase::kFps));
            // the character's place and facing at a time (root motion: the root's, laps carried on; in place: still)
            glm::vec3 lapTravel(0.0f);
            glm::mat4 rootStart(1.0f);
            if (rn >= 0) {
                std::vector<glm::vec3> tmp;
                glm::mat4 rEnd;
                sample(c.Index, 0.0f, tmp, &rootStart, rn);
                sample(c.Index, c.Duration, tmp, &rEnd, rn);
                lapTravel = Level(glm::vec3(rEnd[3]) - glm::vec3(rootStart[3]));
            }
            auto frameAt = [&](float t, glm::vec3& place, float& yaw) {
                if (rn < 0) { place = glm::vec3(0.0f); yaw = baseYaw; return; }
                const float laps = std::floor(t / c.Duration);
                std::vector<glm::vec3> tmp;
                glm::mat4 r;
                sample(c.Index, t - laps * c.Duration, tmp, &r, rn);
                place = Level(glm::vec3(r[3])) + laps * lapTravel;
                const glm::vec3 f = Level(glm::mat3(r) * glm::inverse(glm::mat3(rootStart)) * db->Forward);
                yaw = glm::length(f) > 1e-4f ? YawOf(f) : baseYaw;
            };
            for (int k = 0; k < c.Count; k++) {
                const float t = k * h;
                glm::vec3 place;
                float yaw;
                frameAt(t, place, yaw);
                sample(c.Index, t, p0, nullptr, -1);
                const float tn = t + h;
                sample(c.Index, std::fmod(tn, c.Duration), p1, nullptr, -1);
                glm::vec3 placeN;
                float yawN;
                frameAt(tn, placeN, yawN);
                if (rn >= 0 && tn >= c.Duration)                      // wrapped: carry the lap's travel
                    for (auto& p : p1) p += lapTravel;
                const size_t at = raw.size();
                raw.resize(at + db->Dim);
                float* x = &raw[at];
                for (int b = 0; b < nb; b++) {
                    const glm::vec3 lp = Unturn(p0[b] - place, yaw);
                    x[b * 3 + 0] = lp.x; x[b * 3 + 1] = lp.y; x[b * 3 + 2] = lp.z;
                    glm::vec3 v = (p1[b] - p0[b]) / h;
                    if (rn < 0) v += c.Velocity;                       // in place: the body's travel added
                    const glm::vec3 lv = Unturn(v, yaw);
                    x[nb * 3 + b * 3 + 0] = lv.x; x[nb * 3 + b * 3 + 1] = lv.y; x[nb * 3 + b * 3 + 2] = lv.z;
                }
                for (int j = 0; j < MotionDatabase::kFuture; j++) {
                    const float tau = MotionDatabase::kFutureTimes[j];
                    glm::vec3 fp;
                    float fy;
                    if (rn < 0) { fp = c.Velocity * tau; fy = baseYaw; }
                    else frameAt(t + tau, fp, fy);
                    const glm::vec3 lp = Unturn(fp - place, yaw);
                    x[nb * 6 + j * 2 + 0] = lp.x;
                    x[nb * 6 + j * 2 + 1] = lp.z;
                    const float dy = fy - yaw;
                    x[nb * 6 + MotionDatabase::kFuture * 2 + j * 2 + 0] = std::sin(dy);
                    x[nb * 6 + MotionDatabase::kFuture * 2 + j * 2 + 1] = std::cos(dy);
                }
                db->BodyVelocity.push_back(rn < 0 ? Unturn(c.Velocity, yaw) : Unturn((placeN - place) / h, yaw));
                db->Frames.push_back({ (int)ci, t });
            }
        }

        // Normalise: each group of features by its spread (so feet and trajectories count alike), times its weight
        const size_t nf = db->Frames.size();
        db->Mean.assign(db->Dim, 0.0f);
        db->Scale.assign(db->Dim, 1.0f);
        for (size_t f = 0; f < nf; f++) for (int d = 0; d < db->Dim; d++) db->Mean[d] += raw[f * db->Dim + d];
        for (int d = 0; d < db->Dim; d++) db->Mean[d] /= (float)nf;
        struct Group { int From, To; float Weight; };
        const Group groups[] = {
            { 0, nb * 3, mm.PoseWeight }, { nb * 3, nb * 6, mm.VelocityWeight },
            { nb * 6, nb * 6 + MotionDatabase::kFuture * 2, mm.TrajectoryWeight },
            { nb * 6 + MotionDatabase::kFuture * 2, db->Dim, mm.FacingWeight } };
        for (const Group& g : groups) {
            double var = 0.0;
            for (size_t f = 0; f < nf; f++)
                for (int d = g.From; d < g.To; d++) { const double e = raw[f * db->Dim + d] - db->Mean[d]; var += e * e; }
            const float sd = (float)std::sqrt(var / std::max<double>(1.0, (double)nf * (g.To - g.From)));
            // a group that never changes (one clip, or nothing turns) still counts, on the scale of the others; and each
            // group is divided by the square root of its size, so its share of a cost is its weight squared whatever the
            // number of bones (15 pose numbers against 6 trajectory ones kept the Fox walking at running speed)
            const float scale = std::max(g.Weight, 0.0f) / (std::max(sd, 0.05f) * std::sqrt((float)std::max(g.To - g.From, 1)));
            for (int d = g.From; d < g.To; d++) db->Scale[d] = scale;
        }
        db->Features.resize(nf * db->Dim);
        for (size_t f = 0; f < nf; f++)
            for (int d = 0; d < db->Dim; d++) db->Features[f * db->Dim + d] = (raw[f * db->Dim + d] - db->Mean[d]) * db->Scale[d];
        return db;
    }

} // namespace Engine
