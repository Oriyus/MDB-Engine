#pragma once
#include <string>

namespace Engine { class GameSession; class Scene; }

// Window > Network: host a game or join one while playing (Network/NetSession.h), the players in it with their
// round trip, traffic, the send rate, a simulated packet loss for trying things out, and the networked entities with
// their owners. The session ends with Play.
class NetworkWindow {
public:
    void Draw(bool* open, Engine::GameSession* session, Engine::Scene& scene, bool playing);
    void SetAssetDir(const std::string& dir) { m_AssetDir = dir; }   // (ends with /: a relative .pfx path is under it)

private:
    char m_Address[128] = "127.0.0.1";
    char m_Name[48] = "Editor";
    int m_Port = 27015;
    int m_MaxPlayers = 8;
    bool m_WebSocket = true;              // Host: browsers (and ws:// addresses) can join too
    std::string m_AssetDir;
    char m_Certificate[260] = "";         // Host: wss:// too with this ("self-signed" or a .pfx; empty = ws:// only)
    char m_CertPassword[64] = "";
    bool m_Verify = true;                 // Join: a wss:// address's certificate must be trusted
    float m_Loss = 0.0f;
    std::string m_Status;
};
