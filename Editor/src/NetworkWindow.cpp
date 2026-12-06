#include "NetworkWindow.h"
#include "Runtime/GameSession.h"
#include "Network/NetSession.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scripting/ScriptEngine.h"
#include <imgui.h>
#include <cstdio>
#include <filesystem>

using namespace Engine;

namespace {
    const char* StatusName(NetSession::Status s) {
        switch (s) {
        case NetSession::Status::Hosting: return "Hosting";
        case NetSession::Status::Connecting: return "Joining...";
        case NetSession::Status::Connected: return "Connected";
        default: return "Offline";
        }
    }
    std::string Bytes(double b) {
        char t[32];
        if (b < 1024.0) std::snprintf(t, sizeof(t), "%.0f B", b);
        else if (b < 1024.0 * 1024.0) std::snprintf(t, sizeof(t), "%.1f KB", b / 1024.0);
        else std::snprintf(t, sizeof(t), "%.2f MB", b / (1024.0 * 1024.0));
        return t;
    }
}

void NetworkWindow::Draw(bool* open, GameSession* session, Scene& sceneRef, bool playing) {
    if (!ImGui::Begin("Network", open)) { ImGui::End(); return; }
    NetSession* net = session ? session->Network() : nullptr;
    if (!net || !NetSession::Available()) { ImGui::TextDisabled("Networking isn't available."); ImGui::End(); return; }
    if (!playing) {
        ImGui::TextDisabled("Press Play, then host a game or join one (scripts can too: net.host, net.join).");
        ImGui::End();
        return;
    }
    const NetSession::Status st = net->GetStatus();
    if (st == NetSession::Status::Offline) {
        ImGui::SetNextItemWidth(160.0f);
        ImGui::InputText("Name", m_Name, sizeof(m_Name));
        ImGui::SetNextItemWidth(160.0f);
        ImGui::InputInt("Port", &m_Port);
        m_Port = m_Port < 1 ? 1 : (m_Port > 65535 ? 65535 : m_Port);
        ImGui::SetNextItemWidth(160.0f);
        ImGui::SliderInt("Players", &m_MaxPlayers, 1, 32);
        ImGui::Checkbox("Browsers can join", &m_WebSocket);
        ImGui::SetItemTooltip("Also take WebSocket clients on the same port (TCP): web builds join ws://<this machine>:<port>");
        ImGui::BeginDisabled(!m_WebSocket || !WsTlsAvailable());
        ImGui::SetNextItemWidth(260.0f);
        ImGui::InputTextWithHint("Certificate", "none: ws:// only", m_Certificate, sizeof(m_Certificate));
        ImGui::SetItemTooltip("wss:// too (a browser page served over https may only open those): \"self-signed\" (for testing:\n"
                              "browsers refuse it) or the path of a .pfx file, absolute or under Assets");
        if (m_Certificate[0] && std::string(m_Certificate) != "self-signed") {
            ImGui::SetNextItemWidth(160.0f);
            ImGui::InputText("Password", m_CertPassword, sizeof(m_CertPassword), ImGuiInputTextFlags_Password);
        }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!NetSession::CanHost());
        if (ImGui::Button("Host")) {
            std::string err;
            WsTls tls;
            tls.Certificate = m_Certificate;
            tls.Password = m_CertPassword;
            if (!tls.Certificate.empty() && tls.Certificate != "self-signed" && !std::filesystem::u8path(tls.Certificate).is_absolute())
                tls.Certificate = m_AssetDir + tls.Certificate;
            m_Status = net->Host((uint16_t)m_Port, m_MaxPlayers, m_Name, err, m_WebSocket, &tls) ? "" : err;
        }
        ImGui::EndDisabled();
        ImGui::Separator();
        ImGui::SetNextItemWidth(160.0f);
        ImGui::InputText("Address", m_Address, sizeof(m_Address));
        ImGui::SetItemTooltip("An IP or name (UDP), or ws://host:port / wss://host:port (WebSocket, secure)");
        ImGui::SameLine();
        if (ImGui::Button("Join")) {
            std::string err;
            m_Status = net->Join(m_Address, (uint16_t)m_Port, m_Name, err, 5.0f, m_Verify) ? "" : err;
        }
        ImGui::Checkbox("Check the certificate", &m_Verify);
        ImGui::SetItemTooltip("wss:// only: refuse a server whose certificate isn't trusted (off: self-signed test servers)");
        if (!m_Status.empty()) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", m_Status.c_str());
        ImGui::End();
        return;
    }

    ImGui::Text("%s", StatusName(st));
    if (net->Online()) { ImGui::SameLine(); ImGui::TextDisabled("as %s (id %u), port %u", net->Name().c_str(), net->Id(), net->Port()); }
    ImGui::SameLine();
    if (ImGui::SmallButton("Leave")) net->Leave("left");
    if (net->GetStatus() == NetSession::Status::Offline) { ImGui::End(); return; }

    const NetStats& s = net->Stats();
    ImGui::TextDisabled("Sent %s (%llu packets), received %s, resent %llu, lost %llu", Bytes((double)s.BytesSent).c_str(),
        (unsigned long long)s.PacketsSent, Bytes((double)s.BytesReceived).c_str(), (unsigned long long)s.Resent, (unsigned long long)s.Dropped);
    float rate = session->NetSendRate();
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::SliderFloat("Updates a second", &rate, 1.0f, 60.0f, "%.0f")) session->SetNetSendRate(rate);
    ImGui::SetItemTooltip("How often this peer sends the transforms of the entities it owns");
    ImGui::SetNextItemWidth(160.0f);
    int lossPct = (int)(m_Loss * 100.0f + 0.5f);
    if (ImGui::SliderInt("Simulated loss", &lossPct, 0, 90, "%d%%")) { m_Loss = lossPct / 100.0f; net->SimulateLoss(m_Loss); }
    ImGui::SetItemTooltip("Drop this share of the packets this peer sends (reliable messages still arrive, later)");

    if (ImGui::BeginTable("##peers", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupColumn("Id", ImGuiTableColumnFlags_WidthFixed, 40.0f);
        ImGui::TableSetupColumn("Player");
        ImGui::TableSetupColumn("Via", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Ping", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableHeadersRow();
        for (const NetPeerInfo& p : net->Peers()) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("%u", p.Id);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(p.Name.c_str());
            ImGui::TableNextColumn(); ImGui::TextDisabled("%s", p.Secure ? "wss" : p.WebSocket ? "WebSocket" : "UDP");
            ImGui::TableNextColumn();
            if (p.Ping > 0.0f) ImGui::Text("%.0f ms", p.Ping * 1000.0f); else ImGui::TextDisabled("-");
            ImGui::TableNextColumn(); if (p.Host) ImGui::TextDisabled("host");
        }
        ImGui::EndTable();
    }
    if (ImGui::TreeNode("Networked entities")) {
        Scene* scene = &sceneRef;
        int n = 0;
        if (scene)
            for (auto [e, nc, tag] : scene->Registry().view<NetworkComponent, TagComponent>().each()) {
                ImGui::Text("%s", tag.Tag.c_str());
                ImGui::SameLine(220.0f);
                ImGui::TextDisabled("owner %u%s%s%s", nc.Owner, nc.Owner == net->Id() ? " (this peer)" : "",
                    nc.Predict > 0.0f && nc.Owner != net->Id() ? ", predicted" : "",
                    nc.Prefab.empty() ? "" : ("  spawned: " + nc.Prefab).c_str());
                if (++n >= 200) break;
            }
        if (n == 0) ImGui::TextDisabled("None (add a Network component, or net.spawn)");
        ImGui::TreePop();
    }
    ImGui::End();
}
