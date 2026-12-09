// The editor's shell helpers on Linux / macOS (Platform.cpp is the Windows version). Opening files and folders goes
// through xdg-open (open on macOS); deleting moves to the freedesktop.org Trash (~/.local/share/Trash: what file
// managers restore from); the pickers are zenity or kdialog dialogs run as processes.
#ifndef _WIN32
#include "Platform.h"
#include "Core/CrashHandler.h"
#include "Core/Env.h"

#include <array>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char** environ;

namespace fs = std::filesystem;

namespace Platform {

    namespace {
        // A shell word: single quotes, with any ' inside written as '\''
        std::string ShellQuote(const std::string& s) {
            std::string out = "'";
            for (char c : s) {
                if (c == '\'') out += "'\\''";
                else out += c;
            }
            return out + "'";
        }

        // Start a program without waiting for it (its output thrown away)
        bool Spawn(const std::vector<std::string>& argv) {
            if (argv.empty()) return false;
            std::vector<char*> args;
            for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
            args.push_back(nullptr);
            posix_spawn_file_actions_t fa;
            posix_spawn_file_actions_init(&fa);
            posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
            posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
            pid_t pid = 0;
            const int r = posix_spawnp(&pid, args[0], &fa, nullptr, args.data(), environ);
            posix_spawn_file_actions_destroy(&fa);
            return r == 0;
        }

        bool HaveCommand(const char* name) {
            return std::system(("command -v " + std::string(name) + " >/dev/null 2>&1").c_str()) == 0;
        }

        const char* Opener() {
#ifdef __APPLE__
            return "open";
#else
            return "xdg-open";
#endif
        }

        // Run a command and return what it printed (trailing newlines cut); code = its exit code
        std::string Capture(const std::string& cmd, int& code) {
            std::string out;
            code = RunProcess(cmd, [&](const std::string& line) { if (!out.empty()) out += '\n'; out += line; });
            return out;
        }

        std::string PercentEncode(const std::string& path) {
            static const char* hex = "0123456789ABCDEF";
            std::string out;
            for (unsigned char c : path) {
                if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
                else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
            }
            return out;
        }
    }

    bool OpenWithSystem(const std::string& path) {
        return Spawn({ Opener(), path });
    }

    void ShowInExplorer(const std::string& path) {
        std::error_code ec;
        if (fs::is_directory(fs::u8path(path), ec)) { Spawn({ Opener(), path }); return; }
#ifdef __APPLE__
        Spawn({ "open", "-R", path });
#else
        // File managers that speak org.freedesktop.FileManager1 select the file; others get its folder opened
        const std::string uri = "file://" + PercentEncode(fs::absolute(fs::u8path(path), ec).generic_string());
        if (HaveCommand("dbus-send") &&
            std::system(("dbus-send --session --print-reply --dest=org.freedesktop.FileManager1 /org/freedesktop/FileManager1 "
                         "org.freedesktop.FileManager1.ShowItems array:string:" + ShellQuote(uri) + " string:'' >/dev/null 2>&1").c_str()) == 0)
            return;
        Spawn({ Opener(), fs::u8path(path).parent_path().generic_string() });
#endif
    }

    bool MoveToRecycleBin(const std::string& path) {
        std::error_code ec;
        const fs::path src = fs::absolute(fs::u8path(path), ec);
        if (!fs::exists(src, ec)) return false;
#ifdef __APPLE__
        int code = 0;
        Capture("osascript -e " + ShellQuote("tell application \"Finder\" to delete POSIX file \"" + src.string() + "\""), code);
        return code == 0;
#else
        // The freedesktop.org Trash: files/<name> + info/<name>.trashinfo (Path, DeletionDate)
        const std::string data = Engine::UserDataDir();
        if (data.empty()) return false;
        const fs::path trash = fs::path(data) / "Trash";
        fs::create_directories(trash / "files", ec);
        fs::create_directories(trash / "info", ec);
        const std::string base = src.filename().string();
        std::string name = base;
        for (int i = 2; fs::exists(trash / "files" / name, ec) || fs::exists(trash / "info" / (name + ".trashinfo"), ec); i++)
            name = base + "." + std::to_string(i);
        {
            std::ofstream info(trash / "info" / (name + ".trashinfo"));
            const std::time_t t = std::time(nullptr);
            std::tm tm{};
            localtime_r(&t, &tm);
            char when[32];
            std::strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", &tm);
            info << "[Trash Info]\nPath=" << PercentEncode(src.generic_string()) << "\nDeletionDate=" << when << "\n";
            if (!info) return false;
        }
        fs::rename(src, trash / "files" / name, ec);
        if (ec) {                                    // another file system: copy, then remove
            ec.clear();
            fs::copy(src, trash / "files" / name, fs::copy_options::recursive, ec);
            if (!ec) fs::remove_all(src, ec);
        }
        if (ec) { fs::remove(trash / "info" / (name + ".trashinfo"), ec); return false; }
        return true;
#endif
    }

    std::string PickFolder(const std::string& title, const std::string& startIn) {
        Engine::CrashHandler::WatchdogPause pause;   // the editor draws no frames while the dialog is up: not a hang
        int code = 0;
        std::string out;
        std::string start = startIn.empty() ? std::string() : startIn + "/";
#ifdef __APPLE__
        out = Capture("osascript -e " + ShellQuote("POSIX path of (choose folder with prompt \"" + title + "\")"), code);
#else
        if (HaveCommand("zenity"))
            out = Capture("zenity --file-selection --directory --title=" + ShellQuote(title) +
                          (start.empty() ? "" : " --filename=" + ShellQuote(start)) + " 2>/dev/null", code);
        else if (HaveCommand("kdialog"))
            out = Capture("kdialog --getexistingdirectory " + ShellQuote(startIn.empty() ? "." : startIn) +
                          " --title " + ShellQuote(title) + " 2>/dev/null", code);
        else return "";
#endif
        if (code != 0) return "";
        while (!out.empty() && (out.back() == '/' || out.back() == '\n')) out.pop_back();
        return out;
    }

    std::string PickFile(const std::string& title, bool save, const std::string& filterName, const std::string& pattern,
                         const std::string& startIn) {
        Engine::CrashHandler::WatchdogPause pause;
        int code = 0;
        std::string out;
#ifdef __APPLE__
        out = save ? Capture("osascript -e " + ShellQuote("POSIX path of (choose file name with prompt \"" + title + "\")"), code)
                   : Capture("osascript -e " + ShellQuote("POSIX path of (choose file with prompt \"" + title + "\")"), code);
#else
        if (HaveCommand("zenity")) {
            std::string cmd = "zenity --file-selection --title=" + ShellQuote(title);
            if (save) cmd += " --save --confirm-overwrite";
            if (!startIn.empty()) cmd += " --filename=" + ShellQuote(startIn);
            if (!pattern.empty()) cmd += " --file-filter=" + ShellQuote(filterName + " | " + pattern);
            out = Capture(cmd + " 2>/dev/null", code);
        }
        else if (HaveCommand("kdialog")) {
            out = Capture(std::string("kdialog ") + (save ? "--getsavefilename " : "--getopenfilename ") +
                          ShellQuote(startIn.empty() ? "." : startIn) + " " + ShellQuote(pattern + "|" + filterName) +
                          " --title " + ShellQuote(title) + " 2>/dev/null", code);
        }
        else return "";
#endif
        if (code != 0 || out.empty()) return "";
        if (save && pattern.size() > 1 && pattern[0] == '*') {   // a save adds its extension
            const std::string ext = pattern.substr(1);
            if (fs::u8path(out).extension().string().empty()) out += ext;
        }
        return out;
    }

    std::string ExeDir() {
        std::error_code ec;
#ifdef __APPLE__
        char buf[4096];
        uint32_t size = sizeof buf;
        fs::path exe = _NSGetExecutablePath(buf, &size) == 0 ? fs::path(buf) : fs::current_path(ec);
#else
        fs::path exe = fs::read_symlink("/proc/self/exe", ec);
        if (ec) exe = fs::current_path(ec) / "x";
#endif
        return fs::weakly_canonical(exe, ec).parent_path().generic_string();
    }

    bool LaunchSelf(const std::vector<std::string>& args) {
        std::error_code ec;
#ifdef __APPLE__
        char buf[4096];
        uint32_t size = sizeof buf;
        if (_NSGetExecutablePath(buf, &size) != 0) return false;
        const std::string exe = buf;
#else
        const std::string exe = fs::read_symlink("/proc/self/exe", ec).string();
        if (ec) return false;
#endif
        std::vector<std::string> argv{ exe };
        argv.insert(argv.end(), args.begin(), args.end());
        std::vector<char*> a;
        for (auto& s : argv) a.push_back(s.data());
        a.push_back(nullptr);
        pid_t pid = 0;
        return posix_spawn(&pid, exe.c_str(), nullptr, nullptr, a.data(), environ) == 0;
    }

    int RunProcess(const std::string& commandLine, const std::function<void(const std::string&)>& onLine) {
        FILE* p = popen((commandLine + " 2>&1").c_str(), "r");
        if (!p) return -1;
        std::string pending;
        std::array<char, 4096> buffer{};
        size_t got = 0;
        while ((got = std::fread(buffer.data(), 1, buffer.size(), p)) > 0) {
            pending.append(buffer.data(), got);
            size_t nl;
            while ((nl = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, nl);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                onLine(line);
                pending.erase(0, nl + 1);
            }
        }
        if (!pending.empty()) onLine(pending);
        const int status = pclose(p);
        if (status == -1) return -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

} // namespace Platform
#endif
