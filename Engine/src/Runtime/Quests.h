#pragma once
#include <nlohmann/json.hpp>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    // Quests: their design in one file, Assets/Data/quests.json (QuestBook::kPath, edited in the editor's Quests
    // window), and the player's progress in a QuestLog (the script engine's, saved with the game: it rides in the
    // `game` table's place in save games and across level changes).
    //
    //   { "version": 1,
    //     "quests": [ { "id", "title", "description", "category" ("main" / "side" / any), "giver" (an NPC id),
    //                   "autoComplete" (default true: done when every required objective is), "onStart",
    //                   "onComplete", "onFail" (Lua statements), "next": [ quest ids started on completion ],
    //                   "rewards" (text shown in the journal),
    //                   "objectives": [ { "id", "text" ({count} / {target} filled in), "kind", "target",
    //                                     "event", "npc", "check", "optional", "hidden" } ] } ] }
    //
    // Objective kinds: count (scripts add progress: quest.progress), event (each events.emit of `event` adds 1),
    // kill (each death of an NPC of database id `npc` adds 1), check (done while the Lua expression `check` is true,
    // tested a few times a second; once done it stays done). A hidden objective shows in the journal once it has
    // progress or the quest is over; an optional one isn't needed to complete the quest.
    enum class ObjectiveKind { Count, Event, Kill, Check };
    const char* ObjectiveKindName(ObjectiveKind k);
    bool ObjectiveKindFromName(const std::string& name, ObjectiveKind& out);

    struct QuestObjective {
        std::string Id, Text;
        ObjectiveKind Kind = ObjectiveKind::Count;
        int Target = 1;
        std::string Event, Npc, Check;
        // Where it points (quest.markers(), the minimap's and screen's quest markers): an entity name, or "x, y, z";
        // "" = a kill objective's living NPCs, else none
        std::string Marker;
        bool Optional = false, Hidden = false;
    };

    struct QuestDef {
        std::string Id, Title, Description, Category = "side", Giver, Rewards;
        bool AutoComplete = true;
        std::string OnStart, OnComplete, OnFail;
        std::vector<std::string> Next;
        std::vector<QuestObjective> Objectives;
        const QuestObjective* Objective(const std::string& id) const;
    };

    struct QuestBook {
        static constexpr const char* kPath = "Data/quests.json";   // under Assets
        std::vector<QuestDef> Quests;

        const QuestDef* Quest(const std::string& id) const;
        nlohmann::json ToJson() const;
        static bool FromJson(const nlohmann::json& j, QuestBook& out, std::string* error = nullptr);
        static std::shared_ptr<QuestBook> Load(const std::string& file, std::string* error = nullptr);
        static nlohmann::json QuestToJson(const QuestDef& q);
        std::string Dump() const;                   // the file's text: fields in a fixed order, 2-space indents
        static bool QuestFromJson(const nlohmann::json& j, QuestDef& out, std::string* error = nullptr);
        // Problems for the editor: duplicate / empty ids, objectives without what they need, unknown next quests,
        // quests that lead back to themselves; npcIds (the database's) checks giver and kill targets when given
        std::vector<std::string> Issues(const std::vector<std::string>* npcIds = nullptr) const;
    };

    enum class QuestStatus { Inactive, Active, Completed, Failed };
    const char* QuestStatusName(QuestStatus s);
    bool QuestStatusFromName(const std::string& name, QuestStatus& out);

    struct QuestNote { float Time = 0.0f; std::string Text; };

    struct QuestState {
        QuestStatus Status = QuestStatus::Inactive;
        std::map<std::string, int> Progress;       // objective id -> count
        std::map<std::string, bool> Done;          // objective id -> done (kept once reached)
        float Started = -1.0f, Finished = -1.0f;   // play time (QuestLog::Time)
        int Order = 0;                             // when it started (journal order)
        std::vector<QuestNote> Notes;
    };

    // What a change did, for the script engine to announce (events) and act on (onStart / onComplete, next quests)
    struct QuestChange {
        enum class What { Started, Updated, ObjectiveDone, Completed, Failed } Kind;
        std::string Quest, Objective;
        int Count = 0, Target = 0;
    };

    // The player's progress. Pure bookkeeping: every call returns what changed; definitions come from the caller.
    class QuestLog {
    public:
        float Time = 0.0f;                         // play time in seconds (advanced by the script engine)
        std::string Tracked;                       // the quest the HUD follows ("" = the newest active one)

        const QuestState* State(const std::string& id) const;
        QuestStatus Status(const std::string& id) const;
        int Count(const std::string& quest, const std::string& objective) const;
        bool ObjectiveDone(const std::string& quest, const std::string& objective) const;
        const std::map<std::string, QuestState>& All() const { return m_States; }
        int Revision() const { return m_Revision; }

        // Start an inactive quest (or a failed one again, from the beginning). False if it is active or completed.
        bool Start(const QuestDef& def, std::vector<QuestChange>& out);
        // Add n to an objective of an active quest (count / event / kill kinds; set = replace instead of add)
        bool Progress(const QuestDef& def, const std::string& objective, int n, std::vector<QuestChange>& out, bool set = false);
        // Mark an objective done (any kind)
        bool CompleteObjective(const QuestDef& def, const std::string& objective, std::vector<QuestChange>& out);
        bool Complete(const QuestDef& def, std::vector<QuestChange>& out);   // active -> completed
        bool Fail(const QuestDef& def, std::vector<QuestChange>& out);       // active -> failed
        bool Reset(const std::string& id);                                  // back to inactive, progress dropped
        bool AddNote(const std::string& id, const std::string& text);       // a journal line (any status but inactive)
        // Every required objective done
        bool RequiredDone(const QuestDef& def) const;
        void Clear() { m_States.clear(); Tracked.clear(); Time = 0.0f; m_NextOrder = 0; m_Revision++; }

        nlohmann::json ToJson() const;
        void FromJson(const nlohmann::json& j);

    private:
        void MaybeComplete(const QuestDef& def, std::vector<QuestChange>& out);
        std::map<std::string, QuestState> m_States;
        int m_NextOrder = 0;
        int m_Revision = 0;
    };

} // namespace Engine
