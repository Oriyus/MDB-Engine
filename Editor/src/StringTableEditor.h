#pragma once
#include <nlohmann/json.hpp>
#include <functional>
#include <set>
#include <string>
#include <vector>

// The String Tables window (Window > String Tables, or double-click a table in Assets/Localization): every key of every
// language table (Assets/Localization/<code>.json, Runtime/Localization) side by side. One row per key, one column per
// language; missing texts show red, so what still needs translating stands out ("Missing only" lists just those).
// Selecting a row edits it below: the key (renamed in every table), each language's text, or with Plural on its forms
// (the categories that language's rule uses: English one / other, Serbian one / few / other...). New Language adds a
// table; Problems lists keys a table lacks, plural forms missing, and texts whose {placeholders} differ from the default
// language's. Its own undo (Ctrl+Z / Ctrl+Y) and Ctrl+S while focused; Save writes the changed tables in the files' own
// layout (one key a line, plural forms on one line, keys in their order) and reloads the game's tables.
class StringTableEditor {
public:
    explicit StringTableEditor(std::string assetDir);   // assetDir: the project's Assets (ending in '/')

    void Draw(bool* open);
    bool IsFocused() const { return m_Focused; }
    bool IsDirty() const;
    bool Save();
    void Reload();                                      // the files again (unsaved changes are lost)
    void SelectKey(const std::string& key);

    // Editing (the window uses these; so does the editor's self-test, MDB_STRINGS_TEST)
    const std::vector<std::string>& Keys();             // every key: the default table's order, then the others' extras
    std::vector<std::string> Languages();               // codes, in file-name order
    bool AddKey(const std::string& key);                // false: empty, bad characters or taken
    bool RenameKey(const std::string& from, const std::string& to);
    bool DeleteKey(const std::string& key);
    bool AddLanguage(const std::string& code, const std::string& name);
    bool Has(const std::string& lang, const std::string& key);
    std::string Text(const std::string& lang, const std::string& key);   // a plural key: its "other" form
    void SetText(const std::string& lang, const std::string& key, const std::string& text);   // "" removes it
    bool IsPlural(const std::string& key);              // plural in any table
    void SetPlural(const std::string& key, bool plural);   // forms from the text (each category the language needs), or back
    std::string Form(const std::string& lang, const std::string& key, const std::string& category);
    void SetForm(const std::string& lang, const std::string& key, const std::string& category, const std::string& text);
    std::vector<std::string> Problems();

    // Spreadsheets for translators (File > Export CSV / Import CSV). Export: UTF-8 with a BOM (Excel then reads it as
    // UTF-8), RFC 4180 quoting, a header "key,<default>,<others>...", a row "@name" with each table's name, then a row
    // per key; a plural key is a row per category, "key#one", "key#few", ... (every category any language needs, empty
    // where a language doesn't use it). Import reads the same (also ';' or tab separated, with or without the BOM):
    // a column of a language with no table makes one; an empty cell changes nothing; a key the tables lack is added;
    // "key#cat" rows make the key plural where needed. One undo step; nothing is written until Save.
    struct CsvResult {
        int Changed = 0, KeysAdded = 0, LanguagesAdded = 0, Rows = 0;
        std::vector<std::string> Problems;          // rows / columns skipped, with why
    };
    std::string ExportCsv();
    bool ImportCsv(const std::string& text, CsvResult& result);   // false: no "key" header (nothing changed)
    static std::vector<std::vector<std::string>> ParseCsv(const std::string& text);   // rows of cells (delimiter detected)
    void Commit();                                      // an undo step if anything changed since the last one
    bool Undo();
    bool Redo();
    // The CLDR categories a language uses, in order (zero, one, two, few, many, other)
    static std::vector<std::string> Categories(const std::string& lang);
    static bool ValidKey(const std::string& key);       // letters, digits, '.', '_', '-', ':' (what {@key} accepts)

    std::function<void()> OnSaved;                      // the files were written (the app reloads the game's tables)

private:
    struct Table {
        std::string Code, File, Name;
        nlohmann::ordered_json Strings = nlohmann::ordered_json::object();
        std::string SavedText;                          // the file as last read / written (Dirty = differs)
        std::set<std::string> GapBefore;                // keys with a blank line before them in the file (groups)
    };
    void EnsureLoaded();
    std::string Serialize(const Table& t) const;
    std::string StateText() const;                      // every table, for undo
    void RestoreState(const std::string& text);
    Table* Find(const std::string& lang);
    const Table* DefaultTable() const;
    void RebuildKeys();
    void DrawMenuBar();
    void DrawTable();
    void DrawSelected();
    void DrawProblems();
    void DrawNewLanguage();
    std::string Preview(const Table& t, const std::string& key) const;

    std::string m_AssetDir;
    std::vector<Table> m_Tables;
    std::string m_Default = "en";
    std::vector<std::string> m_Keys;
    bool m_Loaded = false, m_Focused = false;
    std::vector<std::string> m_Undo;                    // states; m_UndoAt = the current one
    int m_UndoAt = -1;
    std::string m_Selected, m_RenameBuf, m_NewKeyBuf, m_Search;
    bool m_MissingOnly = false, m_AskNewLanguage = false, m_FocusNewKey = false;
    std::string m_NewCode, m_NewName, m_Error;
    std::string m_CsvStatus;                            // the last import / export, shown under the menu bar
    std::string m_EditBuf;                              // scratch for text fields
};

// The editor's self-test on tables of its own in <projectRoot>Library/strings_test (removed after); logs
// "strings_test: PASS / FAIL" lines and loads the project's tables again. Returns the failures.
int RunStringTableSelfTest(const std::string& projectRoot, const std::string& projectAssets);
