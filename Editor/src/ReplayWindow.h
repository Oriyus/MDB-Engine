#pragma once
#include <nlohmann/json.hpp>
#include <functional>
#include <string>

namespace Engine { class GameSession; }

// Window > Replays: record the game while playing (from the level's start), save recordings, watch saved ones with a
// seek bar and speed, take over from a replay, delete them. Talks to GameSession::ReplayCall (Runtime/Replay.h).
class ReplayWindow {
public:
    // playing: Play mode is on (a replay needs the running game); startPlay: presses Play (Watch while editing)
    void Draw(bool* open, Engine::GameSession* session, bool playing, const std::function<void()>& startPlay);

private:
    nlohmann::json m_List = nlohmann::json::array();
    double m_ListTime = -10.0;
    char m_Name[48] = "replay";
    std::string m_Watch;                       // Watch pressed while editing: played once Play has begun
    std::string m_Status;
    float m_Seek = -1.0f;                      // the seek bar being dragged
};
