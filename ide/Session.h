#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace codetools
{
    // What the IDE remembers for every folder (session.json5): the window, the recent folders and the folders MCP may open.
    // What belongs to one folder is in Workspace.h.
    struct Session
    {
        static constexpr int kVersion = 1;            // 0: before the per-folder state was split off (migrateSession)
        static constexpr std::size_t kMaxRecent = 10;

        int version = 0;
        int left = 80;
        int top = 60;
        int width = 1400;
        int height = 900;
        bool maximized = false;
        std::string folder;                          // the last one open
        std::vector<std::string> recentFolders;      // newest first
        std::string newProjectLocation;              // where New Project made the last one
        std::vector<std::string> mcpApprovedFolders; // open_folder's "Always allow" answers

        // `path` to the front of the recent folders (once, however it is spelled), the oldest dropped past kMaxRecent.
        void addRecent(const std::string& path);

        // %LOCALAPPDATA%\codetools\session.json5; empty when there is no such folder.
        static std::filesystem::path defaultPath();
        // The defaults when the file is missing or unreadable.
        static Session load(const std::filesystem::path& path);
        bool save(const std::filesystem::path& path) const;
    };
}
