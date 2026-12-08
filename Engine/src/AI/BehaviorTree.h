#pragma once
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

    // Behaviour trees (AI): Assets/BehaviorTrees/<name>.json, run per entity by BehaviorTreeComponent (the script engine
    // ticks them after on_update; Lua e.behavior). The file:
    //   { "version": 1, "root": <node id>, "blackboard": { "<key>": default (number, bool, string, [x, y, z] = vec3) },
    //     "nodes": [ { "id", "kind", "name", "pos": [x, y], "children": [ids, in order], ...settings of the kind } ] }
    // Kinds (BTKind):
    //   composites  sequence (children in turn until one fails), selector (until one succeeds); "reactive": true checks
    //               the earlier children again every tick and stops a later running one when an earlier one takes over;
    //               parallel (every child each tick; "all": true = succeeds when all do, fails when one does; else the other way)
    //   decorators  (one child) inverter, succeeder, failer, repeat ("count", 0 = forever; "untilFail"), cooldown
    //               ("seconds" after it finished it fails at once), timeout ("seconds", then the child is stopped and it
    //               fails), if ("code": a Lua condition checked every tick; false stops the child and fails)
    //   leaves      condition ("code"), action ("call" = a function of the entity's script: fn(self, bb, mem, dt) returning
    //               "running" / "success" / "failure" / true / false / nil = success; else "code" = Lua statements, success),
    //               wait ("seconds" + up to "random" more), move_to ("target", "speed", "radius", "animParam", "avoidUnits" (extra cost of cells other units stand on, 0 = off),
    //               "wait" (seconds to wait at a closed door link, default 10; 0 = never path through closed doors), "navmesh"
    //               (true: paths over the navigation mesh, not the grid)), look_at
    //               ("target", "speed" degrees / s), play_state ("key" = state path, "layer", "blend"), set_param ("key" =
    //               animator parameter, "code" = value expression), set ("key" = blackboard key, "code" = value), log ("code" = text)
    //   sub-tree    subtree ("tree" = another tree file): runs that tree's root here, as if its nodes were this tree's
    //               (ResolveBehaviorTree copies them in under new ids when the tree is loaded; its blackboard defaults
    //               fill keys this one lacks; the blackboard is shared). Up to kMaxSubtreeDepth deep; a tree using itself
    //               gets an empty sub-tree (it fails).
    // A target is a blackboard key (holding a vec3 or an entity), "@<entity name>", or "x, y, z".
    // Lua code sees self, bb (the blackboard), dt and the entity script's own variables and functions.
    enum class BTKind : int {
        Sequence = 0, Selector, Parallel,
        Inverter, Succeeder, Failer, Repeat, Cooldown, Timeout, If,
        Condition, Action, Wait, MoveTo, LookAt, PlayState, SetParam, Set, Log,
        Subtree,
        Count
    };
    enum class BTStatus : uint8_t { Idle = 0, Running, Success, Failure };

    struct BTNode {
        int Id = 0;
        BTKind Kind = BTKind::Sequence;
        std::string Name;                       // "" = the kind's name
        glm::vec2 Pos{ 0.0f };                  // the editor's canvas
        std::vector<int> Children;              // node ids, in order
        bool Reactive = false;                  // sequence / selector
        bool RequireAll = false;                // parallel
        int Count = 0;                          // repeat (0 = forever)
        bool UntilFail = false;                 // repeat
        float Seconds = 1.0f, Random = 0.0f;    // wait / cooldown / timeout
        std::string Code;                       // condition / if / action / set / set_param / log
        std::string Call;                       // action
        std::string Target;                     // move_to / look_at
        std::string Key;                        // set / set_param / play_state
        float Speed = 3.0f, Radius = 0.5f;      // move_to (m/s, m), look_at (degrees / s)
        std::string AnimParam;                  // move_to: an animator parameter given the speed
        float AvoidUnits = 0.0f;                // move_to: extra cost of cells other units stand on (0 = off; re-pathed every 0.5 s)
        float Wait = 10.0f;                     // move_to: seconds to wait at a closed door link (0 = never use closed doors)
        bool UseNavMesh = false;                // move_to: paths over the navigation mesh (Navigation/NavMesh) instead of the grid
        int Layer = 0;                          // play_state
        float Blend = 0.2f;                     // play_state
        std::string File;                       // subtree: the tree file (Assets path)
        int FromSubtree = 0;                    // runtime (resolved trees): the id of the sub-tree node this was copied in by
    };

    struct BehaviorTree {
        int Root = 0;
        std::vector<BTNode> Nodes;
        nlohmann::json Blackboard = nlohmann::json::object();
        std::vector<std::string> Uses;          // resolved trees: every tree file copied in (any depth)

        int IndexOf(int id) const;              // -1 if none
        const BTNode* Find(int id) const { const int i = IndexOf(id); return i < 0 ? nullptr : &Nodes[i]; }
        BTNode* Find(int id) { const int i = IndexOf(id); return i < 0 ? nullptr : &Nodes[i]; }
        void Reindex();                         // after changing Nodes
        int NewId() const;
        int ParentOf(int id) const;             // 0 if none
        std::vector<std::string> Issues(std::vector<int>* nodes = nullptr) const;   // problems (and the node of each, 0 = the tree)

        static const char* KindName(BTKind k);          // "sequence"
        static const char* KindLabel(BTKind k);         // "Sequence"
        static bool KindFromName(const std::string& s, BTKind& k);
        static int MaxChildren(BTKind k);               // -1 = any, 1 = decorators, 0 = leaves
        static bool IsComposite(BTKind k) { return MaxChildren(k) < 0; }
        static bool IsDecorator(BTKind k) { return MaxChildren(k) == 1; }
        // A leaf the host runs (it gets Leaf / Abort / Finished): not wait, not subtree
        static bool IsHostLeaf(BTKind k) { return MaxChildren(k) == 0 && k != BTKind::Wait && k != BTKind::Subtree; }

    private:
        std::unordered_map<int, int> m_Index;
    };

    bool BehaviorTreeFromJson(const nlohmann::json& j, BehaviorTree& out, std::string& error);
    nlohmann::json BehaviorTreeToJson(const BehaviorTree& t);

    // Sub-trees: a copy of `raw` with every subtree node's file copied in (its root becomes the node's only child, its
    // nodes get ids after the tree's own, with FromSubtree set). `load` gives a file's tree, resolved already (null +
    // error if it can't). The tree itself (no subtree nodes) when nothing changes. Problems are added to `problems`.
    constexpr int kMaxSubtreeDepth = 8;
    std::shared_ptr<const BehaviorTree> ResolveBehaviorTree(std::shared_ptr<const BehaviorTree> raw,
        const std::function<std::shared_ptr<const BehaviorTree>(const std::string& path, std::string& error)>& load,
        std::vector<std::string>& problems);

    // What runs the leaves (the script engine): Lua, the scene, navigation, the animator
    struct BTHost {
        virtual ~BTHost() = default;
        virtual bool Check(const BTNode& n, int index) = 0;                              // condition / if
        virtual BTStatus Leaf(const BTNode& n, int index, bool first, float dt) = 0;    // every other leaf but wait
        virtual void Abort(const BTNode& n, int index) = 0;                              // a running leaf stopped from outside
        virtual void Finished(const BTNode& n, int index) {}                             // a leaf ended by itself
        virtual float Random01() = 0;
    };

    struct BTNodeState {
        BTStatus Status = BTStatus::Idle;       // the last result (Running while open)
        bool Open = false;                      // started and not finished
        int Child = 0;                          // sequence / selector: the running child
        int Count = 0;                          // repeat
        float Timer = 0.0f, Until = 0.0f;       // wait / timeout
        double CooldownUntil = 0.0;             // cooldown (kept across runs)
        uint32_t Ticked = 0;                    // the instance's tick it was last run in
    };

    // One entity's run of a tree: ticks from the root every frame, nodes keep their state between ticks
    class BTInstance {
    public:
        void SetTree(std::shared_ptr<const BehaviorTree> tree);     // starts over
        const std::shared_ptr<const BehaviorTree>& Tree() const { return m_Tree; }
        BTStatus Tick(BTHost& host, float dt);   // Idle without a tree; a finished root starts again next tick
        void Reset(BTHost* host);                // stop everything (running leaves are aborted)
        const std::vector<BTNodeState>& States() const { return m_States; }
        uint32_t Ticks() const { return m_Ticks; }
        uint32_t Runs() const { return m_Runs; }               // how many times the root finished
        BTStatus LastResult() const { return m_Last; }
        std::vector<int> Active() const;          // ids of the open nodes, root first
        // Save games: the node states, time and counts as JSON, and back. Load needs the same tree (node ids in order;
        // false otherwise, nothing changed). Running leaves other than waits start over when loaded (their host state,
        // a path or an action's mem, isn't saved); composites, decorators, waits and cooldowns go on where they were.
        nlohmann::json Save() const;
        bool Load(const nlohmann::json& j);

    private:
        BTStatus Exec(BTHost& host, int index, float dt);
        void Abort(BTHost& host, int index);
        BTStatus Finish(BTHost& host, int index, BTStatus s);

        std::shared_ptr<const BehaviorTree> m_Tree;
        std::vector<BTNodeState> m_States;
        uint32_t m_Ticks = 0, m_Runs = 0;
        double m_Time = 0.0;
        BTStatus m_Last = BTStatus::Idle;
    };

    const char* BTStatusName(BTStatus s);         // "idle", "running", "success", "failure"

} // namespace Engine
