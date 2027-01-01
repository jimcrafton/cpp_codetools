#pragma once

#include "Session.h"
#include "terminal/CommandMatch.h"

#include <newui/dockcontroller.h>

#include <filesystem>
#include <string>
#include <vector>

// What the IDE remembers for one folder, in two files (docs/ide-plan.md, I-2):
//   shared   <folder>\.codetools\workspace.json5: layout, tabs, preset, target, launch settings. It can come with a cloned
//            repo, so nothing read from it grants a permission, opens a file outside the folder or starts anything.
//   private  %LOCALAPPDATA%\codetools\workspaces\<key>\private.json5: what the user allowed for this folder, and whatever
//            names a path outside it.
namespace codetools
{
    // An open document; 1-based positions.
    struct OpenTab
    {
        std::string path;        // shared: relative to the folder; private: absolute
        int position = 0;        // its place among all the tabs
        int line = 1;
        int column = 1;
        int firstLine = 1;       // the first one visible
        bool active = false;
    };

    // How a target is run and debugged.
    struct LaunchSettings
    {
        std::string target;
        std::string args;
        std::string cwd;                // empty: the folder of the target's exe
        std::vector<std::string> env;   // "NAME=value", on top of the IDE's own environment
        std::vector<std::string> hostFiles;   // files and folders in the project that go along when it runs on a host
    };

    struct SharedState
    {
        static constexpr float kLeftAreaSize = 340.0f;
        static constexpr float kBottomAreaSize = 220.0f;
        static constexpr float kMaxAreaSize = 4000.0f;
        static constexpr std::size_t kMaxTabs = 100;

        SharedState();

        newui::DockState docks;
        std::vector<OpenTab> tabs;
        std::string buildPreset;
        std::string buildTarget;   // "" = all
        std::vector<LaunchSettings> launch;
    };

    // One user's zoom and scroll on a class diagram (never in the shared .ctdiagram file).
    struct DiagramViewState
    {
        std::string path;   // relative to the folder; absolute for one outside it
        double zoom = 1.0;
        double scrollX = 0.0;
        double scrollY = 0.0;
    };

    // The folder is a copy of one on a host, which the user said codetools may save into (HostFolderController).
    struct HostFolderState
    {
        std::string host;     // remote::Host::shown(); empty: it isn't
        std::string path;     // there
        bool large = false;   // copied although it is above the limits
    };

    struct PrivateState
    {
        static constexpr std::size_t kMaxDiagramViews = 200;   // the most recently changed are kept

        std::string folder;   // whose state this is (Workspace::identity); another folder's file is not used
        std::vector<std::string> mcpApprovedFiles;    // files outside the folder the MCP tools may change
        std::vector<std::string> mcpApprovedDumps;    // dumps outside it debug_open_dump may open
        std::vector<std::string> mcpApprovedReads;    // files outside it the MCP tools may read
        std::string claudeAlwaysAllow;                // the Claude panel's groups: "build, debug"
        std::vector<AllowedCommand> claudeAlwaysAllowCommands;   // terminal_run runs these here without asking
        std::vector<OpenTab> outsideTabs;             // open documents that are not under the folder
        std::string debugExe;                         // "Start Debugging..."'s last launch: any exe, so not shared
        std::string debugArgs;
        std::string debugCwd;
        std::string debugSymbols;
        std::vector<DiagramViewState> diagramViews;   // least recently changed first
        bool gitTrusted = false;   // the repository's filters may run for what the IDE reads by itself
        std::vector<std::string> hosts;   // the user connected the folder to them (remote::Host::shown())
        std::string hostWork;             // the name of its work folder on a host: this computer's own, so two don't overwrite each other
        HostFolderState hostFolder;
    };

    class Workspace
    {
    public:
        static constexpr const char* kFolderName = ".codetools";
        static constexpr std::size_t kMaxNameChars = 40;   // of the folder's name in key()
        static constexpr std::size_t kMaxKeysNamed = 5;    // ignored keys named in one Output line

        // privateRoot: the folder the private states are in (empty: none is kept).
        Workspace(std::filesystem::path folder, std::filesystem::path privateRoot);

        const std::filesystem::path& folder() const { return folder_; }
        std::filesystem::path sharedFile() const { return folder_ / kFolderName / "workspace.json5"; }
        std::filesystem::path privateFile() const;

        // Where the folder really is (links followed), lower-cased, no trailing separator; empty when that isn't known.
        static std::string identity(const std::filesystem::path& folder);
        // The name of its folder under privateRoot: its own name and a hash of identity(), "myrepo-1f0c9a2b33d4e5f6".
        static std::string key(const std::filesystem::path& folder);

        // The defaults when a file is missing or unreadable. `notes` gets a line for the user about anything not used.
        SharedState loadShared(std::vector<std::string>& notes) const;
        PrivateState loadPrivate(std::vector<std::string>& notes) const;
        // git sees only the project's scripts and project.json5 (build/installer.h), and this file, so a clone has it too.
        static constexpr const char* kGitignore = "*\n!.gitignore\n!project.json5\n!scripts/\n!scripts/**\n";
        // Makes .codetools\ when the folder has none. Its .gitignore is written with the first state file, unless there is one.
        bool saveShared(const SharedState& state) const;
        bool savePrivate(PrivateState state) const;

    private:
        // .codetools\workspace.json5 is really under the folder (it may be a link that leads elsewhere).
        bool sharedIsInside() const;

        std::filesystem::path folder_;
        std::filesystem::path privateRoot_;
    };

    // The single file older versions kept (Session::version 0): what belonged to its folder goes into that folder's two
    // files, unless they exist already, and `session` is marked as current. True when there was something to move; the
    // caller saves the session then.
    bool migrateSession(const std::filesystem::path& sessionFile, const std::filesystem::path& privateRoot, Session& session,
                        std::vector<std::string>& notes);
}
