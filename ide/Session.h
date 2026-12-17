#pragma once

#include <newui/dockcontroller.h>

#include <filesystem>
#include <string>
#include <vector>

namespace codetools
{
    // The MCP gate's "Always allow" answers. Its own struct only because JSON5_CLASS takes 16 fields at most; Session
    // inherits it, so the file keeps them flat.
    struct McpApprovals
    {
        std::vector<std::string> mcpApprovedFolders;   // open_folder's "Always allow" answers
        std::vector<std::string> mcpApprovedFiles;     // files outside the open folder the MCP tools may change
        std::vector<std::string> mcpApprovedDumps;     // dumps outside the open folder debug_open_dump may open
        std::vector<std::string> mcpApprovedReads;     // files outside the open folder the MCP tools may read
    };

    // What the IDE remembers between runs: the window, the docks, the folder and the last debug launch.
    struct Session : McpApprovals
    {
        static constexpr float kLeftAreaSize = 340.0f;
        static constexpr float kBottomAreaSize = 220.0f;

        Session()
        {
            docks.areas[int(newui::DockSide::Left)].size = kLeftAreaSize;
            docks.areas[int(newui::DockSide::Bottom)].size = kBottomAreaSize;
        }

        int left = 80;
        int top = 60;
        int width = 1400;
        int height = 900;
        bool maximized = false;
        std::string folder;
        newui::DockState docks;
        std::string debugExe;
        std::string debugArgs;
        std::string debugCwd;
        std::string debugSymbols;
        std::string buildPreset;
        std::string buildTarget;   // "" = all

        // %LOCALAPPDATA%\codetools\session.json5; empty when there is no such folder.
        static std::filesystem::path defaultPath();
        // The defaults when the file is missing or unreadable.
        static Session load(const std::filesystem::path& path);
        bool save(const std::filesystem::path& path) const;
    };
}
