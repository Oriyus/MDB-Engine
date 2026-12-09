#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Engine {

    // The game's text in several languages: string tables in Assets/Localization/<code>.json,
    //   { "name": "Deutsch", "strings": { "menu.resume": "Fortsetzen", "coins": "{n} Münzen", ... } }
    // one file per language (<code> as in "en", "de", "pt-BR"). project.json "language" names the default (else "en"):
    // a key the current language lacks comes from it, and a key no table has shows as the key itself (so gaps are
    // easy to spot).
    //
    // UI text uses keys through markup: "{@menu.resume}" anywhere in a label, button, title, tooltip, hint, dialogue
    // line or database name is replaced by the current language's text (UIContext expands it before measuring, and
    // DrawScriptUI before drawing, so the positional ui.text gets it too). Scripts use loc.get(key, vars), where
    // "{name}" in the text is replaced by vars.name.
    //
    // One instance per process (Get()): the game, the editor's play mode and the UI Editor's preview share it.
    // Not thread-safe (the main thread only).
    class Localization {
    public:
        static Localization& Get();

        // (Re)reads every table under <assetDir>Localization and the default from <assetDir>../project.json. Keeps the
        // current language if it still has a table, else takes the default.
        void Load(const std::string& assetDir);
        // Re-reads the tables when a file changed (cheap to call every second)
        void Refresh();
        // Load for another project, else Refresh
        void Ensure(const std::string& assetDir) { if (assetDir != m_AssetDir) Load(assetDir); else Refresh(); }

        bool SetLanguage(const std::string& code);          // false: no table for it (nothing changes)
        const std::string& Language() const { return m_Language; }
        const std::string& DefaultLanguage() const { return m_Default; }
        // (code, display name) of every table, in file-name order
        std::vector<std::pair<std::string, std::string>> Languages() const;
        bool Has(const std::string& code) const { return m_Tables.count(code) != 0; }
        // The best table for a system locale ("de-AT" -> "de-AT", else "de"); "" if none
        std::string Match(const std::string& locale) const;

        // The text of a key in the current language, else the default's; null if neither has it
        const std::string* Find(const std::string& key) const;
        // Plural forms: a table's value may be an object of CLDR categories instead of a string,
        //   "coins": { "one": "{n} coin", "other": "{n} coins" }      (sr: "one", "few", "other"; ar: also "zero", "two", "many")
        // FindPlural picks the form for n by the language's rule (PluralCategory); a missing category falls back to
        // "other". Find / Expand give "other" for such a key. A plain string key gives that string for any n.
        const std::string* FindPlural(const std::string& key, double n) const;
        bool IsPlural(const std::string& key) const;
        // The CLDR plural category of n in a language ("en", "sr-Latn"): zero, one, two, few, many or other
        static const char* PluralCategory(const std::string& language, double n);

        // Localized assets: Assets/Localization/<code>/<path> replaces Assets/<path> for that language (a voice line,
        // an image with text on it, a data file). Returns the path to use, relative to Assets: the current language's
        // copy, else the default language's, else `path` itself. Sounds, ui.image and data.load go through it.
        std::string AssetPath(const std::string& path) const;

        // Find, else `fallback` (the engine's own menus pass their English)
        std::string Text(const std::string& key, const std::string& fallback) const;
        // Replaces every {@key} (a key: letters, digits, '.', '_', '-', ':') by its text (missing: the key itself)
        std::string Expand(const std::string& text) const;
        static bool NeedsExpand(const std::string& text) { return text.find("{@") != std::string::npos; }
        // {name} -> vars (other braces stay)
        static std::string Format(const std::string& text, const std::unordered_map<std::string, std::string>& vars);

        // The system's language as a locale name ("de-DE"; the web build: the browser's), "" if unknown
        static std::string SystemLocale();
        // Bumped by every change of language or tables (for caches)
        uint64_t Revision() const { return m_Revision; }

    private:
        struct Table {
            std::string Name;
            std::unordered_map<std::string, std::string> Strings;   // plural keys: their "other" form
            std::unordered_map<std::string, std::unordered_map<std::string, std::string>> Plurals;
            int64_t Stamp = 0;
        };
        mutable std::unordered_map<std::string, std::string> m_AssetPaths;   // "<lang>|<path>" -> resolved (cleared on changes)
        bool ReadTable(const std::string& path, Table& out) const;
        std::string m_AssetDir, m_Language = "en", m_Default = "en";
        std::unordered_map<std::string, Table> m_Tables;
        uint64_t m_Revision = 1;
        int64_t m_FolderStamp = 0;
        uint64_t m_MountRevision = 0;   // Mounts::Revision the tables were read at (mods add keys)
    };

} // namespace Engine
