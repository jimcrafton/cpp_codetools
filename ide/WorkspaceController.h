#pragma once

#include "IdeContext.h"
#include "Session.h"
#include "Workspace.h"

#include <newui/controllers.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace newui
{
    class FileWatcher;
    class MenuItem;
}

namespace codetools
{
    class BobService;
    class BuildController;
    class ClaudeController;
    class DebuggerController;
    class ExplorerController;
    class McpController;

    // The open folder's state (Workspace.h): saved when another folder is opened or the window closes, put back when the
    // folder is opened. Also File > Open Recent. Restoring never starts anything.
    class WorkspaceController : public newui::Controller
    {
    public:
        // session: the recent folders live there; its owner saves it. sessionFile's folder holds the private states.
        WorkspaceController(Session& session, std::filesystem::path sessionFile);
        ~WorkspaceController() override;

        struct Parts
        {
            ExplorerController* explorer = nullptr;
            BuildController* build = nullptr;
            DebuggerController* debugger = nullptr;
            McpController* mcp = nullptr;
            ClaudeController* claude = nullptr;
            BobService* bob = nullptr;
        };
        void bind(IdeContext& context, const Parts& parts);
        // "Open Recent" in the File menu: its submenu is filled each time it shows.
        void bindRecentMenu(newui::MenuItem& item);

        // The layout `folder` was left with, for the window's first show.
        newui::DockState layoutOf(const std::string& folder) const;
        // Writes both files of the open folder (none open: nothing).
        void save();

        // The launch settings of a target (its defaults when none were set), and their change.
        LaunchSettings launchSettings(const std::string& target) const;
        void setLaunchSettings(const LaunchSettings& settings);

        // Whether the open folder's own git settings are trusted (docs/ide-mcp-security.md §7); changing it saves it.
        bool gitTrusted() const { return private_.gitTrusted; }
        void setGitTrusted(bool trusted);
        bool hasFolder() const { return workspace_.has_value(); }
        // Where the open folder's private state is kept (Workspace::privateFile); empty when none is open.
        std::filesystem::path privateFolder() const { return workspace_ ? workspace_->privateFile().parent_path() : std::filesystem::path(); }
        // The hosts (remote::Host::shown()) the user has connected the open folder to.
        bool hostAllowed(const std::string& host) const;
        void allowHost(const std::string& host);
        // The open folder, and the name of its work folder on a host (remote/work.h), made up the first time.
        std::filesystem::path folder() const { return workspace_ ? workspace_->folder() : std::filesystem::path(); }
        std::string hostWork();
        // What the open folder is a copy of, and what another folder is.
        const HostFolderState& hostFolder() const { return private_.hostFolder; }
        void setHostFolder(const HostFolderState& state);
        HostFolderState hostFolderOf(const std::filesystem::path& folder) const;

        static std::filesystem::path privateRoot(const std::filesystem::path& sessionFile);

    protected:
        void beforeDestruction() override;

    private:
        void leaveFolder();                            // saves, then closes the tabs without unsaved edits
        void enterFolder(const std::string& folder);   // before the explorer opens it: approvals, preset, launches
        void restoreViews();                           // after: layout and tabs
        void captureTabs();
        // A class diagram's key in PrivateState::diagramViews: its path relative to the folder, absolute outside it.
        std::string diagramKey(const std::wstring& path) const;
        void restoreTabs();
        void watchPrivate();
        void fillRecentMenu(newui::MenuItem& item);
        void openRecent(const std::string& folder);
        void removeMissing();
        static bool missing(const std::string& folder);
        void report(const std::vector<std::string>& notes) const;

        Session& session_;
        std::filesystem::path privateRoot_;
        IdeContext* context_ = nullptr;
        Parts parts_;
        std::optional<Workspace> workspace_;   // the open folder's
        SharedState shared_;
        PrivateState private_;
        std::unique_ptr<newui::FileWatcher> privateWatcher_;
        bool sameFolder_ = false;   // the folder being opened is the one already open
    };
}
