#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace Engine {

    // DLC and mod folders over the project's Assets (a process-wide list; main thread mounts, any thread resolves).
    // A mounted folder is laid out like Assets/ and holds a mod.json:
    //   { "name": "winter", "title": "Winter Pack", "version": "1.0", "priority": 10, "enabled": true, "dlc": 1234 }
    // (all optional: name = the folder's name; dlc = a Steam DLC app id the player must own; priority: higher wins,
    // then the later name). Its files override the project's of the same path and add new ones: every asset load goes
    // through Mounts::File. Data/database.json and the string tables (Localization/*.json) are merged instead (entries
    // by id / key, the mount's winning; GameDatabase / Localization). With nothing mounted every call is a plain
    // concatenation.
    namespace Mounts {
        struct Mount {
            std::string Name, Title, Version;
            std::string Folder;              // absolute, '/' separators, ending in '/'
            std::string Kind = "mod";        // "dlc" or "mod"
            int Priority = 0;
            bool Enabled = true;
            uint32_t DlcApp = 0;             // 0 = none
        };

        // Read mod.json in each subfolder of dir (one level) and mount the enabled ones whose DLC is owned
        // (owned(app) decides; null = all). Returns how many were mounted; problems go to the log.
        int MountFolders(const std::string& dir, const std::string& kind, bool (*owned)(uint32_t) = nullptr);
        // Mount each folder of a ';'-separated list (relative ones under root; a folder without mod.json is mounted
        // under its own name). Returns how many were mounted.
        int MountList(const std::string& list, const std::string& root);
        bool Add(const Mount& m);            // false if one of that name is mounted already
        bool Remove(const std::string& name);
        void Clear();
        std::vector<Mount> List();           // highest priority first
        bool Any();
        uint64_t Revision();                 // bumped by every change (caches compare it)

        // The file to read for an asset path ("Models/x.glb"): the highest mount that has it, else assetDir + path.
        // Absolute paths and paths outside Assets come back as assetDir + path unchanged.
        std::string File(const std::string& assetDir, const std::string& path);
        // Which mount provides it ("" = the project)
        std::string Source(const std::string& path);
        // Every mount's copy of the path, lowest priority first (for merging data files): absolute paths
        std::vector<std::string> Copies(const std::string& path);
        // Read mod.json of a folder (false if there is none)
        bool ReadInfo(const std::string& folder, Mount& out, std::string* error = nullptr);
    }

} // namespace Engine
