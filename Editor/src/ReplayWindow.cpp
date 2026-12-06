#include "ReplayWindow.h"
#include "Runtime/GameSession.h"
#include <imgui.h>
#include <cstdio>

using json = nlohmann::json;

namespace {
    std::string Clock(double s) {
        char b[32];
        const int m = (int)(s / 60.0);
        std::snprintf(b, sizeof(b), "%d:%05.2f", m, s - m * 60.0);
        return b;
    }
    json Call(Engine::GameSession* s, const char* op, const json& args = json::object()) {
        return s ? s->ReplayCall(op, args) : json{ { "error", "no game session" } };
    }
}

void ReplayWindow::Draw(bool* open, Engine::GameSession* session, bool playing, const std::function<void()>& startPlay) {
    if (!ImGui::Begin("Replays", open)) { ImGui::End(); return; }
    const json st = playing ? Call(session, "state") : json{ { "mode", "off" } };
    const std::string mode = st.value("mode", std::string("off"));

    if (playing && !m_Watch.empty() && mode == "off") {        // Watch pressed in Edit mode: now that Play is on
        const json r = Call(session, "play", { { "name", m_Watch } });
        m_Status = r.contains("error") ? r["error"].get<std::string>() : std::string();
        m_Watch.clear();
    }
    auto report = [this](const json& r, const std::string& ok) {
        m_Status = r.contains("error") ? "Error: " + r["error"].get<std::string>() : ok;
        m_ListTime = -10.0;
    };

    // ---- what is going on
    if (!playing) {
        ImGui::TextDisabled("Press Play to record. Watch plays a saved replay (Play starts first).");
    }
    else if (mode == "recording") {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.3f, 1.0f), "Recording");
        ImGui::SameLine();
        ImGui::Text("%s  (%d frames)", Clock(st.value("time", 0.0)).c_str(), st.value("frames", 0));
        ImGui::SetNextItemWidth(180.0f);
        ImGui::InputText("Name", m_Name, sizeof(m_Name));
        ImGui::SameLine();
        if (ImGui::Button("Stop and save")) report(Call(session, "stop_record", { { "save", std::string(m_Name) } }), std::string("Saved ") + m_Name);
        ImGui::SameLine();
        if (ImGui::Button("Stop")) report(Call(session, "stop_record"), "Stopped (not saved yet)");
    }
    else if (mode == "playing") {
        const double len = st.value("length", 0.0), t = st.value("time", 0.0);
        ImGui::TextColored(ImVec4(0.45f, 0.8f, 1.0f, 1.0f), "Watching %s", st.value("name", std::string()).c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s  frame %d / %d", st.value("level", std::string()).c_str(), st.value("frame", 0), st.value("frames", 0));
        float v = m_Seek >= 0.0f ? m_Seek : (float)t;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##seek", &v, 0.0f, (float)len, (Clock(v) + " / " + Clock(len)).c_str())) m_Seek = v;
        if (m_Seek >= 0.0f && ImGui::IsItemDeactivated()) { Call(session, "seek", { { "time", m_Seek } }); m_Seek = -1.0f; }
        if (st.value("seeking", false)) { ImGui::SameLine(); ImGui::TextDisabled("seeking..."); }
        static const float speeds[] = { 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f };
        const float speed = st.value("speed", 1.0f);
        ImGui::TextUnformatted("Speed");
        for (float s : speeds) {
            ImGui::SameLine();
            char b[16]; std::snprintf(b, sizeof(b), "%gx", s);
            const bool on = std::abs(s - speed) < 1e-3f;
            if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(b)) Call(session, "speed", { { "speed", s } });
            if (on) ImGui::PopStyleColor();
        }
        // Pause, rewind (held: goes back through what was seen; let go = plays on from there), the free camera
        const bool paused = st.value("paused", false), rewinding = st.value("rewinding", false);
        if (ImGui::Button(paused ? "Play##rp" : "Pause##rp")) Call(session, "pause", { { "paused", !paused } });
        ImGui::SameLine();
        ImGui::Button("<< Rewind (hold)");
        if (ImGui::IsItemActivated()) Call(session, "rewind", { { "rewinding", true } });
        if (ImGui::IsItemDeactivated() && rewinding) Call(session, "rewind", { { "rewinding", false } });
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back to %s at most (what this viewing has played)", Clock((float)st.value("history_from", 0.0)).c_str());
        ImGui::SameLine();
        bool free = st.value("free_camera", false);
        if (ImGui::Checkbox("Free camera", &free)) Call(session, "free_camera", { { "on", free } });
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Look round on your own: W A S D, Q / E down / up, Shift faster, right-drag turns (the Viewport)");
        ImGui::SameLine(0.0f, 20.0f);
        if (ImGui::Button("Take over")) Call(session, "stop");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Stop the replay here and play on yourself");
        const int desync = st.value("desync", -1);
        if (desync >= 0) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Went its own way at frame %d: the game no longer matches the recording", desync);
    }
    else if (mode == "starting") {
        ImGui::TextDisabled("Starting the level...");
    }
    else {
        if (ImGui::Button("Record")) report(Call(session, "record"), "Recording from the level's start");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Restart the level and record everything played from there");
        if (const int recorded = st.value("recorded", 0); recorded > 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("last recording: %d frames", recorded);
            ImGui::SetNextItemWidth(180.0f);
            ImGui::InputText("Name", m_Name, sizeof(m_Name));
            ImGui::SameLine();
            if (ImGui::Button("Save")) report(Call(session, "save", { { "save", std::string(m_Name) } }), std::string("Saved ") + m_Name);
        }
    }
    if (!m_Status.empty()) ImGui::TextDisabled("%s", m_Status.c_str());

    // ---- saved replays
    ImGui::Separator();
    if (ImGui::GetTime() - m_ListTime > 1.0) {
        const json r = Call(session, "list");
        m_List = r.value("replays", json::array());
        m_ListTime = ImGui::GetTime();
    }
    if (m_List.empty()) ImGui::TextDisabled("No saved replays (they go in the save folder's Replays)");
    else if (ImGui::BeginTable("##replays", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Level");
        ImGui::TableSetupColumn("Length", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("Made", ImGuiTableColumnFlags_WidthFixed, 120.0f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableHeadersRow();
        std::string del;
        for (const json& e : m_List) {
            const std::string name = e.value("name", std::string());
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(name.c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(e.value("level", std::string()).c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(Clock(e.value("length", 0.0)).c_str());
            ImGui::TableNextColumn(); ImGui::TextDisabled("%s", e.value("created", std::string()).c_str());
            ImGui::TableNextColumn();
            ImGui::PushID(name.c_str());
            ImGui::BeginDisabled(mode == "recording" || mode == "starting");
            if (ImGui::SmallButton("Watch")) {
                if (playing) report(Call(session, "play", { { "name", name } }), "Watching " + name);
                else { m_Watch = name; if (startPlay) startPlay(); }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::SmallButton("Delete")) del = name;
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (!del.empty()) report(Call(session, "delete", { { "name", del } }), "Deleted " + del);
    }
    ImGui::End();
}
