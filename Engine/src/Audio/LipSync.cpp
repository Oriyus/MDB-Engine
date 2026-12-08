#include "Audio/LipSync.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Engine::LipSync {

    bool IsViseme(char v) { return v != 0 && std::strchr(kVisemes, v) != nullptr; }

    std::string CuePath(const std::string& clip) {
        const size_t slash = clip.find_last_of("/\\");
        const size_t dot = clip.find_last_of('.');
        const std::string stem = dot != std::string::npos && (slash == std::string::npos || dot > slash) ? clip.substr(0, dot) : clip;
        return stem + ".lipsync.json";
    }

    bool ParseCues(const std::string& text, std::vector<LipSyncCue>& out, std::string* error) {
        out.clear();
        const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
        if (j.is_discarded()) { if (error) *error = "not valid JSON"; return false; }
        const nlohmann::json* list = &j;
        if (j.is_object()) {
            auto it = j.find("mouthCues");
            if (it == j.end() || !it->is_array()) { if (error) *error = "no \"mouthCues\" list"; return false; }
            list = &*it;
        }
        if (!list->is_array()) { if (error) *error = "no \"mouthCues\" list"; return false; }
        for (const auto& c : *list) {
            if (!c.is_object()) continue;
            LipSyncCue cue;
            cue.Start = c.value("start", 0.0f);
            cue.End = c.value("end", cue.Start);
            const std::string v = c.value("value", std::string("X"));
            cue.Viseme = v.size() == 1 && IsViseme(v[0]) ? v[0] : 'X';
            if (cue.End > cue.Start) out.push_back(cue);
        }
        std::stable_sort(out.begin(), out.end(), [](const LipSyncCue& a, const LipSyncCue& b) { return a.Start < b.Start; });
        return true;
    }

    std::vector<LipSyncCue> Analyze(const std::vector<float>& mono, uint32_t rate) {
        std::vector<LipSyncCue> cues;
        if (mono.empty() || rate == 0) return cues;
        const size_t win = std::max<size_t>(1, rate / 50), hop = std::max<size_t>(1, rate / 100);   // 20 ms every 10 ms
        const float step = (float)hop / (float)rate;
        std::vector<float> rms, zcr;
        for (size_t at = 0; at < mono.size(); at += hop) {
            const size_t end = std::min(mono.size(), at + win);
            double sum = 0.0;
            int changes = 0;
            for (size_t i = at; i < end; i++) {
                sum += (double)mono[i] * mono[i];
                if (i > at && (mono[i] >= 0.0f) != (mono[i - 1] >= 0.0f)) changes++;
            }
            const size_t n = end - at;
            rms.push_back((float)std::sqrt(sum / (double)std::max<size_t>(n, 1)));
            zcr.push_back(n > 1 ? (float)changes / (float)(n - 1) : 0.0f);
        }
        // The clip's loud level: the 90th percentile of the windows above a noise floor
        std::vector<float> loud;
        for (float r : rms) if (r > 1e-3f) loud.push_back(r);
        if (loud.empty()) { cues.push_back({ 0.0f, (float)mono.size() / rate, 'X' }); return cues; }
        std::sort(loud.begin(), loud.end());
        const float peak = std::max(loud[(size_t)(0.9f * (float)(loud.size() - 1))], 1e-4f);

        std::vector<char> v(rms.size(), 'X');
        for (size_t i = 0; i < rms.size(); i++) {
            const float rel = rms[i] / peak;
            const float z = zcr[i] * (float)rate / 22050.0f;             // sign changes per sample, as at 22 kHz
            if (rel < 0.1f) v[i] = 'X';
            else if (rel < 0.3f || z > 0.25f) v[i] = 'B';                // quiet or hissy: consonants
            else if (z < 0.03f) v[i] = 'E';                              // dark (low formants): rounded vowels
            else if (rel > 0.7f) v[i] = 'D';
            else v[i] = 'C';
        }
        // A median of three: no single-window flicker
        if (v.size() >= 3) {
            std::vector<char> m = v;
            for (size_t i = 1; i + 1 < v.size(); i++)
                if (v[i - 1] == v[i + 1]) m[i] = v[i - 1];
            v.swap(m);
        }
        // Short silences between sounds (under 0.15 s): the lips meet (A), as for M / B / P
        for (size_t i = 0; i < v.size();) {
            if (v[i] != 'X') { i++; continue; }
            size_t j = i;
            while (j < v.size() && v[j] == 'X') j++;
            if (i > 0 && j < v.size() && (float)(j - i) * step < 0.15f)
                for (size_t k = i; k < j; k++) v[k] = 'A';
            i = j;
        }
        // Runs into cues; runs shorter than 0.05 s join the one before
        const float total = (float)mono.size() / (float)rate;
        for (size_t i = 0; i < v.size();) {
            size_t j = i;
            while (j < v.size() && v[j] == v[i]) j++;
            const float s = (float)i * step, e = std::min((float)j * step, total);
            if (!cues.empty() && (e - s < 0.05f || cues.back().Viseme == v[i])) cues.back().End = e;
            else cues.push_back({ s, e, v[i] });
            i = j;
        }
        return cues;
    }

    char VisemeAt(const std::vector<LipSyncCue>& cues, float t) {
        auto it = std::upper_bound(cues.begin(), cues.end(), t, [](float x, const LipSyncCue& c) { return x < c.Start; });
        if (it == cues.begin()) return 'X';
        --it;
        return t < it->End ? it->Viseme : 'X';
    }

    const std::vector<std::pair<std::string, float>>& DefaultShapes(char viseme) {
        static const std::string open = "open|jawOpen|mouthOpen|JawOpen|MouthOpen";
        static const std::string wide = "wide|mouthStretch|MouthStretch|mouthWide";
        static const std::string round = "round|mouthFunnel|MouthFunnel|mouthRound";
        static const std::string pucker = "round|mouthPucker|MouthPucker";
        static const std::string closed = "closed|mouthClose|MouthClose|mouthPress";
        static const std::vector<std::pair<std::string, float>> A = { { closed, 1.0f } };
        static const std::vector<std::pair<std::string, float>> B = { { open, 0.1f }, { wide, 0.25f } };
        static const std::vector<std::pair<std::string, float>> C = { { open, 0.35f }, { wide, 0.2f } };
        static const std::vector<std::pair<std::string, float>> D = { { open, 0.85f } };
        static const std::vector<std::pair<std::string, float>> E = { { open, 0.3f }, { round, 0.5f } };
        static const std::vector<std::pair<std::string, float>> F = { { open, 0.1f }, { pucker, 1.0f } };
        static const std::vector<std::pair<std::string, float>> G = { { closed, 0.4f }, { wide, 0.3f } };
        static const std::vector<std::pair<std::string, float>> H = { { open, 0.4f } };
        static const std::vector<std::pair<std::string, float>> X = {};
        switch (viseme) {
        case 'A': return A; case 'B': return B; case 'C': return C; case 'D': return D;
        case 'E': return E; case 'F': return F; case 'G': return G; case 'H': return H;
        default: return X;
        }
    }
}
