#include "WorkspaceController.h"

#include "BobService.h"
#include "BuildController.h"
#include "ClaudeController.h"
#include "CommandsController.h"
#include "DebuggerController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpController.h"
#include "OutputController.h"

#include <newui/dockcontroller.h>
#include <newui/filewatcher.h>
#include <newui/menus.h>
#include <newui/runloop.h>
#include <newui/utils.h>
#include <classmodel/diagram.h>
#include <paths/paths.h>
#include <remote/work.h>

#include <algorithm>
#include <cstdio>
#include <random>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace
    {
        std::string menuText(const std::string& path)
        {
            std::string text;
            for (const char c : path)
            {
                text += c == '&' ? "&&" : std::string(1, c);
            }
            return text;
        }
    }

    WorkspaceController::WorkspaceController(Session& session, std::filesystem::path sessionFile)
        : session_(session), privateRoot_(privateRoot(sessionFile))
    {
    }

    WorkspaceController::~WorkspaceController() = default;

    std::filesystem::path WorkspaceController::privateRoot(const std::filesystem::path& sessionFile)
    {
        return sessionFile.empty() ? std::filesystem::path() : sessionFile.parent_path() / "workspaces";
    }

    void WorkspaceController::bind(IdeContext& context, const Parts& parts)
    {
        context_ = &context;
        parts_ = parts;
        connect(parts_.explorer->onFolderChanging, [this](ExplorerController&, const std::string& folder) {
            sameFolder_ = workspace_ && Workspace::identity(workspace_->folder()) == Workspace::identity(std::filesystem::u8path(folder));
            if (!sameFolder_)
            {
                leaveFolder();
                enterFolder(folder);
            }
            return newui::SyncReturn::Handled;
        });
        connect(parts_.explorer->onFolderChanged, [this](ExplorerController&, const std::string& folder) {
            session_.folder = folder;
            session_.addRecent(folder);
            if (!sameFolder_)
            {
                restoreViews();
            }
            return newui::SyncReturn::Handled;
        });
        connect(parts_.mcp->onApprovedCommandsChanged, [this](McpController& mcp) {
            private_.claudeAlwaysAllowCommands = mcp.approvedCommands();
            if (!workspace_ || !workspace_->savePrivate(private_))
            {
                OutputController::append("workspace: the commands that are always allowed could not be saved");
            }
            return newui::SyncReturn::Handled;
        });
        parts_.claude->onAlwaysAllowedChanged = [this](const std::string& groups) {
            private_.claudeAlwaysAllow = groups;
            return workspace_ && workspace_->savePrivate(private_) ? workspace_->privateFile().u8string() : std::string();
        };
        // Diagrams' zoom and scroll: one user's, so the private state keeps them (CL-2 follow-up).
        connect(context.documents->onDiagramViewWanted, [this](DocumentsController&, const std::wstring& path, classmodel::DiagramView& view, bool& found) {
            const std::string key = diagramKey(path);
            for (const DiagramViewState& state : private_.diagramViews)
            {
                if (!key.empty() && state.path == key)
                {
                    view.zoom = state.zoom;
                    view.scrollX = state.scrollX;
                    view.scrollY = state.scrollY;
                    found = true;
                }
            }
            return newui::SyncReturn::Handled;
        });
        connect(context.documents->onDiagramViewChanged, [this](DocumentsController&, const std::wstring& path, const classmodel::DiagramView& view) {
            const std::string key = diagramKey(path);
            if (key.empty())
            {
                return newui::SyncReturn::Ignored;
            }
            std::vector<DiagramViewState>& views = private_.diagramViews;
            views.erase(std::remove_if(views.begin(), views.end(), [&key](const DiagramViewState& s) { return s.path == key; }), views.end());
            views.push_back(DiagramViewState{key, view.zoom, view.scrollX, view.scrollY});
            if (views.size() > PrivateState::kMaxDiagramViews)
            {
                views.erase(views.begin());
            }
            return newui::SyncReturn::Handled;   // written with the rest of the private state
        });
        context.commands->add({"file.removeMissingRecent", [this]() { removeMissing(); }});
        context.commands->add({"file.clearRecent", [this]() { session_.recentFolders.clear(); }});
    }

    newui::DockState WorkspaceController::layoutOf(const std::string& folder) const
    {
        std::vector<std::string> unused;   // said again when the folder opens
        return folder.empty() ? SharedState().docks : Workspace(std::filesystem::u8path(folder), privateRoot_).loadShared(unused).docks;
    }

    void WorkspaceController::report(const std::vector<std::string>& notes) const
    {
        for (const std::string& note : notes)
        {
            OutputController::append("workspace: " + note);
        }
    }

    // ---- saving ----

    void WorkspaceController::save()
    {
        if (!workspace_)
        {
            return;
        }
        shared_.docks = context_->docks->state();
        if (const std::string preset = parts_.build->selectedPreset(); !preset.empty())
        {
            shared_.buildPreset = preset;
        }
        shared_.buildTarget = parts_.build->preferredTarget();
        captureTabs();
        private_.mcpApprovedFiles = parts_.mcp->approvedFiles();
        private_.mcpApprovedDumps = parts_.mcp->approvedDumps();
        private_.mcpApprovedReads = parts_.mcp->approvedReads();
        const DebugLaunchChoice& launch = parts_.debugger->launchChoice();
        private_.debugExe = launch.exe.u8string();
        private_.debugArgs = launch.args;
        private_.debugCwd = launch.cwd.u8string();
        private_.debugSymbols = launch.symbolPath;
        if (!workspace_->saveShared(shared_))
        {
            OutputController::append("workspace: could not write " + workspace_->sharedFile().u8string());
        }
        if (!privateRoot_.empty() && !workspace_->savePrivate(private_))
        {
            OutputController::append("workspace: could not write " + workspace_->privateFile().u8string());
        }
    }

    void WorkspaceController::setGitTrusted(bool trusted)
    {
        private_.gitTrusted = trusted;
        save();
    }

    bool WorkspaceController::hostAllowed(const std::string& host) const
    {
        return std::find(private_.hosts.begin(), private_.hosts.end(), host) != private_.hosts.end();
    }

    void WorkspaceController::allowHost(const std::string& host)
    {
        if (!hostAllowed(host))
        {
            private_.hosts.push_back(host);
            save();
        }
    }

    std::string WorkspaceController::hostWork()
    {
        if (!remote::safeName(private_.hostWork))
        {
            std::random_device random;
            char id[20];
            std::snprintf(id, sizeof(id), "-%08x%04x", static_cast<unsigned>(random()), static_cast<unsigned>(random() & 0xffffu));
            private_.hostWork = remote::nameFrom(folder().filename().u8string()) + id;
            save();
        }
        return private_.hostWork;
    }

    void WorkspaceController::setHostFolder(const HostFolderState& state)
    {
        private_.hostFolder = state;
        save();
    }

    HostFolderState WorkspaceController::hostFolderOf(const std::filesystem::path& folder) const
    {
        std::vector<std::string> unused;   // said again when the folder opens
        return Workspace(folder, privateRoot_).loadPrivate(unused).hostFolder;
    }

    std::string WorkspaceController::diagramKey(const std::wstring& path) const
    {
        if (!workspace_ || path.empty())
        {
            return std::string();
        }
        const std::filesystem::path file = std::filesystem::path(path).lexically_normal();
        const std::filesystem::path root = workspace_->folder().lexically_normal();
        if (paths::isUnder(file.wstring(), root.wstring()))
        {
            // Not lexically_relative(): the two may differ in case ("d:" and "D:").
            return std::filesystem::path(file.wstring().substr(root.wstring().size())).relative_path().generic_u8string();
        }
        return file.generic_u8string();
    }

    void WorkspaceController::captureTabs()
    {
        shared_.tabs.clear();
        private_.outsideTabs.clear();
        DocumentTabs& tabs = context_->documents->tabs();
        const paths::CheckedPath folder = paths::CheckedPath::check(workspace_->folder().wstring());
        const std::filesystem::path root = workspace_->folder().lexically_normal();
        const std::wstring active = tabs.activePath();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            if (NativeEditor* editor = tabs.editorAt(i); editor != nullptr && editor->isNewDocument())
            {
                continue;   // no file yet: nothing to open again
            }
            const std::filesystem::path path = std::filesystem::path(tabs.pathAt(i)).lexically_normal();
            OpenTab tab;
            tab.position = int(i);
            tab.active = tabs.pathAt(i) == active;
            NativeEditor::ViewPosition at;
            if (NativeEditor* editor = tabs.editorAt(i); editor != nullptr && editor->viewPosition(at))
            {
                tab.line = int(at.line);
                tab.column = int(at.column);
                tab.firstLine = int(at.firstLine);
            }
            const bool inside = paths::isUnder(path.wstring(), root.wstring()) && paths::isUnder(paths::CheckedPath::check(path.wstring()), folder);
            // Not lexically_relative(): the two may differ in case ("d:" and "D:").
            tab.path = (inside ? std::filesystem::path(path.wstring().substr(root.wstring().size())).relative_path() : path).generic_u8string();
            (inside ? shared_.tabs : private_.outsideTabs).push_back(std::move(tab));
        }
    }

    void WorkspaceController::leaveFolder()
    {
        if (!workspace_)
        {
            return;
        }
        save();
        privateWatcher_.reset();
        workspace_.reset();
        DocumentTabs& tabs = context_->documents->tabs();
        std::size_t kept = 0;
        for (std::size_t i = tabs.count(); i-- > 0;)
        {
            NativeEditor* editor = tabs.editorAt(i);
            if (editor != nullptr && editor->isDirty() && !editor->isUntouchedNewDocument())
            {
                ++kept;
                continue;
            }
            tabs.close(i);
        }
        if (kept > 0)
        {
            OutputController::append("workspace: " + std::to_string(kept) + (kept == 1 ? " file has" : " files have") + " unsaved edits and stayed open");
        }
    }

    // ---- restoring ----

    void WorkspaceController::enterFolder(const std::string& folder)
    {
        workspace_.emplace(std::filesystem::u8path(folder), privateRoot_);
        std::vector<std::string> notes;
        shared_ = workspace_->loadShared(notes);
        private_ = workspace_->loadPrivate(notes);
        report(notes);

        parts_.mcp->setApprovedFiles(private_.mcpApprovedFiles);
        parts_.mcp->setApprovedDumps(private_.mcpApprovedDumps);
        parts_.mcp->setApprovedReads(private_.mcpApprovedReads);
        parts_.mcp->setApprovedCommands(private_.claudeAlwaysAllowCommands);
        parts_.claude->setFolderAlwaysAllowed(private_.claudeAlwaysAllow);
        // The Claude panel's conversations sit beside private.json5, never in .codetools\ (plan C-5).
        const std::filesystem::path privateFile = workspace_->privateFile();
        parts_.claude->setConversationFolder(privateFile.empty() ? std::filesystem::path() : privateFile.parent_path() / "conversations",
                                             Workspace::identity(std::filesystem::u8path(folder)));
        parts_.bob->setCrashFolder(privateFile.empty() ? std::filesystem::path() : privateFile.parent_path() / "bob-crashes");
        parts_.build->setPreferredPreset(shared_.buildPreset);
        parts_.build->setPreferredTarget(shared_.buildTarget);
        DebugLaunchChoice& launch = parts_.debugger->launchChoice();
        launch.exe = std::filesystem::u8path(private_.debugExe);
        launch.args = private_.debugArgs;
        launch.cwd = std::filesystem::u8path(private_.debugCwd);
        launch.symbolPath = private_.debugSymbols;
        watchPrivate();
    }

    void WorkspaceController::watchPrivate()
    {
        privateWatcher_.reset();
        const std::filesystem::path file = workspace_->privateFile();
        if (file.empty())
        {
            return;
        }
        // Taking a group or a command out of the file is how the user withdraws an "Always allow".
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        privateWatcher_ = std::make_unique<newui::FileWatcher>(newui::RunLoop::current());
        privateWatcher_->watchFile(newui::normalizePath(file.u8string()));
        privateWatcher_->onChanged.add([this](newui::FileWatcher&, const newui::FileWatcher::Changes&) {
            std::vector<std::string> notes;
            const PrivateState now = workspace_->loadPrivate(notes);
            private_.claudeAlwaysAllow = now.claudeAlwaysAllow;
            private_.gitTrusted = now.gitTrusted;
            private_.hosts = now.hosts;
            private_.claudeAlwaysAllowCommands = now.claudeAlwaysAllowCommands;
            parts_.mcp->setApprovedCommands(private_.claudeAlwaysAllowCommands);
            parts_.claude->setFolderAlwaysAllowed(private_.claudeAlwaysAllow);
            return newui::SyncReturn::Handled;
        });
    }

    void WorkspaceController::restoreViews()
    {
        std::error_code ec;
        if (std::filesystem::exists(workspace_->sharedFile(), ec))   // else a folder new to the IDE: the layout stays
        {
            context_->docks->restore(shared_.docks);
        }
        restoreTabs();
    }

    void WorkspaceController::restoreTabs()
    {
        struct Wanted
        {
            OpenTab tab;
            std::filesystem::path path;
        };
        std::vector<Wanted> wanted;
        const paths::CheckedPath folder = paths::CheckedPath::check(workspace_->folder().wstring());
        for (const OpenTab& tab : shared_.tabs)
        {
            // This file can be anyone's: an open document is one the MCP tools may read, so only those in the folder.
            const std::filesystem::path path = (workspace_->folder() / std::filesystem::u8path(tab.path)).lexically_normal();
            if (tab.path.empty() || !paths::isUnder(path.wstring(), workspace_->folder().wstring()) ||
                !paths::isUnder(paths::CheckedPath::check(path.wstring()), folder))
            {
                OutputController::append("workspace: " + tab.path + " is outside the folder and was not opened again");
                continue;
            }
            wanted.push_back({tab, path});
        }
        for (const OpenTab& tab : private_.outsideTabs)
        {
            wanted.push_back({tab, std::filesystem::u8path(tab.path).make_preferred()});
        }
        std::stable_sort(wanted.begin(), wanted.end(), [](const Wanted& a, const Wanted& b) { return a.tab.position < b.tab.position; });

        std::wstring active;
        for (const Wanted& w : wanted)
        {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(w.path, ec))
            {
                OutputController::append("workspace: " + w.path.u8string() + " no longer exists and was not opened again");
                continue;
            }
            if (NativeEditor* editor = context_->documents->open(w.path.wstring()))
            {
                const auto at = [](int n) { return std::size_t((std::max)(n, 1)); };
                editor->restoreViewPosition({at(w.tab.line), at(w.tab.column), at(w.tab.firstLine)});
                if (w.tab.active)
                {
                    active = w.path.wstring();
                }
            }
        }
        if (!active.empty())
        {
            context_->documents->open(active);
        }
    }

    // ---- launch settings ----

    LaunchSettings WorkspaceController::launchSettings(const std::string& target) const
    {
        for (const LaunchSettings& settings : shared_.launch)
        {
            if (settings.target == target)
            {
                return settings;
            }
        }
        LaunchSettings settings;
        settings.target = target;
        return settings;
    }

    void WorkspaceController::setLaunchSettings(const LaunchSettings& settings)
    {
        std::vector<LaunchSettings>& all = shared_.launch;
        all.erase(std::remove_if(all.begin(), all.end(), [&settings](const LaunchSettings& known) { return known.target == settings.target; }), all.end());
        if (!settings.args.empty() || !settings.cwd.empty() || !settings.env.empty())
        {
            all.push_back(settings);
        }
        save();
    }

    // ---- recent folders ----

    void WorkspaceController::bindRecentMenu(newui::MenuItem& item)
    {
        item.onBeforeShow.add([this](newui::MenuItem& menu) {
            fillRecentMenu(menu);
            return newui::SyncReturn::Handled;
        });
    }

    // Only a local folder is looked at: asking about one on a network can hang, and sends the user's credentials there.
    bool WorkspaceController::missing(const std::string& folder)
    {
        std::error_code ec;
        return paths::CheckedPath::check(newui::utf8ToWide(folder)).isLocal() && !std::filesystem::is_directory(std::filesystem::u8path(folder), ec);
    }

    void WorkspaceController::fillRecentMenu(newui::MenuItem& item)
    {
        item.deleteChildren();
        bool anyMissing = false;
        for (const std::string& folder : session_.recentFolders)
        {
            auto* child = new newui::MenuItem(menuText(folder));
            const bool gone = missing(folder);
            anyMissing = anyMissing || gone;
            child->state().setEnabled(!gone);
            child->onClick.add([this, folder](newui::MenuItem&) {
                openRecent(folder);
                return newui::SyncReturn::Handled;
            });
            item.addChild(child);
        }
        if (session_.recentFolders.empty())
        {
            auto* none = new newui::MenuItem("No Recent Folders");
            none->state().setEnabled(false);
            item.addChild(none);
            return;
        }
        item.addChild(newui::MenuItem::Separator());
        const auto addCommand = [this, &item](const char* text, const char* command, bool enabled) {
            auto* child = new newui::MenuItem(text);
            child->state().setEnabled(enabled);
            child->onClick.add([this, id = std::string(command)](newui::MenuItem&) {
                context_->commands->run(id);
                return newui::SyncReturn::Handled;
            });
            item.addChild(child);
        };
        addCommand("Remove Missing Folders", "file.removeMissingRecent", anyMissing);
        addCommand("Clear List", "file.clearRecent", true);
    }

    void WorkspaceController::openRecent(const std::string& folder)
    {
        if (missing(folder))
        {
            context_->status(folder + " no longer exists");
            return;
        }
        parts_.explorer->openFolder(folder);
    }

    void WorkspaceController::removeMissing()
    {
        std::vector<std::string>& recent = session_.recentFolders;
        recent.erase(std::remove_if(recent.begin(), recent.end(), &WorkspaceController::missing), recent.end());
    }

    void WorkspaceController::beforeDestruction()
    {
        privateWatcher_.reset();
        newui::Controller::beforeDestruction();
    }
}
