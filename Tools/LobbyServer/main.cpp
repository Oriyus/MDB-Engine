// mdb_lobby: a dedicated lobby (matchmaking) server for MDB Engine games (Engine/src/Network/Lobby.h).
//   mdb_lobby [--port 27200] [--no-websocket]
// Players' games connect with lobby.connect("<this machine>:27200") (browsers: "ws://<this machine>:27200").
// Open the port for UDP and TCP in the firewall. Runs until Ctrl+C.
#include "Network/Lobby.h"
#include "Core/Log.h"
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

static std::atomic<bool> g_Stop{ false };
static void OnSignal(int) { g_Stop = true; }

int main(int argc, char** argv) {
    uint16_t port = Engine::kDefaultLobbyPort;
    bool websocket = true;
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--port") && i + 1 < argc) port = (uint16_t)std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--no-websocket")) websocket = false;
        else if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h")) {
            std::printf("mdb_lobby [--port %u] [--no-websocket]\n", (unsigned)Engine::kDefaultLobbyPort);
            return 0;
        }
    }
    Engine::Log::Init();
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    Engine::LobbyServer server;
    std::string err;
    if (!server.Start(port, err, websocket)) { std::fprintf(stderr, "mdb_lobby: %s\n", err.c_str()); return 1; }
    auto lastReport = std::chrono::steady_clock::now();
    size_t lastGames = (size_t)-1;
    while (!g_Stop) {
        server.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const auto now = std::chrono::steady_clock::now();
        if (now - lastReport > std::chrono::seconds(10)) {
            lastReport = now;
            const nlohmann::json info = server.Info();
            const size_t games = info["games"].size();
            if (games != lastGames) ENGINE_INFO("Lobby: {} game(s), {} client(s)", games, info.value("clients", 0));
            lastGames = games;
        }
    }
    server.Stop();
    return 0;
}
