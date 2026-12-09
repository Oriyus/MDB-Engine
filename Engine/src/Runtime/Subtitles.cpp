#include "Runtime/Subtitles.h"
#include "Core/Mounts.h"
#include "Runtime/Localization.h"
#include "Core/SettingsFile.h"
#include "Core/Log.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>

namespace Engine {

    namespace {
        const char* kColorVision[] = { "off", "protanopia", "deuteranopia", "tritanopia" };

        // UTF-8 code points (a rough length for reading time: CJK counts more below)
        size_t CodePoints(const std::string& s, size_t& wide) {
            size_t n = 0;
            wide = 0;
            for (size_t i = 0; i < s.size();) {
                const unsigned char c = (unsigned char)s[i];
                const int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
                if (len == 3) {
                    const unsigned cp = ((c & 0x0F) << 12) | (((unsigned char)s[std::min(i + 1, s.size() - 1)] & 0x3F) << 6);
                    if (cp >= 0x2E80 && cp < 0xD7B0) wide++;          // CJK and Hangul: a character is a word or so
                }
                i += len;
                n++;
            }
            return n;
        }
    }

    const char* ColorVisionName(int kind) { return kColorVision[std::clamp(kind, 0, 3)]; }

    int ColorVisionFromName(const std::string& name) {
        for (int i = 0; i < 4; i++) if (name == kColorVision[i]) return i;
        return -1;
    }

    nlohmann::json AccessibilityToJson(const AccessibilitySettings& s, bool all) {
        const AccessibilitySettings d;
        nlohmann::json j = nlohmann::json::object();
        if (all || s.Subtitles != d.Subtitles) j["subtitles"] = s.Subtitles;
        if (all || s.Captions != d.Captions) j["captions"] = s.Captions;
        if (all || s.SpeakerNames != d.SpeakerNames) j["speakerNames"] = s.SpeakerNames;
        if (all || s.SpeakerColors != d.SpeakerColors) j["speakerColors"] = s.SpeakerColors;
        if (all || s.CaptionDirection != d.CaptionDirection) j["captionDirection"] = s.CaptionDirection;
        if (all || s.SubtitleSize != d.SubtitleSize) j["subtitleSize"] = s.SubtitleSize;
        if (all || s.SubtitleBackground != d.SubtitleBackground) j["subtitleBackground"] = s.SubtitleBackground;
        if (all || s.ColorVision != d.ColorVision) j["colorVision"] = ColorVisionName(s.ColorVision);
        if (all || s.ColorVisionStrength != d.ColorVisionStrength) j["colorVisionStrength"] = s.ColorVisionStrength;
        if (all || s.ReduceMotion != d.ReduceMotion) j["reduceMotion"] = s.ReduceMotion;
        return j;
    }

    void AccessibilityFromJson(const nlohmann::json& j, AccessibilitySettings& s) {
        if (!j.is_object()) return;
        auto flag = [&](const char* k, bool& v) { if (auto it = j.find(k); it != j.end() && it->is_boolean()) v = it->get<bool>(); };
        auto num = [&](const char* k, float& v, float lo, float hi) {
            if (auto it = j.find(k); it != j.end() && it->is_number()) v = std::clamp(it->get<float>(), lo, hi);
        };
        flag("subtitles", s.Subtitles);
        flag("captions", s.Captions);
        flag("speakerNames", s.SpeakerNames);
        flag("speakerColors", s.SpeakerColors);
        flag("captionDirection", s.CaptionDirection);
        flag("reduceMotion", s.ReduceMotion);
        num("subtitleSize", s.SubtitleSize, 0.75f, 2.0f);
        num("subtitleBackground", s.SubtitleBackground, 0.0f, 1.0f);
        num("colorVisionStrength", s.ColorVisionStrength, 0.0f, 1.0f);
        if (auto it = j.find("colorVision"); it != j.end() && it->is_string()) {
            const int k = ColorVisionFromName(it->get<std::string>());
            if (k >= 0) s.ColorVision = k;
        }
    }

    bool LoadAccessibility(const std::string& file, AccessibilitySettings& s) {
        nlohmann::json j;
        if (!ReadSettingsSection(file, "accessibility", j)) return false;
        AccessibilityFromJson(j, s);
        return true;
    }

    bool SaveAccessibility(const std::string& file, const AccessibilitySettings& s) {
        const nlohmann::json j = AccessibilityToJson(s);
        return WriteSettingsSection(file, "accessibility", j.empty() ? nlohmann::json() : j);
    }

    float SubtitleAutoDuration(const std::string& text) {
        size_t wide = 0;
        const size_t n = CodePoints(text, wide);
        // about 15 characters a second for alphabetic text (reading speed guidance for subtitles), 6 for CJK
        return std::clamp(0.9f + (float)(n - wide) / 15.0f + (float)wide / 6.0f, 1.5f, 8.0f);
    }

    // ---- the file

    void Subtitles::SetAssetDir(const std::string& assetDir) {
        m_Path = Mounts::File(assetDir, "Data/subtitles.json");
        m_Exists = false;
        m_Stamp = {};
        Load();
    }

    void Subtitles::Refresh() {
        if (m_Path.empty()) return;
        std::error_code ec;
        const auto p = std::filesystem::u8path(m_Path);
        const bool exists = std::filesystem::exists(p, ec);
        const auto stamp = exists ? std::filesystem::last_write_time(p, ec) : std::filesystem::file_time_type{};
        if (exists != m_Exists || stamp != m_Stamp) Load();
    }

    void Subtitles::Load() {
        m_Sounds.clear();
        m_Speakers.clear();
        std::error_code ec;
        const auto p = std::filesystem::u8path(m_Path);
        m_Exists = std::filesystem::exists(p, ec);
        m_Stamp = m_Exists ? std::filesystem::last_write_time(p, ec) : std::filesystem::file_time_type{};
        if (!m_Exists) return;
        std::ifstream f(p);
        nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (!j.is_object()) { ENGINE_WARN("Subtitles: Data/subtitles.json doesn't parse"); return; }
        if (auto sp = j.find("speakers"); sp != j.end() && sp->is_object())
            for (auto it = sp->begin(); it != sp->end(); ++it) {
                Speaker s;
                if (it->is_object()) {
                    if (auto c = it->find("color"); c != it->end() && c->is_array() && c->size() >= 3) {
                        s.Color = glm::vec3((*c)[0].get<float>(), (*c)[1].get<float>(), (*c)[2].get<float>());
                        s.HasColor = true;
                    }
                    if (auto n = it->find("name"); n != it->end() && n->is_string()) s.Name = n->get<std::string>();
                }
                m_Speakers[it.key()] = s;
            }
        auto cueOf = [](const nlohmann::json& c, SubtitleCue& out) {
            if (c.is_string()) { out.Text = c.get<std::string>(); out.Caption = true; return true; }
            if (!c.is_object()) return false;
            out.Text = c.value("text", std::string());
            out.Speaker = c.value("speaker", std::string());
            out.At = std::max(c.value("at", 0.0f), 0.0f);
            out.Duration = std::max(c.value("duration", 0.0f), 0.0f);
            out.Caption = c.value("caption", out.Speaker.empty() && !out.Text.empty() && out.Text.front() == '[');
            return !out.Text.empty();
        };
        if (auto snd = j.find("sounds"); snd != j.end() && snd->is_object())
            for (auto it = snd->begin(); it != snd->end(); ++it) {
                std::vector<SubtitleCue> cues;
                if (it->is_array()) for (const auto& c : *it) { SubtitleCue q; if (cueOf(c, q)) cues.push_back(q); }
                else { SubtitleCue q; if (cueOf(*it, q)) cues.push_back(q); }
                std::sort(cues.begin(), cues.end(), [](const SubtitleCue& a, const SubtitleCue& b) { return a.At < b.At; });
                if (!cues.empty()) m_Sounds[it.key()] = std::move(cues);
            }
    }

    const std::vector<SubtitleCue>* Subtitles::CuesFor(const std::string& sound) const {
        auto it = m_Sounds.find(sound);
        return it == m_Sounds.end() ? nullptr : &it->second;
    }

    // ---- lines

    void Subtitles::OnSound(const AudioStarted& s, const glm::vec3& listener) {
        const std::vector<SubtitleCue>* cues = CuesFor(s.Clip);
        if (!cues) return;
        if (s.Spatial && s.Reach > 0.0f && glm::length(s.Position - listener) > s.Reach) return;   // too far to hear
        Localization& loc = Localization::Get();
        for (const SubtitleCue& c : *cues) {
            SubtitleLine l;
            l.Text = loc.Expand(c.Text);
            l.Caption = c.Caption;
            if (!c.Speaker.empty()) {
                auto sp = m_Speakers.find(c.Speaker);
                l.Speaker = loc.Expand(sp != m_Speakers.end() && !sp->second.Name.empty() ? sp->second.Name : c.Speaker);
                if (sp != m_Speakers.end() && sp->second.HasColor) { l.Color = sp->second.Color; l.HasColor = true; }
            }
            l.Delay = c.At;
            l.Duration = c.Duration > 0.0f ? c.Duration : SubtitleAutoDuration(l.Text);
            l.Spatial = s.Spatial;
            l.Position = s.Position;
            l.Sound = s.Clip;
            // a caption already up (footsteps, rain) is renewed rather than stacked
            if (l.Caption && l.Delay <= 0.0f) {
                auto same = std::find_if(m_Lines.begin(), m_Lines.end(), [&](const SubtitleLine& o) {
                    return o.Caption && o.Delay <= 0.0f && o.Text == l.Text; });
                if (same != m_Lines.end()) { same->Age = 0.0f; same->Position = l.Position; same->Spatial = l.Spatial; continue; }
            }
            Show(std::move(l));
        }
    }

    uint32_t Subtitles::Show(SubtitleLine line) {
        line.Id = m_NextId++;
        line.Order = ++m_Order;
        if (line.Duration <= 0.0f) line.Duration = SubtitleAutoDuration(line.Text);
        m_Lines.push_back(std::move(line));
        if (m_Lines.size() > 64) m_Lines.erase(m_Lines.begin());
        return m_Lines.back().Id;
    }

    bool Subtitles::Hide(uint32_t id) {
        const size_t n = m_Lines.size();
        m_Lines.erase(std::remove_if(m_Lines.begin(), m_Lines.end(), [&](const SubtitleLine& l) { return l.Id == id; }), m_Lines.end());
        return m_Lines.size() != n;
    }

    void Subtitles::Clear() { m_Lines.clear(); }

    void Subtitles::Update(float dt, const glm::vec3& listener, const glm::vec3& forward) {
        if ((m_CheckIn -= dt) <= 0.0f) { m_CheckIn = 0.5f; Refresh(); }
        glm::vec3 f(forward.x, 0.0f, forward.z);
        f = glm::length(f) > 1e-4f ? glm::normalize(f) : glm::vec3(0, 0, -1);
        const glm::vec3 right(-f.z, 0.0f, f.x);
        for (SubtitleLine& l : m_Lines) {
            if (l.Delay > 0.0f) {
                l.Delay -= dt;
                if (l.Delay <= 0.0f) { l.Age = 0.0f; l.Order = ++m_Order; }
                continue;
            }
            l.Age += dt;
            l.Side = 0;
            if (l.Spatial) {
                glm::vec3 d = l.Position - listener;
                d.y = 0.0f;
                if (glm::length(d) > 1.0f) {        // a sound right next to the listener has no side
                    d = glm::normalize(d);
                    const float ahead = glm::dot(d, f), side = glm::dot(d, right);
                    if (ahead < -0.5f) l.Side = 2;
                    else if (std::abs(side) > 0.5f) l.Side = side > 0.0f ? 1 : -1;
                }
            }
        }
        m_Lines.erase(std::remove_if(m_Lines.begin(), m_Lines.end(), [](const SubtitleLine& l) {
            return l.Delay <= 0.0f && l.Age >= l.Duration; }), m_Lines.end());
    }

    std::vector<SubtitleLine> Subtitles::Visible(const AccessibilitySettings& s, int maxLines) const {
        std::vector<SubtitleLine> out;
        for (const SubtitleLine& l : m_Lines)
            if (l.Delay <= 0.0f && (l.Caption ? s.Captions : s.Subtitles)) out.push_back(l);
        std::sort(out.begin(), out.end(), [](const SubtitleLine& a, const SubtitleLine& b) { return a.Order < b.Order; });
        if ((int)out.size() > maxLines) out.erase(out.begin(), out.end() - maxLines);
        return out;
    }

} // namespace Engine
