#include "StringTableEditor.h"
#include "Runtime/Localization.h"
#include "Core/Log.h"
#include "Platform.h"
#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;
using ojson = nlohmann::ordered_json;

namespace {
    int ResizeCallback(ImGuiInputTextCallbackData* data) {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* s = static_cast<std::string*>(data->UserData);
            s->resize((size_t)data->BufTextLen);
            data->Buf = s->data();
        }
        return 0;
    }
    bool InputString(const char* label, std::string& s, bool multiline = false, float lines = 2.5f, ImGuiInputTextFlags flags = 0) {
        if (multiline)
            return ImGui::InputTextMultiline(label, s.data(), s.capacity() + 1, ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * lines + 6.0f),
                                             flags | ImGuiInputTextFlags_CallbackResize, ResizeCallback, &s);
        return ImGui::InputText(label, s.data(), s.capacity() + 1, flags | ImGuiInputTextFlags_CallbackResize, ResizeCallback, &s);
    }
    bool InputHint(const char* label, const char* hint, std::string& s, ImGuiInputTextFlags flags = 0) {
        return ImGui::InputTextWithHint(label, hint, s.data(), s.capacity() + 1, flags | ImGuiInputTextFlags_CallbackResize, ResizeCallback, &s);
    }
    std::string Utf8(const fs::path& p) { auto s = p.generic_u8string(); return std::string(s.begin(), s.end()); }

    // {name} placeholders in a text (not {@key}, {=expr}, {#rrggbb}, {b} markup)
    std::set<std::string> Placeholders(const std::string& s) {
        std::set<std::string> out;
        for (size_t i = 0; (i = s.find('{', i)) != std::string::npos; i++) {
            const size_t e = s.find('}', i);
            if (e == std::string::npos) break;
            const std::string name = s.substr(i + 1, e - i - 1);
            if (!name.empty() && name[0] != '@' && name[0] != '=' && name[0] != '#' && name[0] != '/' && name != "b" && name != "i"
                && std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '_'; }))
                out.insert(name);
        }
        return out;
    }
    std::string OneLine(std::string s, size_t max = 80) {
        for (char& c : s) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        if (s.size() > max) { s.resize(max); while (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0x80) s.pop_back(); if (!s.empty()) s.pop_back(); s += "..."; }
        return s;
    }
}

StringTableEditor::StringTableEditor(std::string assetDir) : m_AssetDir(std::move(assetDir)) {}

bool StringTableEditor::ValidKey(const std::string& key) {
    return !key.empty() && std::all_of(key.begin(), key.end(), [](char c) {
        return std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == ':';
    });
}

std::vector<std::string> StringTableEditor::Categories(const std::string& lang) {
    static const char* order[] = { "zero", "one", "two", "few", "many", "other" };
    std::set<std::string> used;
    for (int n = 0; n <= 1000; n++) used.insert(Engine::Localization::PluralCategory(lang, (double)n));
    for (double f : { 0.5, 1.5, 2.5, 5.5, 0.1, 1.1, 2.1 }) used.insert(Engine::Localization::PluralCategory(lang, f));
    std::vector<std::string> out;
    for (const char* c : order) if (used.count(c)) out.push_back(c);
    return out;
}

// ------------------------------------------------------------------ files
void StringTableEditor::EnsureLoaded() {
    if (m_Loaded) return;
    m_Loaded = true;
    m_Tables.clear();
    m_Default = "en";
    {   // project.json "language" = the default table
        std::ifstream p(fs::u8path(m_AssetDir + "../project.json"));
        if (p) {
            nlohmann::json j = nlohmann::json::parse(p, nullptr, false);
            if (j.is_object() && j.value("language", std::string()) != "") m_Default = j["language"].get<std::string>();
        }
    }
    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto& f : fs::directory_iterator(fs::u8path(m_AssetDir + "Localization"), ec))
        if (f.is_regular_file() && f.path().extension() == ".json") files.push_back(f.path());
    std::sort(files.begin(), files.end());
    for (const auto& path : files) {
        std::ifstream in(path, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        Table t;
        t.Code = Utf8(path.stem());
        t.File = Utf8(path);
        t.SavedText = ss.str();
        ojson j = ojson::parse(t.SavedText, nullptr, false);
        if (j.is_discarded() || !j.is_object()) { ENGINE_WARN("String Tables: {} isn't valid JSON; left out", t.File); continue; }
        t.Name = j.value("name", std::string());
        if (j.contains("strings") && j["strings"].is_object()) t.Strings = j["strings"];
        {   // blank lines between groups of keys: kept where they were
            std::istringstream lines(t.SavedText);
            std::string line;
            bool blank = false;
            while (std::getline(lines, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const size_t q = line.find_first_not_of(" \t");
                if (q == std::string::npos) { blank = true; continue; }
                if (blank && line[q] == '"') {
                    const nlohmann::json key = nlohmann::json::parse(line.substr(q, line.find("\":", q) + 1 - q), nullptr, false);
                    if (key.is_string()) t.GapBefore.insert(key.get<std::string>());
                }
                blank = false;
            }
        }
        m_Tables.push_back(std::move(t));
    }
    RebuildKeys();
    m_Undo = { StateText() };
    m_UndoAt = 0;
}

void StringTableEditor::Reload() {
    m_Loaded = false;
    EnsureLoaded();
}

// The files' own layout: one key a line, plural forms on one line, in their order
std::string StringTableEditor::Serialize(const Table& t) const {
    auto str = [](const std::string& s) { return nlohmann::json(s).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace); };
    std::string out = "{\n  \"name\": " + str(t.Name) + ",\n  \"strings\": {\n";
    size_t i = 0;
    for (auto it = t.Strings.begin(); it != t.Strings.end(); ++it, ++i) {
        if (i > 0 && t.GapBefore.count(it.key())) out += "\n";
        out += "    " + str(it.key()) + ": ";
        if (it->is_string()) out += str(it->get<std::string>());
        else if (it->is_object()) {
            out += "{ ";
            size_t k = 0;
            for (auto f = it->begin(); f != it->end(); ++f, ++k)
                out += (k ? ", " : "") + str(f.key()) + ": " + (f->is_string() ? str(f->get<std::string>()) : f->dump());
            out += " }";
        }
        else out += it->dump();
        out += i + 1 < t.Strings.size() ? ",\n" : "\n";
    }
    out += "  }\n}\n";
    return out;
}

bool StringTableEditor::IsDirty() const {
    for (const Table& t : m_Tables) if (Serialize(t) != t.SavedText) {
        // a file written with CRLF reads the same: compare without them
        std::string a = Serialize(t), b = t.SavedText;
        b.erase(std::remove(b.begin(), b.end(), '\r'), b.end());
        if (a != b) return true;
    }
    return false;
}

bool StringTableEditor::Save() {
    EnsureLoaded();
    bool ok = true;
    int written = 0;
    fs::create_directories(fs::u8path(m_AssetDir + "Localization"));
    for (Table& t : m_Tables) {
        const std::string text = Serialize(t);
        std::string saved = t.SavedText;
        saved.erase(std::remove(saved.begin(), saved.end(), '\r'), saved.end());
        if (text == saved && !t.SavedText.empty()) continue;
        const fs::path path = fs::u8path(t.File), tmp = fs::u8path(t.File + ".tmp");
        {
            std::ofstream out(tmp, std::ios::binary);
            out << text;
            if (!out) { ENGINE_ERROR("String Tables: can't write {}", t.File); ok = false; continue; }
        }
        std::error_code ec;
        fs::rename(tmp, path, ec);
        if (ec) { ENGINE_ERROR("String Tables: can't replace {} ({})", t.File, ec.message()); ok = false; continue; }
        t.SavedText = text;
        written++;
    }
    if (written) ENGINE_INFO("String Tables: saved {} table(s)", written);
    if (OnSaved) OnSaved();
    return ok;
}

// ------------------------------------------------------------------ model
StringTableEditor::Table* StringTableEditor::Find(const std::string& lang) {
    for (Table& t : m_Tables) if (t.Code == lang) return &t;
    return nullptr;
}

const StringTableEditor::Table* StringTableEditor::DefaultTable() const {
    for (const Table& t : m_Tables) if (t.Code == m_Default) return &t;
    return m_Tables.empty() ? nullptr : &m_Tables[0];
}

void StringTableEditor::RebuildKeys() {
    m_Keys.clear();
    std::set<std::string> seen;
    auto add = [&](const Table& t) { for (auto it = t.Strings.begin(); it != t.Strings.end(); ++it) if (seen.insert(it.key()).second) m_Keys.push_back(it.key()); };
    if (const Table* d = DefaultTable()) add(*d);
    for (const Table& t : m_Tables) add(t);
}

const std::vector<std::string>& StringTableEditor::Keys() { EnsureLoaded(); return m_Keys; }

std::vector<std::string> StringTableEditor::Languages() {
    EnsureLoaded();
    std::vector<std::string> out;
    for (const Table& t : m_Tables) out.push_back(t.Code);
    return out;
}

bool StringTableEditor::AddKey(const std::string& key) {
    EnsureLoaded();
    if (!ValidKey(key) || std::find(m_Keys.begin(), m_Keys.end(), key) != m_Keys.end()) return false;
    Table* d = Find(m_Default);
    if (!d && !m_Tables.empty()) d = &m_Tables[0];
    if (!d) return false;
    d->Strings[key] = "";
    RebuildKeys();
    return true;
}

bool StringTableEditor::RenameKey(const std::string& from, const std::string& to) {
    EnsureLoaded();
    if (from == to || !ValidKey(to) || std::find(m_Keys.begin(), m_Keys.end(), to) != m_Keys.end()) return false;
    bool any = false;
    for (Table& t : m_Tables) {
        if (!t.Strings.contains(from)) continue;
        if (t.GapBefore.erase(from)) t.GapBefore.insert(to);
        ojson renamed = ojson::object();               // keep the key's place in the file
        for (auto it = t.Strings.begin(); it != t.Strings.end(); ++it) renamed[it.key() == from ? to : it.key()] = *it;
        t.Strings = std::move(renamed);
        any = true;
    }
    if (any) { RebuildKeys(); if (m_Selected == from) { m_Selected = to; m_RenameBuf = to; } }
    return any;
}

bool StringTableEditor::DeleteKey(const std::string& key) {
    EnsureLoaded();
    bool any = false;
    for (Table& t : m_Tables) if (t.Strings.contains(key)) { t.Strings.erase(key); any = true; }
    if (any) { RebuildKeys(); if (m_Selected == key) m_Selected.clear(); }
    return any;
}

bool StringTableEditor::AddLanguage(const std::string& code, const std::string& name) {
    EnsureLoaded();
    if (code.empty() || Find(code) || !std::all_of(code.begin(), code.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '-' || c == '_'; }))
        return false;
    Table t;
    t.Code = code;
    t.Name = name.empty() ? code : name;
    t.File = m_AssetDir + "Localization/" + code + ".json";
    m_Tables.push_back(std::move(t));
    std::sort(m_Tables.begin(), m_Tables.end(), [](const Table& a, const Table& b) { return a.Code < b.Code; });
    return true;
}

bool StringTableEditor::Has(const std::string& lang, const std::string& key) {
    EnsureLoaded();
    const Table* t = Find(lang);
    return t && t->Strings.contains(key);
}

std::string StringTableEditor::Text(const std::string& lang, const std::string& key) {
    EnsureLoaded();
    const Table* t = Find(lang);
    if (!t || !t->Strings.contains(key)) return {};
    const ojson& v = t->Strings[key];
    if (v.is_string()) return v.get<std::string>();
    if (v.is_object()) {
        if (v.contains("other") && v["other"].is_string()) return v["other"].get<std::string>();
        for (auto& [k, f] : v.items()) if (f.is_string()) return f.get<std::string>();
    }
    return {};
}

void StringTableEditor::SetText(const std::string& lang, const std::string& key, const std::string& text) {
    EnsureLoaded();
    Table* t = Find(lang);
    if (!t) return;
    if (text.empty() && lang != m_Default) { t->Strings.erase(key); RebuildKeys(); return; }   // missing again
    t->Strings[key] = text;
    RebuildKeys();
}

bool StringTableEditor::IsPlural(const std::string& key) {
    EnsureLoaded();
    for (Table& t : m_Tables) if (t.Strings.contains(key) && t.Strings[key].is_object()) return true;
    return false;
}

void StringTableEditor::SetPlural(const std::string& key, bool plural) {
    EnsureLoaded();
    for (Table& t : m_Tables) {
        if (!t.Strings.contains(key)) continue;
        ojson& v = t.Strings[key];
        if (plural && v.is_string()) {
            const std::string text = v.get<std::string>();
            ojson forms = ojson::object();
            for (const std::string& c : Categories(t.Code)) forms[c] = text;
            v = forms;
        }
        else if (!plural && v.is_object()) v = Text(t.Code, key);
    }
}

std::string StringTableEditor::Form(const std::string& lang, const std::string& key, const std::string& category) {
    EnsureLoaded();
    const Table* t = Find(lang);
    if (!t || !t->Strings.contains(key)) return {};
    const ojson& v = t->Strings[key];
    if (v.is_object() && v.contains(category) && v[category].is_string()) return v[category].get<std::string>();
    return {};
}

void StringTableEditor::SetForm(const std::string& lang, const std::string& key, const std::string& category, const std::string& text) {
    EnsureLoaded();
    Table* t = Find(lang);
    if (!t) return;
    ojson& v = t->Strings[key];
    if (!v.is_object()) {               // missing or a plain text: becomes forms (the plain text in every category)
        const std::string was = v.is_string() ? v.get<std::string>() : std::string();
        v = ojson::object();
        for (const std::string& c : Categories(t->Code)) v[c] = was;
    }
    v[category] = text;
    RebuildKeys();
}

std::vector<std::string> StringTableEditor::Problems() {
    EnsureLoaded();
    std::vector<std::string> out;
    const Table* d = DefaultTable();
    for (const std::string& key : m_Keys) {
        std::set<std::string> want;
        if (d && d->Strings.contains(key)) {
            const ojson& v = d->Strings[key];
            if (v.is_string()) want = Placeholders(v.get<std::string>());
            else if (v.is_object()) for (auto& [c, f] : v.items()) if (f.is_string()) for (auto& p : Placeholders(f.get<std::string>())) want.insert(p);
        }
        else if (d) out.push_back(key + ": not in the default table (" + d->Code + ")");
        for (const Table& t : m_Tables) {
            if (!t.Strings.contains(key)) { out.push_back(key + ": missing in " + t.Code); continue; }
            const ojson& v = t.Strings[key];
            std::set<std::string> have;
            if (v.is_string()) {
                if (v.get<std::string>().empty()) out.push_back(key + ": empty in " + t.Code);
                have = Placeholders(v.get<std::string>());
            }
            else if (v.is_object()) {
                for (const std::string& c : Categories(t.Code))
                    if (!v.contains(c)) out.push_back(key + ": " + t.Code + " has no '" + c + "' form");
                for (auto& [c, f] : v.items()) if (f.is_string()) for (auto& p : Placeholders(f.get<std::string>())) have.insert(p);
            }
            if (d && &t != d && d->Strings.contains(key) && have != want) {
                std::string list;
                for (const auto& p : want) list += (list.empty() ? "{" : ", {") + p + "}";
                out.push_back(key + ": " + t.Code + "'s placeholders differ from " + d->Code + "'s (" + (list.empty() ? "none" : list) + ")");
            }
        }
    }
    return out;
}

// ------------------------------------------------------------------ undo
std::string StringTableEditor::StateText() const {
    nlohmann::json j = nlohmann::json::array();
    for (const Table& t : m_Tables) j.push_back({ t.Code, t.Name, t.File, t.Strings.dump() });
    return j.dump();
}

void StringTableEditor::RestoreState(const std::string& text) {
    const nlohmann::json j = nlohmann::json::parse(text);
    std::vector<Table> tables;
    for (const auto& e : j) {
        Table t;
        t.Code = e[0]; t.Name = e[1]; t.File = e[2];
        t.Strings = ojson::parse(e[3].get<std::string>());
        if (const Table* old = Find(t.Code)) { t.SavedText = old->SavedText; t.GapBefore = old->GapBefore; }
        tables.push_back(std::move(t));
    }
    m_Tables = std::move(tables);
    RebuildKeys();
}

void StringTableEditor::Commit() {
    EnsureLoaded();
    const std::string now = StateText();
    if (m_UndoAt >= 0 && m_Undo[m_UndoAt] == now) return;
    m_Undo.resize(m_UndoAt + 1);
    m_Undo.push_back(now);
    if (m_Undo.size() > 200) m_Undo.erase(m_Undo.begin());
    m_UndoAt = (int)m_Undo.size() - 1;
}

bool StringTableEditor::Undo() {
    Commit();
    if (m_UndoAt <= 0) return false;
    RestoreState(m_Undo[--m_UndoAt]);
    return true;
}

bool StringTableEditor::Redo() {
    if (m_UndoAt + 1 >= (int)m_Undo.size()) return false;
    RestoreState(m_Undo[++m_UndoAt]);
    return true;
}

void StringTableEditor::SelectKey(const std::string& key) {
    EnsureLoaded();
    m_Selected = key;
    m_RenameBuf = key;
}

// ------------------------------------------------------------------ window
std::string StringTableEditor::Preview(const Table& t, const std::string& key) const {
    const ojson& v = t.Strings[key];
    if (v.is_string()) return OneLine(v.get<std::string>());
    if (v.is_object()) {
        std::string s;
        for (auto& [c, f] : v.items()) s += (s.empty() ? "" : "  |  ") + c + ": " + (f.is_string() ? f.get<std::string>() : f.dump());
        return OneLine(s);
    }
    return v.dump();
}

void StringTableEditor::Draw(bool* open) {
    EnsureLoaded();
    ImGui::SetNextWindowSize(ImVec2(980, 640), ImGuiCond_FirstUseEver);
    const std::string title = std::string("String Tables") + (IsDirty() ? " *" : "") + "###StringTables";
    if (!ImGui::Begin(title.c_str(), open, ImGuiWindowFlags_MenuBar)) { m_Focused = false; ImGui::End(); return; }
    m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (m_Focused) {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) Save();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (io.KeyShift) Redo(); else Undo(); }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) Redo();
    }
    DrawMenuBar();
    if (!m_CsvStatus.empty()) {
        ImGui::TextWrapped("%s", m_CsvStatus.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("x##csv")) m_CsvStatus.clear();
    }

    // the key list and new keys
    ImGui::SetNextItemWidth(220.0f);
    InputHint("##search", "Search keys and texts", m_Search);
    ImGui::SameLine();
    ImGui::Checkbox("Missing only", &m_MissingOnly);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220.0f);
    if (m_FocusNewKey) { ImGui::SetKeyboardFocusHere(); m_FocusNewKey = false; }
    const bool enter = InputHint("##newkey", "new.key", m_NewKeyBuf, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button("+ Key") || enter) && !m_NewKeyBuf.empty()) {
        if (AddKey(m_NewKeyBuf)) { SelectKey(m_NewKeyBuf); m_NewKeyBuf.clear(); m_Error.clear(); Commit(); }
        else m_Error = ValidKey(m_NewKeyBuf) ? "'" + m_NewKeyBuf + "' is taken" : "a key is letters, digits, '.', '_', '-' and ':'";
    }
    ImGui::SetItemTooltip("Adds the key to the default table (%s); type the new key in the field first", m_Default.c_str());
    if (!m_Error.empty()) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", m_Error.c_str()); }

    const float bottom = m_Selected.empty() ? ImGui::GetFrameHeightWithSpacing() * 2.0f : 250.0f;
    ImGui::BeginChild("##table", ImVec2(0, -bottom), ImGuiChildFlags_None);
    DrawTable();
    ImGui::EndChild();
    if (!m_Selected.empty()) DrawSelected();
    else DrawProblems();
    DrawNewLanguage();
    ImGui::End();
    if (!ImGui::IsAnyItemActive()) Commit();
}

void StringTableEditor::DrawMenuBar() {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("Save", "Ctrl+S", false, IsDirty())) Save();
        if (ImGui::MenuItem("Revert", nullptr, false, IsDirty())) Reload();
        ImGui::Separator();
        if (ImGui::MenuItem("New Language...")) { m_AskNewLanguage = true; m_NewCode.clear(); m_NewName.clear(); }
        ImGui::Separator();
        const std::string defaultCsv = m_AssetDir + "../strings.csv";   // beside project.json (not shipped with the game)
        if (ImGui::MenuItem("Export CSV...")) {
            const std::string path = Platform::PickFile("Export the string tables", true, "CSV files", "*.csv", defaultCsv);
            if (!path.empty()) {
                const std::string csv = ExportCsv();
                std::ofstream out(fs::u8path(path), std::ios::binary);
                out << csv;
                m_CsvStatus = out ? "Exported " + std::to_string(m_Keys.size()) + " keys to " + path : "Couldn't write " + path;
            }
        }
        ImGui::SetItemTooltip("Every key and language as a spreadsheet for translators (UTF-8; plural keys as key#one, key#other...)");
        if (ImGui::MenuItem("Import CSV...")) {
            const std::string path = Platform::PickFile("Import a translated spreadsheet", false, "CSV files", "*.csv;*.txt", defaultCsv);
            if (!path.empty()) {
                std::ifstream in(fs::u8path(path), std::ios::binary);
                std::stringstream ss;
                ss << in.rdbuf();
                CsvResult r;
                if (!in) m_CsvStatus = "Couldn't read " + path;
                else if (!ImportCsv(ss.str(), r)) m_CsvStatus = "Not imported: " + (r.Problems.empty() ? std::string("?") : r.Problems[0]);
                else {
                    m_CsvStatus = "Imported " + std::to_string(r.Rows) + " rows: " + std::to_string(r.Changed) + " texts changed, " +
                                  std::to_string(r.KeysAdded) + " keys and " + std::to_string(r.LanguagesAdded) + " languages added" +
                                  (r.Problems.empty() ? std::string() : "; " + std::to_string(r.Problems.size()) + " skipped (see the Console)") +
                                  ". Save to keep it.";
                    for (const auto& p : r.Problems) ENGINE_WARN("String Tables import: {}", p);
                }
            }
        }
        ImGui::SetItemTooltip("Texts from a spreadsheet (as Export writes it): empty cells change nothing, new keys and language\n"
                              "columns are added. One undo step; Save writes the tables.");
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, m_UndoAt > 0)) Undo();
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, m_UndoAt + 1 < (int)m_Undo.size())) Redo();
        ImGui::Separator();
        if (ImGui::MenuItem("New Key")) m_FocusNewKey = true;
        if (ImGui::MenuItem("Delete Key", nullptr, false, !m_Selected.empty())) { DeleteKey(m_Selected); Commit(); }
        ImGui::EndMenu();
    }
    const size_t problems = Problems().size();
    ImGui::TextDisabled("  %zu keys, %zu languages%s", m_Keys.size(), m_Tables.size(),
        problems ? (", " + std::to_string(problems) + " problem(s)").c_str() : "");
    ImGui::EndMenuBar();
}

void StringTableEditor::DrawTable() {
    if (m_Tables.empty()) {
        ImGui::TextWrapped("No string tables yet (Assets/Localization/<code>.json). File > New Language makes one.");
        return;
    }
    std::string lower = m_Search;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    auto contains = [&](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        return s.find(lower) != std::string::npos;
    };
    std::vector<const std::string*> rows;
    for (const std::string& key : m_Keys) {
        bool missing = false, match = lower.empty() || contains(key);
        for (const Table& t : m_Tables) {
            if (!t.Strings.contains(key)) { missing = true; continue; }
            if (!match && contains(t.Strings[key].is_string() ? t.Strings[key].get<std::string>() : t.Strings[key].dump())) match = true;
        }
        if (match && (!m_MissingOnly || missing)) rows.push_back(&key);
    }
    const int columns = 1 + (int)m_Tables.size();
    if (!ImGui::BeginTable("##strings", columns, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
                           ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_SizingFixedFit)) return;
    ImGui::TableSetupScrollFreeze(1, 1);
    ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 200.0f);
    for (const Table& t : m_Tables) {
        const std::string head = t.Code + (t.Code == m_Default ? " (default)" : "") + (t.Name.empty() || t.Name == t.Code ? "" : "  " + t.Name);
        ImGui::TableSetupColumn(head.c_str(), ImGuiTableColumnFlags_WidthFixed, 260.0f);
    }
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin((int)rows.size());
    while (clipper.Step())
        for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; r++) {
            const std::string& key = *rows[r];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(key.c_str());
            if (ImGui::Selectable(key.c_str(), m_Selected == key, ImGuiSelectableFlags_SpanAllColumns)) SelectKey(key);
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem("Copy {@key}")) ImGui::SetClipboardText(("{@" + key + "}").c_str());
                if (ImGui::MenuItem("Delete")) { DeleteKey(key); Commit(); ImGui::EndPopup(); ImGui::PopID(); break; }
                ImGui::EndPopup();
            }
            for (size_t c = 0; c < m_Tables.size(); c++) {
                ImGui::TableSetColumnIndex((int)c + 1);
                const Table& t = m_Tables[c];
                if (!t.Strings.contains(key)) ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.38f, 1.0f), "(missing)");
                else {
                    const std::string p = Preview(t, key);
                    if (p.empty()) ImGui::TextDisabled("(empty)");
                    else ImGui::TextUnformatted(p.c_str());
                }
            }
            ImGui::PopID();
        }
    ImGui::EndTable();
}

void StringTableEditor::DrawSelected() {
    if (std::find(m_Keys.begin(), m_Keys.end(), m_Selected) == m_Keys.end()) { m_Selected.clear(); return; }
    ImGui::Separator();
    ImGui::BeginChild("##selected", ImVec2(0, 0), ImGuiChildFlags_None);
    const std::string key = m_Selected;
    ImGui::SetNextItemWidth(320.0f);
    InputString("Key", m_RenameBuf);
    if (ImGui::IsItemDeactivatedAfterEdit() && m_RenameBuf != key) {
        if (!RenameKey(key, m_RenameBuf)) { m_Error = "can't rename to '" + m_RenameBuf + "'"; m_RenameBuf = key; }
        else Commit();
    }
    ImGui::SetItemTooltip("Renamed in every table. Text that uses it ({@%s}, loc.get) keeps the old name: change those too.", key.c_str());
    ImGui::SameLine();
    bool plural = IsPlural(key);
    if (ImGui::Checkbox("Plural", &plural)) { SetPlural(key, plural); Commit(); }
    ImGui::SetItemTooltip("A text per plural form (loc.plural(key, n), {n} = the number); each language has its own forms");
    ImGui::SameLine();
    if (ImGui::Button("Delete key")) { DeleteKey(key); Commit(); ImGui::EndChild(); return; }
    ImGui::SameLine();
    if (ImGui::Button("Close")) { m_Selected.clear(); ImGui::EndChild(); return; }

    for (Table& t : m_Tables) {
        ImGui::PushID(t.Code.c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%s", t.Code.c_str());
        if (!t.Strings.contains(key)) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.38f, 1.0f), "missing"); }
        if (plural) {
            for (const std::string& c : Categories(t.Code)) {
                m_EditBuf = Form(t.Code, key, c);
                ImGui::Indent();
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%-5s", c.c_str());
                ImGui::SameLine(90.0f);
                ImGui::PushID(c.c_str());
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (InputString("##form", m_EditBuf)) SetForm(t.Code, key, c, m_EditBuf);
                ImGui::PopID();
                ImGui::Unindent();
            }
        }
        else {
            m_EditBuf = Text(t.Code, key);
            ImGui::SameLine(90.0f);
            if (InputString("##text", m_EditBuf, true, 1.6f)) SetText(t.Code, key, m_EditBuf);
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

void StringTableEditor::DrawProblems() {
    const auto problems = Problems();
    if (problems.empty()) { ImGui::TextDisabled("No problems: every key is in every table."); return; }
    if (ImGui::BeginCombo("##problems", (std::to_string(problems.size()) + " problem(s): " + problems[0]).c_str(), ImGuiComboFlags_HeightLarge)) {
        for (const auto& p : problems)
            if (ImGui::Selectable(p.c_str())) SelectKey(p.substr(0, p.find(':')));
        ImGui::EndCombo();
    }
}

void StringTableEditor::DrawNewLanguage() {
    if (m_AskNewLanguage) { ImGui::OpenPopup("New Language"); m_AskNewLanguage = false; }
    if (!ImGui::BeginPopupModal("New Language", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted("A new table, Assets/Localization/<code>.json (written on Save).");
    ImGui::SetNextItemWidth(160.0f);
    InputString("Code (de, pt-BR, sr-Latn)", m_NewCode);
    ImGui::SetNextItemWidth(160.0f);
    InputString("Name (shown in menus)", m_NewName);
    if (ImGui::Button("Add", ImVec2(110, 0))) {
        if (AddLanguage(m_NewCode, m_NewName)) { Commit(); ImGui::CloseCurrentPopup(); m_Error.clear(); }
        else m_Error = "'" + m_NewCode + "' is taken or not a language code";
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(110, 0))) ImGui::CloseCurrentPopup();
    if (!m_Error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", m_Error.c_str());
    ImGui::EndPopup();
}

// ------------------------------------------------------------------ CSV (translators' spreadsheets)
namespace {
    std::string CsvCell(const std::string& s) {
        if (s.find_first_of(",;\t\"\r\n") == std::string::npos && (s.empty() || (s.front() != ' ' && s.back() != ' '))) return s;
        std::string out = "\"";
        for (char c : s) { if (c == '"') out += '"'; out += c; }
        return out + "\"";
    }
    bool IsCategory(const std::string& c) {
        return c == "zero" || c == "one" || c == "two" || c == "few" || c == "many" || c == "other";
    }
}

std::vector<std::vector<std::string>> StringTableEditor::ParseCsv(const std::string& input) {
    std::string text = input;
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);              // the BOM
    // the separator: the first of , ; tab outside quotes on the header line
    char sep = ',';
    for (char c : text) {
        if (c == '\n' || c == '"') break;
        if (c == ',' || c == ';' || c == '\t') { sep = c; break; }
    }
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row;
    std::string cell;
    bool quoted = false, any = false;
    for (size_t i = 0; i < text.size(); i++) {
        const char c = text[i];
        if (quoted) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') { cell += '"'; i++; }
                else quoted = false;
            }
            else cell += c;
            continue;
        }
        if (c == '"') { quoted = true; any = true; }
        else if (c == sep) { row.push_back(std::move(cell)); cell.clear(); any = true; }
        else if (c == '\r') {}
        else if (c == '\n') {
            if (any || !cell.empty()) { row.push_back(std::move(cell)); rows.push_back(std::move(row)); }
            row.clear(); cell.clear(); any = false;
        }
        else { cell += c; any = true; }
    }
    if (any || !cell.empty()) { row.push_back(std::move(cell)); rows.push_back(std::move(row)); }
    return rows;
}

std::string StringTableEditor::ExportCsv() {
    EnsureLoaded();
    std::vector<const Table*> cols;
    if (const Table* d = Find(m_Default)) cols.push_back(d);
    for (const Table& t : m_Tables) if (t.Code != m_Default) cols.push_back(&t);
    std::string out = "\xEF\xBB\xBF" "key";
    for (const Table* t : cols) out += "," + CsvCell(t->Code);
    out += "\r\n@name";
    for (const Table* t : cols) out += "," + CsvCell(t->Name);
    out += "\r\n";
    static const char* order[] = { "zero", "one", "two", "few", "many", "other" };
    for (const std::string& key : m_Keys) {
        if (!IsPlural(key)) {
            out += CsvCell(key);
            for (const Table* t : cols) out += "," + CsvCell(t->Strings.contains(key) && t->Strings[key].is_string() ? t->Strings[key].get<std::string>() : std::string());
            out += "\r\n";
            continue;
        }
        std::set<std::string> cats;             // every category a language with this key uses
        for (const Table* t : cols) if (t->Strings.contains(key)) for (const std::string& c : Categories(t->Code)) cats.insert(c);
        for (const char* c : order) {
            if (!cats.count(c)) continue;
            out += CsvCell(key + "#" + c);
            for (const Table* t : cols) {
                std::string v;
                if (t->Strings.contains(key)) {
                    const ojson& j = t->Strings[key];
                    if (j.is_object() && j.contains(c) && j[c].is_string()) v = j[c].get<std::string>();
                    else if (j.is_string() && std::string(c) == "other") v = j.get<std::string>();
                }
                out += "," + CsvCell(v);
            }
            out += "\r\n";
        }
    }
    return out;
}

bool StringTableEditor::ImportCsv(const std::string& text, CsvResult& r) {
    EnsureLoaded();
    r = CsvResult{};
    const auto rows = ParseCsv(text);
    if (rows.empty() || rows[0].empty()) { r.Problems.push_back("empty file"); return false; }
    std::string head = rows[0][0];
    std::transform(head.begin(), head.end(), head.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (head != "key") { r.Problems.push_back("the first cell must be \"key\" (the header row: key, then language codes)"); return false; }
    // the language columns (an empty or bad header cell skips its column)
    std::vector<std::string> codes;
    std::map<std::string, std::string> names;
    for (const auto& row : rows) if (!row.empty() && row[0] == "@name")
        for (size_t c = 1; c < row.size() && c < rows[0].size(); c++) names[rows[0][c]] = row[c];
    for (size_t c = 1; c < rows[0].size(); c++) {
        std::string code = rows[0][c];
        while (!code.empty() && code.back() == ' ') code.pop_back();
        while (!code.empty() && code.front() == ' ') code.erase(0, 1);
        if (code.empty()) { codes.push_back(""); continue; }
        if (!Find(code)) {
            if (AddLanguage(code, names.count(rows[0][c]) ? names[rows[0][c]] : code)) r.LanguagesAdded++;
            else { r.Problems.push_back("column " + std::to_string(c + 1) + ": \"" + code + "\" isn't a language code"); code.clear(); }
        }
        codes.push_back(code);
    }
    for (size_t i = 1; i < rows.size(); i++) {
        const auto& row = rows[i];
        if (row.empty() || row[0].empty()) continue;
        if (row[0] == "@name") {
            for (size_t c = 1; c < row.size() && c - 1 < codes.size(); c++)
                if (Table* t = Find(codes[c - 1]); t && !row[c].empty() && t->Name != row[c]) { t->Name = row[c]; r.Changed++; }
            continue;
        }
        r.Rows++;
        std::string key = row[0], cat;
        if (const size_t hash = key.find('#'); hash != std::string::npos) { cat = key.substr(hash + 1); key = key.substr(0, hash); }
        if (!ValidKey(key)) { r.Problems.push_back("row " + std::to_string(i + 1) + ": \"" + row[0] + "\" isn't a valid key"); continue; }
        if (!cat.empty() && !IsCategory(cat)) { r.Problems.push_back("row " + std::to_string(i + 1) + ": \"" + cat + "\" isn't a plural category"); continue; }
        if (std::find(m_Keys.begin(), m_Keys.end(), key) == m_Keys.end()) { if (AddKey(key)) r.KeysAdded++; }
        for (size_t c = 1; c < row.size() && c - 1 < codes.size(); c++) {
            const std::string& code = codes[c - 1];
            if (code.empty() || row[c].empty()) continue;
            if (cat.empty()) {
                if (IsPlural(key)) { if (Form(code, key, "other") != row[c]) { SetForm(code, key, "other", row[c]); r.Changed++; } }
                else if (!Has(code, key) || Text(code, key) != row[c]) { SetText(code, key, row[c]); r.Changed++; }
            }
            else {
                const auto cats = Categories(code);
                if (std::find(cats.begin(), cats.end(), cat) == cats.end()) continue;   // not a form this language has
                if (!IsPlural(key)) SetPlural(key, true);
                if (Form(code, key, cat) != row[c]) { SetForm(code, key, cat, row[c]); r.Changed++; }
            }
        }
    }
    RebuildKeys();
    Commit();
    return true;
}

// ------------------------------------------------------------------ self-test (MDB_STRINGS_TEST=1, Scripts/strings_test.lua)
int RunStringTableSelfTest(const std::string& projectRoot, const std::string& projectAssets) {
    int pass = 0, fail = 0;
    auto check = [&](const char* name, bool ok, const std::string& detail = {}) {
        (ok ? pass : fail)++;
        ENGINE_INFO("strings_test: {} {}{}", ok ? "PASS" : "FAIL", name, detail.empty() ? std::string() : "  (" + detail + ")");
    };
    const std::string scratch = projectRoot + "Library/strings_test", root = scratch + "/Assets/";
    std::error_code ec;
    fs::remove_all(fs::u8path(scratch), ec);
    fs::create_directories(fs::u8path(root + "Localization"), ec);
    {
        std::ofstream en(fs::u8path(root + "Localization/en.json"), std::ios::binary);
        en << "{\n  \"name\": \"English\",\n  \"strings\": {\n    \"a\": \"Hello, {name}!\",\n"
              "    \"items\": { \"one\": \"{n} item\", \"other\": \"{n} items\" },\n    \"z.last\": \"Last\"\n  }\n}\n";
        std::ofstream sr(fs::u8path(root + "Localization/sr.json"), std::ios::binary);
        sr << "{\n  \"name\": \"Srpski\",\n  \"strings\": {\n    \"a\": \"Zdravo, {name}!\",\n    \"z.last\": \"Poslednji\"\n  }\n}\n";
    }
    {
        StringTableEditor ed(root);
        const auto langs = ed.Languages();
        check("two tables read", langs.size() == 2 && langs[0] == "en" && langs[1] == "sr");
        check("keys in the default table's order", ed.Keys().size() == 3 && ed.Keys()[0] == "a" && ed.Keys()[1] == "items");
        check("unchanged tables aren't dirty (same layout)", !ed.IsDirty());
        check("a missing text", !ed.Has("sr", "items") && ed.Has("en", "items"));
        auto problems = ed.Problems();
        check("problems: missing in sr", std::find(problems.begin(), problems.end(), "items: missing in sr") != problems.end(),
              std::to_string(problems.size()));
        check("plural categories", StringTableEditor::Categories("sr") == std::vector<std::string>{ "one", "few", "other" } &&
              StringTableEditor::Categories("en") == std::vector<std::string>{ "one", "other" } &&
              StringTableEditor::Categories("ja") == std::vector<std::string>{ "other" });
        ed.SetForm("sr", "items", "one", "{n} stvar");
        ed.SetForm("sr", "items", "few", "{n} stvari");
        ed.SetForm("sr", "items", "other", "{n} stvari");
        ed.Commit();
        check("plural forms set", ed.Form("sr", "items", "few") == "{n} stvari" && ed.IsPlural("items"));
        check("add key", ed.AddKey("b.c") && !ed.AddKey("bad key") && !ed.AddKey("a") && ed.Has("en", "b.c"));
        check("rename keeps the place", ed.RenameKey("a", "greeting") && ed.Keys()[0] == "greeting" && ed.Has("sr", "greeting") && !ed.Has("sr", "a"));
        ed.Commit();
        ed.SetText("sr", "greeting", "Zdravo, {ime}!");
        ed.Commit();
        problems = ed.Problems();
        check("placeholder mismatch found", std::any_of(problems.begin(), problems.end(),
              [](const std::string& p) { return p.rfind("greeting: sr's placeholders", 0) == 0; }));
        check("undo", ed.Undo() && ed.Text("sr", "greeting") == "Zdravo, {name}!");
        check("redo", ed.Redo() && ed.Text("sr", "greeting") == "Zdravo, {ime}!");
        ed.Undo();
        ed.SetText("en", "b.c", "One thing");
        ed.SetPlural("b.c", true);
        check("make plural", ed.IsPlural("b.c") && ed.Form("en", "b.c", "one") == "One thing" && ed.Form("en", "b.c", "other") == "One thing");
        ed.SetPlural("b.c", false);
        check("back to one text", !ed.IsPlural("b.c") && ed.Text("en", "b.c") == "One thing");
        check("delete key", ed.DeleteKey("z.last") && !ed.Has("en", "z.last") && !ed.Has("sr", "z.last"));
        check("add language", ed.AddLanguage("de", "Deutsch") && !ed.AddLanguage("de", "x") && ed.Languages().size() == 3);
        ed.SetText("de", "greeting", "Hallo, {name}!");
        ed.Commit();
        check("dirty after edits", ed.IsDirty());
        check("saved", ed.Save() && !ed.IsDirty() && fs::exists(fs::u8path(root + "Localization/de.json")));
        StringTableEditor again(root);
        check("read back the same", again.Keys() == ed.Keys() && again.Text("sr", "items") == "{n} stvari" &&
              again.Form("sr", "items", "one") == "{n} stvar" && again.Text("de", "greeting") == "Hallo, {name}!" && !again.IsDirty());

        // CSV: export, read back unchanged, then a translator's edited file
        const std::string csv = again.ExportCsv();
        const auto rows = StringTableEditor::ParseCsv(csv);
        check("CSV export: BOM, the default language first", csv.rfind("\xEF\xBB\xBFkey,en,de,sr\r\n@name,English,Deutsch,Srpski\r\n", 0) == 0,
              csv.substr(0, 60));
        bool forms = false;
        for (const auto& r : rows) if (r.size() == 4 && r[0] == "items#few" && r[3] == "{n} stvari" && r[1].empty()) forms = true;
        check("CSV export: a plural key a row per category (empty where a language hasn't it)", forms);
        StringTableEditor::CsvResult res;
        check("CSV round trip changes nothing", again.ImportCsv(csv, res) && res.Changed == 0 && res.KeysAdded == 0 && res.Problems.empty() &&
              !again.IsDirty(), std::to_string(res.Changed) + " changed");
        const std::string edited =
            "key;en;sr;fr\n@name;;;Fran\xC3\xA7" "ais\n"
            "greeting;;\"Zdravo, \"\"{name}\"\"!\";\"Bonjour, {name}!\"\n"
            "new.key;\"Line one, with a comma\nline two\";;\n"
            "items#few;;{n} predmeta;\n"
            "bad key;x;;\n";
        check("CSV import (';', quotes, line breaks)", again.ImportCsv(edited, res) && res.Rows == 4 && res.LanguagesAdded == 1 &&
              res.KeysAdded == 1 && res.Problems.size() == 1, std::to_string(res.Rows) + " rows, " + std::to_string(res.Problems.size()) + " problems");
        check("imported texts", again.Text("sr", "greeting") == "Zdravo, \"{name}\"!" && again.Text("fr", "greeting") == "Bonjour, {name}!" &&
              again.Text("en", "new.key") == "Line one, with a comma\nline two" && again.Form("sr", "items", "few") == "{n} predmeta");
        check("empty cells leave texts alone", again.Text("en", "greeting") == "Hello, {name}!" &&
              again.Form("sr", "items", "one") == "{n} stvar");
        check("a new language column makes a table, named by @name", again.Languages().size() == 4 &&
              again.ExportCsv().find("@name,English,Deutsch,Fran\xC3\xA7" "ais,Srpski\r\n") != std::string::npos);
        check("one undo step", again.Undo() && !again.Has("en", "new.key") && again.Languages().size() == 3 && again.Text("sr", "greeting") == "Zdravo, {name}!");
        check("no key header: refused", !again.ImportCsv("name,en\nx,y\n", res) && !res.Problems.empty());
    }
    auto& loc = Engine::Localization::Get();
    const std::string language = loc.Language();
    loc.Load(root);
    loc.SetLanguage("sr");
    const std::string* g = loc.Find("greeting");
    const std::string* few = loc.FindPlural("items", 3);
    check("the game reads them", g && *g == "Zdravo, {name}!" && few && *few == "{n} stvari", g ? *g : std::string("none"));
    loc.Load(projectAssets);
    loc.SetLanguage(language);
    check("project tables back", loc.Find("menu.resume") != nullptr);
    fs::remove_all(fs::u8path(scratch), ec);
    ENGINE_INFO("strings_test: editor checks {} passed, {} failed", pass, fail);
    return fail;
}
