#pragma once
#include <imgui.h>
#include "AssetReferences.h"
#include <cstdint>
#include <functional>
#include <future>
#include <string>
#include <vector>

// The Assets panel (like Unity's Project window or Godot's FileSystem dock): a folder tree, and the
// current folder's files as tiles or a list. It only browses and edits files; what opening or placing
// an asset means is up to the app, which gets Actions back from Draw.
//
// Paths are relative to the asset folder with forward slashes ("Models/Fox.glb"), the same strings
// scene files and scripts use. Dragging a file carries its path as a drag-and-drop payload of type
// AssetBrowser::Payload (see PayloadPath).
class AssetBrowser {
public:
    enum class Kind { Folder, Model, Texture, Prefab, Script, Sound, Scene, Environment, Shader, Dialogue, AnimGraph, UILayout, Material, ShaderGraph, Sequence, BehaviorTree, VisualScript, Other };

    struct Action {
        enum Type { OpenScene, Place, PlaySound, SetSky, OpenExternal, OpenDialogue, OpenAnimGraph, OpenUILayout, OpenSequence, OpenMaterial, OpenShaderGraph, NewShaderGraph, NewGraphMaterial, OpenPrefab, OpenBehaviorTree, OpenScript, OpenVisualScript, NewVisualScript } What;
        std::string Path;              // relative to the asset folder
    };

    static constexpr const char* Payload = "MDB_ASSET";

    explicit AssetBrowser(std::string assetDir);

    // Draws the panel. thumbnail(path) returns a GL texture for an image file (0 = none yet).
    // The returned actions are what the user asked for this frame (double-clicks, menu items).
    std::vector<Action> Draw(bool* open, const std::function<uint32_t(const std::string&)>& thumbnail);

    static Kind KindOf(const std::string& path);
    static const char* KindName(Kind k);
    // The asset path carried by a drag-and-drop payload of type Payload
    static std::string PayloadPath(const ImGuiPayload* payload);
    // Accept an asset dropped on the last item, if it is one of `kinds`. Empty if none.
    static std::string AcceptDrop(std::initializer_list<Kind> kinds);

    std::string Absolute(const std::string& rel) const { return m_AssetDir + rel; }
    // Show a folder ("Textures"; "" = the asset root)
    // The entry last clicked (relative path, "" = none)
    const std::string& Selected() const { return m_Selected; }
    void SetFolder(const std::string& folder) { m_Folder = folder; m_Search[0] = '\0'; m_ForceScan = true; }

    // Rename / move with reference updates. CanMove: "" lets the files move, else why not (shown, and the button
    // is off). OnMoved: after the files moved (Plan::MoveFiles) or references were relinked, and every reference
    // file was rewritten: the app brings what it holds in memory along (caches, the open scene, editors).
    std::function<std::string(const AssetRefs::Plan&)> CanMove;
    std::function<void(const AssetRefs::Plan&)> OnMoved;
    // Open the Missing References window (references to files that don't exist, with relinking)
    void ShowMissingReferences();
    // Move (or relink) without asking, as if the dialog was confirmed (test hooks). False and why if it can't.
    bool MoveNow(std::vector<AssetRefs::Move> moves, bool moveFiles, std::string& why);
    void AskMove(std::vector<AssetRefs::Move> moves) { BeginMove(std::move(moves)); }   // with the dialog (test hook)
    const std::string& Status() const { return m_Status; }
    const std::string& ProjectDir() const { return m_ProjectDir; }

    // Undo / redo of moves, renames and relinks (and database id renames, PushUndo; those can't be redone): the newest
    // 20, this run only. OnUndone: after the files went back, with the inverse plan (the app brings memory along as
    // for OnMoved; an id rename has IdKind set).
    std::function<void(const AssetRefs::Undo&, const AssetRefs::Plan& inverse)> OnUndone;
    std::string UndoLabel() const { return m_UndoMoves.empty() ? std::string() : m_UndoMoves.back().Label; }
    std::string RedoLabel() const { return m_RedoMoves.empty() ? std::string() : m_RedoMoves.back().Label; }
    bool UndoMove(std::string& why);
    bool RedoMove(std::string& why);
    void PushUndo(AssetRefs::Undo u);
    // The steps are kept in <project>/Library/AssetUndo.json across restarts: off with MDB_KEEP_HISTORY=0 (as the scene's)
    // and in test runs (MDB_TEST_SCRIPT) unless MDB_ASSET_UNDO_TEST=1
    static bool PersistUndo();
    void ReloadUndoFile();                          // drop the lists and read the file again (tests)
    size_t UndoCount() const { return m_UndoMoves.size(); }
    size_t RedoCount() const { return m_RedoMoves.size(); }
    // A list of references (file:line, text, -> new text), a click shows the file in the panel
    void DrawUseList(const std::vector<AssetRefs::Use>& uses, bool showNew, const char* id);

private:
    std::string UndoFilePath() const;
    void SaveUndoFile() const;
    void LoadUndoFile();
    std::vector<AssetRefs::Undo> m_UndoMoves;
    struct RedoMove_ { std::vector<AssetRefs::Move> Moves; bool MoveFiles = true; std::string Label; };
    std::vector<RedoMove_> m_RedoMoves;
    bool m_Redoing = false;
    struct Entry {
        std::string Name;              // "Fox.glb"
        std::string Path;              // "Models/Fox.glb"
        Kind Type = Kind::Other;
        uintmax_t Size = 0;
    };

    // A scan of the Assets folder: every folder (the tree) and the shown folder's entries (or the search's matches)
    struct ScanResult {
        std::vector<std::string> Folders;
        std::vector<Entry> Entries;
        bool FolderGone = false;           // the shown folder no longer exists
    };
    static ScanResult Scan(const std::string& assetDir, const std::string& folder, const std::string& search);
    void Rescan();                     // now (after our own changes: what was done shows at once)
    void ApplyScan(ScanResult&& r);
    void DrawFolderTree(const std::string& folder, int depth);
    void DrawTile(const Entry& e, float size, const std::function<uint32_t(const std::string&)>& thumbnail);
    void DrawListRow(const Entry& e);
    void HandleItem(const Entry& e);               // selection, double-click, drag source, context menu
    void DrawIcon(ImDrawList* dl, const ImVec2& mn, const ImVec2& mx, const Entry& e,
                  const std::function<uint32_t(const std::string&)>& thumbnail);
    void DrawDialogs();
    void DrawMoveDialog();
    void DrawUsesDialog();
    void DrawMissingWindow();
    void BeginMove(std::vector<AssetRefs::Move> moves, bool moveFiles = true);
    void FinishMove();
    bool AcceptMoveInto(const std::string& folder);   // a dragged asset dropped on a folder (the last item)
    std::string UniqueName(const std::string& folder, const std::string& base, const std::string& ext) const;

    std::string m_AssetDir;            // absolute, ending in '/'
    std::string m_ProjectDir;          // the folder holding project.json and Assets, ending in '/'
    std::string m_Folder;              // current folder, relative ("" = the asset root)
    std::string m_Selected;            // relative path of the selected entry
    std::vector<Entry> m_Entries;      // the current folder's contents (folders first)
    std::vector<std::string> m_Folders;// every folder, for the tree (relative)
    double m_LastScan = -1.0;
    // The once-a-second look for changes made outside runs on a worker (a slow disk, a network or WSL drive, made the
    // main thread wait 170 ms every second); its result is dropped if the folder or search changed meanwhile
    std::future<ScanResult> m_BackgroundScan;
    std::string m_BackgroundKey;
    bool m_ForceScan = true;
    float m_TileSize = 84.0f;
    bool m_ListView = false;
    char m_Search[64] = {};
    std::vector<Action> m_Actions;

    // Rename / delete dialogs
    std::string m_RenameTarget, m_DeleteTarget;
    char m_RenameBuf[128] = {};
    bool m_OpenRename = false, m_OpenDelete = false;
    std::string m_Status;              // the last file operation's result, shown in the footer

    // Moving: the plan waiting for the confirmation dialog
    AssetRefs::Plan m_Plan;
    std::string m_PlanBlock;           // CanMove's answer
    bool m_OpenMove = false;
    // Find References / Delete: the uses of m_UsesTarget
    AssetRefs::Uses m_Uses;
    std::string m_UsesTarget;
    bool m_OpenUses = false;
    // Missing References window
    bool m_ShowMissing = false;
    std::vector<AssetRefs::Missing> m_Missing;
    std::vector<int> m_MissingPick;    // chosen candidate per entry
};
