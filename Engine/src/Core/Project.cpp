#include "Core/Project.h"
#include "Core/InputMap.h"

#include <nlohmann/json.hpp>
#include <filesystem>
#include <algorithm>
#include <fstream>

namespace fs = std::filesystem;

namespace Engine {

    std::string Project::Normalize(const std::string& folder) {
        std::error_code ec;
        fs::path p = fs::absolute(fs::u8path(folder), ec).lexically_normal();
        std::string s = PathString(p);
        while (s.size() > 3 && s.back() == '/') s.pop_back();     // "D:/x/" -> "D:/x" (keep "D:/")
        if (s.empty() || s.back() != '/') s += '/';
        return s;
    }

    bool Project::IsProject(const std::string& folder) {
        std::error_code ec;
        return !folder.empty() && fs::is_regular_file(fs::u8path(Normalize(folder) + "project.json"), ec);
    }

    bool Project::Load(const std::string& folder, Project& out, std::string* error) {
        Project p;
        p.Root = Normalize(folder);
        std::ifstream in(fs::u8path(p.File()));
        if (!in) { if (error) *error = "no project.json in " + p.Root; return false; }
        try {
            nlohmann::json j;
            in >> j;
            p.Title = j.value("title", p.Title);
            p.Scene = j.value("scene", p.Scene);
            p.Width = j.value("width", p.Width);
            p.Height = j.value("height", p.Height);
            p.Fullscreen = j.value("fullscreen", p.Fullscreen);
            p.VSync = j.value("vsync", p.VSync);
            p.Renderer = j.value("renderer", p.Renderer);
            if (p.Renderer != "opengl" && p.Renderer != "vulkan") p.Renderer = "opengl";
            if (j.contains("exclude") && j["exclude"].is_array())
                for (const auto& e : j["exclude"]) if (e.is_string()) p.Exclude.push_back(e.get<std::string>());
            if (j.contains("include") && j["include"].is_array())
                for (const auto& e : j["include"]) if (e.is_string()) p.Include.push_back(e.get<std::string>());
            p.AllAssets = j.value("allAssets", false);
            p.Mods = j.value("mods", false);
            p.Profile = j.value("profile", std::string());
            if (j.contains("profiles") && j["profiles"].is_object())
                for (auto it = j["profiles"].begin(); it != j["profiles"].end(); ++it) {
                    if (!it.value().is_object()) continue;
                    const auto& o = it.value();
                    BuildProfile bp;
                    bp.Name = it.key();
                    bp.Title = o.value("title", std::string());
                    bp.Scene = o.value("scene", std::string());
                    if (o.contains("exclude") && o["exclude"].is_array())
                        for (const auto& e : o["exclude"]) if (e.is_string()) bp.Exclude.push_back(e.get<std::string>());
                    if (o.contains("include") && o["include"].is_array())
                        for (const auto& e : o["include"]) if (e.is_string()) bp.Include.push_back(e.get<std::string>());
                    if (o.contains("dlc")) {
                        if (o["dlc"].is_boolean()) bp.AllDlc = o["dlc"].get<bool>();
                        else if (o["dlc"].is_array()) {
                            bp.AllDlc = false;
                            for (const auto& e : o["dlc"]) if (e.is_string()) bp.Dlc.push_back(e.get<std::string>());
                        }
                    }
                    p.Profiles.push_back(std::move(bp));
                }
            p.WebTextures = j.value("webTextures", true);
            p.Language = j.value("language", std::string());
            if (j.contains("fonts") && j["fonts"].is_object()) {
                p.FontRegular = j["fonts"].value("regular", std::string());
                p.FontBold = j["fonts"].value("bold", std::string());
                p.FontCjk = j["fonts"].value("cjk", std::string());
                p.FontRtl = j["fonts"].value("rtl", std::string());
            }
            if (j.contains("loadingScreen") && j["loadingScreen"].is_object()) {
                const auto& l = j["loadingScreen"];
                LoadingScreen& ls = p.Loading;
                ls.Enabled = l.value("enabled", ls.Enabled);
                ls.Image = l.value("image", ls.Image);
                if (l.contains("color") && l["color"].is_array() && l["color"].size() == 3)
                    for (int i = 0; i < 3; i++) ls.Color[i] = l["color"][i].get<float>();
                ls.Text = l.value("text", ls.Text);
                ls.Bar = l.value("bar", ls.Bar);
                ls.Delay = std::max(l.value("delay", ls.Delay), 0.0f);
                ls.MinTime = std::max(l.value("minTime", ls.MinTime), 0.0f);
                ls.Fade = std::max(l.value("fade", ls.Fade), 0.0f);
            }
            if (j.contains("online") && j["online"].is_object()) {
                const auto& o = j["online"];
                OnlineOptions& op = p.Online;
                op.Steam = o.value("steam", op.Steam);
                op.AppId = o.value("appId", op.AppId);
                op.SteamDll = o.value("steamDll", op.SteamDll);
                op.RestartViaSteam = o.value("restartViaSteam", op.RestartViaSteam);
                op.AppIdFile = o.value("appIdFile", op.AppIdFile);
                op.CloudSaves = o.value("cloudSaves", op.CloudSaves);
                op.PauseOnOverlay = o.value("pauseOnOverlay", op.PauseOnOverlay);
                op.Toasts = o.value("toasts", op.Toasts);
            }
        }
        catch (const std::exception& ex) {
            if (error) *error = p.File() + " is malformed: " + ex.what();
            return false;
        }
        out = std::move(p);
        return true;
    }

    bool Project::Save(std::string* error) const {
        nlohmann::ordered_json j;
        j["title"] = Title;
        j["scene"] = Scene;
        j["width"] = Width;
        j["height"] = Height;
        j["fullscreen"] = Fullscreen;
        j["vsync"] = VSync;
        if (Renderer != "opengl") j["renderer"] = Renderer;
        j["exclude"] = Exclude;
        if (!Include.empty()) j["include"] = Include;
        if (AllAssets) j["allAssets"] = true;
        if (Mods) j["mods"] = true;
        if (!Profile.empty()) j["profile"] = Profile;
        if (!Profiles.empty()) {
            nlohmann::ordered_json ps = nlohmann::ordered_json::object();
            for (const BuildProfile& bp : Profiles) {
                nlohmann::ordered_json o = nlohmann::ordered_json::object();
                if (!bp.Title.empty()) o["title"] = bp.Title;
                if (!bp.Scene.empty()) o["scene"] = bp.Scene;
                if (!bp.Exclude.empty()) o["exclude"] = bp.Exclude;
                if (!bp.Include.empty()) o["include"] = bp.Include;
                if (!bp.AllDlc) o["dlc"] = bp.Dlc;     // [] = none
                ps[bp.Name] = o;
            }
            j["profiles"] = ps;
        }
        if (!WebTextures) j["webTextures"] = false;
        if (!Language.empty()) j["language"] = Language;
        if (!FontRegular.empty() || !FontBold.empty() || !FontCjk.empty() || !FontRtl.empty()) {
            j["fonts"] = nlohmann::json::object();
            if (!FontRegular.empty()) j["fonts"]["regular"] = FontRegular;
            if (!FontBold.empty()) j["fonts"]["bold"] = FontBold;
            if (!FontCjk.empty()) j["fonts"]["cjk"] = FontCjk;
            if (!FontRtl.empty()) j["fonts"]["rtl"] = FontRtl;
        }
        {   // only what differs from the defaults
            const LoadingScreen d;
            nlohmann::ordered_json l = nlohmann::ordered_json::object();
            if (Loading.Enabled != d.Enabled) l["enabled"] = Loading.Enabled;
            if (!Loading.Image.empty()) l["image"] = Loading.Image;
            if (Loading.Color[0] != d.Color[0] || Loading.Color[1] != d.Color[1] || Loading.Color[2] != d.Color[2])
                l["color"] = { Loading.Color[0], Loading.Color[1], Loading.Color[2] };
            if (Loading.Text != d.Text) l["text"] = Loading.Text;
            if (Loading.Bar != d.Bar) l["bar"] = Loading.Bar;
            if (Loading.Delay != d.Delay) l["delay"] = Loading.Delay;
            if (Loading.MinTime != d.MinTime) l["minTime"] = Loading.MinTime;
            if (Loading.Fade != d.Fade) l["fade"] = Loading.Fade;
            if (!l.empty()) j["loadingScreen"] = l;
        }
        {
            const OnlineOptions d;
            nlohmann::ordered_json o = nlohmann::ordered_json::object();
            if (Online.Steam != d.Steam) o["steam"] = Online.Steam;
            if (Online.AppId != d.AppId) o["appId"] = Online.AppId;
            if (!Online.SteamDll.empty()) o["steamDll"] = Online.SteamDll;
            if (Online.RestartViaSteam != d.RestartViaSteam) o["restartViaSteam"] = Online.RestartViaSteam;
            if (Online.AppIdFile != d.AppIdFile) o["appIdFile"] = Online.AppIdFile;
            if (Online.CloudSaves != d.CloudSaves) o["cloudSaves"] = Online.CloudSaves;
            if (Online.PauseOnOverlay != d.PauseOnOverlay) o["pauseOnOverlay"] = Online.PauseOnOverlay;
            if (Online.Toasts != d.Toasts) o["toasts"] = Online.Toasts;
            if (!o.empty()) j["online"] = o;
        }
        std::ofstream out(fs::u8path(File()));
        if (!out) { if (error) *error = "can't write " + File(); return false; }
        out << j.dump(2) << "\n";
        return true;
    }

    bool Project::Create(const std::string& folder, const std::string& title, Project& out, std::string* error) {
        if (IsProject(folder)) { if (error) *error = Normalize(folder) + " already holds a project"; return false; }
        Project p;
        p.Root = Normalize(folder);
        p.Title = title.empty() ? PathString(fs::u8path(p.Root.substr(0, p.Root.size() - 1)).filename()) : title;
        std::error_code ec;
        for (const char* sub : { "Scenes", "Scripts", "Models", "Textures", "Sounds", "Prefabs", "Dialogues", "Environments", "Data" }) {
            fs::create_directories(fs::u8path(p.AssetDir() + sub), ec);
            if (ec) { if (error) *error = "can't create " + p.AssetDir() + sub + ": " + ec.message(); return false; }
        }
        if (!p.Save(error)) return false;
        if (!fs::exists(fs::u8path(p.Root + ".gitignore"), ec))
            std::ofstream(fs::u8path(p.Root + ".gitignore")) << "# Build Game output\nBuild/\n# Editor caches: compressed textures, thumbnails, undo history (made again when missing)\nLibrary/\n";
        if (!fs::exists(fs::u8path(p.AssetDir() + InputMap::kPath), ec))      // starter input actions
            std::ofstream(fs::u8path(p.AssetDir() + InputMap::kPath)) << InputMap::DefaultJson();
        out = std::move(p);
        return true;
    }

    // '*' matches any run of characters (slashes too); everything else must match exactly (case-insensitive)
    bool Project::Matches(const std::string& path, const std::string& pattern) {
        auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; };
        size_t p = 0, s = 0, star = std::string::npos, mark = 0;
        while (s < path.size()) {
            if (p < pattern.size() && pattern[p] == '*') { star = p++; mark = s; }
            else if (p < pattern.size() && lower(pattern[p]) == lower(path[s])) { p++; s++; }
            else if (star != std::string::npos) { p = star + 1; s = ++mark; }
            else return false;
        }
        while (p < pattern.size() && pattern[p] == '*') p++;
        return p == pattern.size();
    }

    bool Project::IsExcluded(const std::string& path) const {
        for (const auto& pattern : Exclude) if (Matches(path, pattern)) return true;
        return false;
    }

    const BuildProfile* Project::FindProfile(const std::string& name) const {
        for (const BuildProfile& bp : Profiles) if (bp.Name == name) return &bp;
        return nullptr;
    }

    bool Project::WithProfile(const std::string& name, Project& out) const {
        const BuildProfile* bp = FindProfile(name);
        if (!bp) return false;
        out = *this;
        out.Exclude.insert(out.Exclude.end(), bp->Exclude.begin(), bp->Exclude.end());
        out.Include.insert(out.Include.end(), bp->Include.begin(), bp->Include.end());
        if (!bp->Title.empty()) out.Title = bp->Title;
        if (!bp->Scene.empty()) out.Scene = bp->Scene;
        out.Profile = name;
        return true;
    }

    bool Project::IsIncluded(const std::string& path) const {
        for (const auto& pattern : Include) if (Matches(path, pattern)) return true;
        return false;
    }

} // namespace Engine
