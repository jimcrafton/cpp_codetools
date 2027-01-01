#pragma once

#include "IdeContext.h"
#include "Session.h"

#include <newui/controllers.h>

#include <filesystem>
#include <memory>
#include <string>

namespace newui
{
    class FileWatcher;
    class MenuBar;
    class StatusPane;
}

namespace CodeToolsVsix
{
    class SettingsFile;
}

namespace codetools
{
    class BuildController;
    class ClaudeController;
    class CommandsController;
    class DebuggerController;
    class DocumentsController;
    class ExplorerController;
    class McpController;
    class OutputController;
    class AddTargetController;
    class NewFileController;
    class NewProjectController;
    class RunController;
    class ScriptingController;
    class TerminalController;
    class BobClassesController;
    class BobLanguageController;
    class BobService;
    class CppLanguageController;
    class DesignerCommandsController;
    class FormatController;
    class BranchController;
    class ChangesController;
    class RepositoryController;
    class SshKeyController;
    class GitController;
    class HostsController;
    class HostConflictController;
    class HostFolderController;
    class HostWorkController;
    class GitDiffController;
    class HistoryController;
    class GitEditorController;
    class ConflictController;
    class MergeController;
    class LanguageCommandsController;
    class FindInFilesController;
    class GoToController;
    class QuickPickController;
    class ProfileCodeController;
    class ProfileController;
    class ProfileHeatController;
    class ProgramUsageController;
    class ReferencesController;
    class ToolbarsController;
    class ToolbarTray;
    class WorkspaceController;

    // What the command line asked for.
    struct IdeOptions
    {
        std::string folder;
        std::string debugExe;
        bool mcp = true;   // serve MCP (--no-mcp turns it off)
        std::wstring mcpPipe;   // --mcp-pipe: serve on this name instead of this user's default
        std::filesystem::path settingsPath;   // --settings: instead of %APPDATA%\codetools++\settings.json5
        std::filesystem::path claudeSidecar;  // --claude-sidecar: tests run this (the fake sidecar) instead of the bundled Python
        std::string claudeScenario;           // --claude-scenario: the fake sidecar's scenario
        std::filesystem::path claudeToolLog;  // --claude-tool-log: the tool log's folder
        bool restoreFolder = true;   // --no-restore: start without the last folder
        std::filesystem::path sshConfig;           // --ssh-config: tests connect with this instead of ~/.ssh/config
        std::string hostHome;                      // --test-host-home: and with this as the host's home folder
        std::filesystem::path claudeAccountReply;  // --claude-account-reply: tests read the account's usage from this file
        // --test-class-edit: tests only. Edit > Apply Test Class Edit applies the class edit this json5 file describes
        // (CL-3a has nothing in the UI that makes one yet), with the test check registered.
        std::filesystem::path testClassEdit;
    };

    // The composition root: loads nothing itself (codetools.newui is loaded into the frame first), builds the feature controllers
    // when the window exists, wires them through an IdeContext and keeps the session. Owned by the frame.
    class IdeWindowController : public newui::FrameController
    {
    public:
        IdeWindowController(newui::Frame& frame, IdeOptions options, std::filesystem::path sessionPath);
        ~IdeWindowController() override;

        // Applies the saved window position (before the window is made).
        void applySavedBounds();

    protected:
        void frameDidLoad() override;
        void frameShouldClose(bool& canClose) override;
        void frameWillClose() override;

    private:
        bool themePosted_ = false;   // ThemeEvents is to be fired
        // Windows is shutting down or signing out: held up while files have unsaved edits. Windows then shows the user our
        // reason, with "shut down anyway" and "cancel"; no question of our own can be up at that point.
        void sessionMayEnd(bool& canEnd);
        void addViewCommands();
        // Tools > Options: writes the settings file, then loads it.
        void showOptions();
        void bindMenus();
        // After bindMenus(): the buttons' names and keys are the menu items'.
        void addToolbars();
        void saveToolbars();   // to the user's settings
        void saveMergeLayout(bool middle);
        void saveSetting(const std::string& key, const std::optional<std::wstring>& value, const std::string& failed);
        void setStatus(const std::string& text);
        void addTestClassEdit(newui::MenuBar& bar);
        void setFolderText(const std::string& folder);
        // The header the folder's index finds className defined in for the .newui at documentPath
        // (cpptools::classDefinitionFile); empty when it doesn't, or can't tell which.
        std::string classHeaderFromIndex(const std::string& className, const std::string& documentPath) const;
        void saveSession();
        // The folder to open at the start: the command line's, else the last one if it is still there; empty for none.
        std::string startFolder() const;
        // Reads the settings file into Settings and reports its problems in Output.
        void loadSettings();
        // Reloads the settings file whenever it changes (needs the run loop going).
        void watchSettings();

        IdeOptions options_;
        std::unique_ptr<CodeToolsVsix::SettingsFile> settingsFile_;
        std::unique_ptr<newui::FileWatcher> settingsWatcher_;
        std::filesystem::path sessionPath_;
        Session session_;
        IdeContext context_;
        ExplorerController* explorer_ = nullptr;
        OutputController* output_ = nullptr;
        DebuggerController* debugger_ = nullptr;
        BuildController* build_ = nullptr;
        McpController* mcp_ = nullptr;
        ClaudeController* claude_ = nullptr;
        WorkspaceController* workspace_ = nullptr;
        RunController* run_ = nullptr;
        ProgramUsageController* usage_ = nullptr;   // owned (createOwned)
        ProfileController* profiler_ = nullptr;     // owned (createOwned)
        ProfileCodeController* profiledCode_ = nullptr;   // the same
        ProfileHeatController* heat_ = nullptr;     // the same
        NewFileController* newFile_ = nullptr;
        NewProjectController* newProject_ = nullptr;
        AddTargetController* addTarget_ = nullptr;
        TerminalController* terminal_ = nullptr;
        ScriptingController* scripting_ = nullptr;
        BobService* bobService_ = nullptr;   // owned (createOwned)
        BobLanguageController* bob_ = nullptr;   // owned (createOwned)
        BobClassesController* bobClasses_ = nullptr;   // owned (createOwned)
        CppLanguageController* cpp_ = nullptr;   // owned (createOwned)
        DesignerCommandsController* designerCommands_ = nullptr;
        FormatController* format_ = nullptr;   // owned (createOwned)
        GitController* git_ = nullptr;         // owned (createOwned), as those below
        GitDiffController* gitDiffs_ = nullptr;
        HistoryController* history_ = nullptr;
        GitEditorController* gitEditors_ = nullptr;
        ConflictController* conflicts_ = nullptr;
        MergeController* merges_ = nullptr;
        ChangesController* changes_ = nullptr;
        BranchController* branches_ = nullptr;
        RepositoryController* repository_ = nullptr;
        SshKeyController* sshKeys_ = nullptr;
        HostsController* hosts_ = nullptr;
        HostWorkController* hostWork_ = nullptr;
        HostFolderController* hostFolder_ = nullptr;
        HostConflictController* hostConflicts_ = nullptr;
        LanguageCommandsController* languageCommands_ = nullptr;   // owned (createOwned)
        ReferencesController* references_ = nullptr;   // owned (createOwned), as the next three
        QuickPickController* quickPick_ = nullptr;
        GoToController* goTo_ = nullptr;
        FindInFilesController* findInFiles_ = nullptr;
        ToolbarsController* toolbars_ = nullptr;
        newui::StatusPane* statusMessage_ = nullptr;
        newui::StatusPane* statusDebug_ = nullptr;
        newui::StatusPane* statusFolder_ = nullptr;
    };
}
