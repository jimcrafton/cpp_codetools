#include "IdeWindowController.h"

#include "BobClassesController.h"
#include "BobLanguageController.h"
#include "BobService.h"
#include "CppLanguageController.h"
#include "DesignerCommandsController.h"
#include "LanguageCommandsController.h"
#include "BuildController.h"
#include "ClaudeController.h"
#include "CommandsController.h"
#include "DebuggerController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpController.h"
#include "AddTargetController.h"
#include "NewFileController.h"
#include "NewProjectController.h"
#include "OptionsCatalog.h"
#include "OptionsDialog.h"
#include "OutputController.h"
#include "FindInFilesController.h"
#include "FormatController.h"
#include "git/BranchController.h"
#include "git/ChangesController.h"
#include "git/ConflictController.h"
#include "git/MergeController.h"
#include "git/RepositoryController.h"
#include "git/SshKeyController.h"
#include "remote/HostConflictController.h"
#include "remote/HostFolderController.h"
#include "remote/HostWorkController.h"
#include "remote/HostsController.h"
#include "git/GitController.h"
#include "git/GitDiffController.h"
#include "git/HistoryController.h"
#include "git/GitEditorController.h"
#include "git/GitModel.h"
#include "GoToController.h"
#include "QuickPickController.h"
#include "profile/ProfileCodeController.h"
#include "profile/ProfileController.h"
#include "profile/ProfileHeatController.h"
#include "profile/ProgramUsageController.h"
#include "ReferencesController.h"
#include "RunController.h"
#include "ToolbarTray.h"
#include "ToolbarsController.h"
#include "WorkspaceController.h"
#include "hosts/BuildHostController.h"
#include "hosts/ClassHostController.h"
#include "hosts/CreateHostController.h"
#include "hosts/DebuggerHostController.h"
#include "hosts/DesignerHostController.h"
#include "hosts/DocumentHostController.h"
#include "hosts/ShellHostsController.h"
#include "hosts/GitHostController.h"
#include "hosts/ProfileHostController.h"
#include "hosts/SymbolHostController.h"
#include "hosts/TerminalHostController.h"
#include "scripting/ScriptingController.h"
#include "terminal/TerminalController.h"

#include <Settings.h>
#include <SettingsFile.h>
#include <ThemeEvents.h>

#include <newui/application.h>
#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/filewatcher.h>
#include <newui/frame.h>
#include <newui/menus.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>
#include <paths/paths.h>
#include <optional>

#include <ClassEdits.h>
#include <cpptools/classapi.h>
#include <json5/json5_input.hpp>
#include <json5/json5_reflect.hpp>

#include <fstream>
#include <iterator>

#include <stdexcept>

namespace codetools
{
    // --test-class-edit's file.
    struct TestClassEditStep
    {
        int offset = 0;
        int length = 0;
        std::string text;
    };
    struct TestClassEditFile
    {
        std::string path;
        std::vector<TestClassEditStep> edits;
    };
    struct TestClassEdit
    {
        std::string label;
        std::vector<std::string> subjects;
        std::vector<std::string> checks;
        std::vector<TestClassEditFile> files;
    };
}

JSON5_CLASS(codetools::TestClassEditStep, offset, length, text)
JSON5_CLASS(codetools::TestClassEditFile, path, edits)
JSON5_CLASS(codetools::TestClassEdit, label, subjects, checks, files)

namespace codetools
{
    namespace
    {
        template <typename T>
        T* need(newui::Frame& frame, const char* name)
        {
            auto* view = dynamic_cast<T*>(frame.rootView().findView(name));
            if (view == nullptr)
            {
                throw std::runtime_error(std::string("codetools.newui has no view named \"") + name + "\"");
            }
            return view;
        }

        // Menu item -> command id.
        const std::vector<std::pair<std::string, std::string>> kMenuBindings = {
            {"File/New Project...", "file.newProject"},
            {"File/New File...", "file.newFile"},
            {"File/New/Class Diagram", "file.newClassDiagram"},
            {"File/Open Folder...", "file.openFolder"},
            {"File/Open Folder on Host...", "remote.openFolder"},
            {"File/Open File...", "file.openFile"},
            {"File/Save", "file.save"},
            {"File/Save All", "file.saveAll"},
            {"File/Close Tab", "file.closeTab"},
            {"File/Exit", "file.exit"},
            {"Edit/Undo", "edit.undo"},
            {"Edit/Redo", "edit.redo"},
            {"Edit/Undo Last Class Edit", "edit.undoClassEdit"},
            {"Edit/Find...", "edit.find"},
            {"Edit/Go to File...", "go.file"},
            {"Edit/Go to Symbol in File...", "go.symbolInFile"},
            {"Edit/Go to Symbol in Workspace...", "go.symbol"},
            {"Edit/Find in Files...", "edit.findInFiles"},
            {"Edit/Go to Definition", "edit.goToDefinition"},
            {"Edit/Switch Header/Source", "go.headerSource"},
            {"Edit/Find All References", "edit.findReferences"},
            {"Edit/Next Reference", "references.next"},
            {"Edit/Previous Reference", "references.previous"},
            {"Edit/Rename...", "edit.rename"},
            {"Edit/Quick Fix", "edit.quickFix"},
            {"Edit/Complete", "edit.complete"},
            {"Edit/Format Document", "edit.formatDocument"},
            {"Edit/Format Selection", "edit.formatSelection"},
            {"View/Command Palette...", GoToController::kPaletteCommand},
            {"View/Explorer", "view.explorer"},
            {"View/Output", "view.output"},
            {"View/Debug", "view.debug"},
            {"View/Build", "view.build"},
            {"View/Problems", "view.problems"},
            {"View/References", "view.references"},
            {"View/Performance", "view.performance"},
            {"View/Changes", "view.changes"},
            {"Git/Commit...", "view.changes"},
            {"Git/Repository", "view.repository"},
            {"Git/History", "git.history"},
            {"Git/History of This File", "git.fileHistory"},
            {"Git/Changes in This File", "git.diffFile"},
            {"Git/Changes Not Staged Yet", "git.diffStaging"},
            {"Git/Next Change", "git.nextChange"},
            {"Git/Previous Change", "git.previousChange"},
            {"Git/Next Change in Diff, or Conflict", "git.nextInDiff"},
            {"Git/Previous Change in Diff, or Conflict", "git.previousInDiff"},
            {"Git/Merge Conflict/Keep Mine", "git.keepMine"},
            {"Git/Merge Conflict/Keep Theirs", "git.keepTheirs"},
            {"Git/Merge Conflict/Keep Both", "git.keepBoth"},
            {"Git/Merge Conflict/Compare Mine and Theirs", "git.compareConflict"},
            {"Git/Merge Conflict/Open Merge Editor", "git.mergeEditor"},
            {"Git/Merge Conflict/Keep All Mine in This File", "git.keepAllMine"},
            {"Git/Merge Conflict/Keep All Theirs in This File", "git.keepAllTheirs"},
            {"Git/Show Change at Caret", "git.showChange"},
            {"Git/Switch Branch...", "git.switchBranch"},
            {"Git/Create Branch...", "git.createBranch"},
            {"Git/Delete Branch...", "git.deleteBranch"},
            {"Git/Stash Changes...", "git.stash"},
            {"Git/Create Tag...", "git.createTag"},
            {"Git/Add Remote...", "git.addRemote"},
            {"Git/Add Worktree...", "git.addWorktree"},
            {"Git/SSH Keys...", "git.sshKeys"},
            {"Git/Fetch", "git.fetch"},
            {"Git/Pull", "git.pull"},
            {"Git/Push", "git.push"},
            {"Git/Stop the Running Command", "git.stop"},
            {"Git/Refresh", "git.refresh"},
            {"Git/Trust This Folder's Git Settings", "git.trustFolder"},
            {"View/Terminal", "view.terminal"},
            {"View/Python Console", "view.pythonConsole"},
            {"View/Left Area", "view.leftArea"},
            {"View/Bottom Area", "view.bottomArea"},
            {"View/Reset Layout", "view.resetLayout"},
            {"Build/Configure", "build.configure"},
            {"Build/Build", "build.build"},
            {"Build/Rebuild", "build.rebuild"},
            {"Build/Clean", "build.clean"},
            {"Build/Build Installer", "build.installer"},
            {"Build/Installer Settings...", "build.installerSettings"},
            {"Build/Show Installer in Explorer", "build.showInstaller"},
            {"Build/Cancel Build", "build.cancel"},
            {"Debug/Start or Continue", "debug.continue"},
            {"Debug/Start Without Debugging", "run.start"},
            {"Debug/Run on Host", "run.host"},
            {"Debug/Profile", "profile.start"},
            {"Debug/Stop Profiling", "profile.stop"},
            {"Debug/Open Profile...", "profile.open"},
            {"Debug/Heat in Editors", "profile.heat"},
            {"Debug/Launch Settings...", "run.settings"},
            {"Debug/Start Debugging...", "debug.start"},
            {"Debug/Attach to Process...", "debug.attach"},
            {"Debug/Open Crash Dump...", "debug.openDump"},
            {"Debug/Open Core Dump on Host...", "debug.openHostCore"},
            {"Debug/Step Over", "debug.stepOver"},
            {"Debug/Step Into", "debug.stepInto"},
            {"Debug/Step Out", "debug.stepOut"},
            {"Debug/Break", "debug.break"},
            {"Debug/Detach", "debug.detach"},
            {"Debug/Stop", "debug.stop"},
            {"Debug/Restart", "debug.restart"},
            {"Debug/Toggle Breakpoint", "debug.toggleBreakpoint"},
            {"Debug/Enable or Disable Breakpoint", "debug.toggleBreakpointEnabled"},
            {"View/Claude", "view.claude"},
            {"View/Claude Usage", "view.claudeUsage"},
            {"View/Claude Log", "view.claudeLog"},
            {"Claude/Open Panel", "claude.ask"},
            {"Claude/Ask About Active Document", "claude.askAboutActiveDocument"},
            {"Claude/Fix Selected Problem", "claude.fixProblem"},
            {"Claude/Fix Build Errors", "claude.fixBuildErrors"},
            {"Claude/Ask About Selection", "claude.askAboutSelection"},
            {"Claude/Explain Selection", "claude.explainSelection"},
            {"Claude/Fix Selection", "claude.fixSelection"},
            {"Claude/Ask Why the Program Stopped", "claude.askWhy"},
            {"Claude/New Conversation", "claude.newConversation"},
            {"Claude/Stop", "claude.stop"},
            {"Tools/Connect to Host...", "remote.connect"},
            {"Tools/Push to Host", "remote.push"},
            {"Tools/Merge Changes on Host...", "remote.conflicts"},
            {"Tools/Open Terminal on Host...", "remote.terminal"},
            {"Tools/Disconnect from Host", "remote.disconnect"},
            {"Tools/Options...", "tools.options"},
        };
    }

    IdeWindowController::IdeWindowController(newui::Frame& frame, IdeOptions options, std::filesystem::path sessionPath)
        : newui::FrameController(frame), options_(std::move(options)), sessionPath_(std::move(sessionPath)), session_(Session::load(sessionPath_))
    {
        std::vector<std::string> notes;
        if (migrateSession(sessionPath_, WorkspaceController::privateRoot(sessionPath_), session_, notes))
        {
            session_.save(sessionPath_);
        }
        for (const std::string& note : notes)
        {
            OutputController::append("workspace: " + note);
        }
    }

    IdeWindowController::~IdeWindowController() = default;

    void IdeWindowController::applySavedBounds()
    {
        frame().setBounds(newui::Rect(float(session_.left), float(session_.top), float(session_.width), float(session_.height)));
    }

    void IdeWindowController::frameDidLoad()
    {
        newui::Frame& window = frame();
        newui::RootView& root = window.rootView();
        statusMessage_ = need<newui::StatusPane>(window, "statusMessage");
        statusDebug_ = need<newui::StatusPane>(window, "statusDebug");
        statusFolder_ = need<newui::StatusPane>(window, "statusFolder");
        CodeToolsVsix::Settings::instance().setRunLoop(&newui::RunLoop::current());
        loadSettings();

        context_.frame = &window;
        context_.status = [this](const std::string& text) { setStatus(text); };
        context_.commands = root.createOwned<CommandsController>(root);
        context_.docks = root.createOwned<newui::DockController>(window);
        context_.docks->setDockStyle(newui::DockSide::Left, newui::DockStyle::Tabbed);
        context_.docks->setDockStyle(newui::DockSide::Bottom, newui::DockStyle::Tabbed);
        context_.docks->setDockStyle(newui::DockSide::Right, newui::DockStyle::Tabbed);
        context_.documents = root.createOwned<DocumentsController>(*need<newui::SubView>(window, "documentArea"));
        explorer_ = root.createOwned<ExplorerController>();
        output_ = root.createOwned<OutputController>();
        debugger_ = root.createOwned<DebuggerController>();
        build_ = root.createOwned<BuildController>();
        mcp_ = root.createOwned<McpController>(*explorer_, *debugger_, *build_);
        claude_ = root.createOwned<ClaudeController>(*mcp_, *explorer_, *build_, *debugger_);
        workspace_ = root.createOwned<WorkspaceController>(session_, sessionPath_);
        run_ = root.createOwned<RunController>();
        usage_ = root.createOwned<ProgramUsageController>();
        profiler_ = root.createOwned<ProfileController>();
        profiledCode_ = root.createOwned<ProfileCodeController>();
        heat_ = root.createOwned<ProfileHeatController>();
        newFile_ = root.createOwned<NewFileController>();
        newProject_ = root.createOwned<NewProjectController>();
        addTarget_ = root.createOwned<AddTargetController>();
        terminal_ = root.createOwned<TerminalController>();
        scripting_ = root.createOwned<ScriptingController>();
        bobService_ = root.createOwned<BobService>();
        bob_ = root.createOwned<BobLanguageController>();
        bobClasses_ = root.createOwned<BobClassesController>();
        cpp_ = root.createOwned<CppLanguageController>();
        languageCommands_ = root.createOwned<LanguageCommandsController>();
        format_ = root.createOwned<FormatController>();
        designerCommands_ = root.createOwned<DesignerCommandsController>();
        references_ = root.createOwned<ReferencesController>();
        git_ = root.createOwned<GitController>();
        gitDiffs_ = root.createOwned<GitDiffController>();
        history_ = root.createOwned<HistoryController>();
        gitEditors_ = root.createOwned<GitEditorController>();
        conflicts_ = root.createOwned<ConflictController>();
        merges_ = root.createOwned<MergeController>();
        changes_ = root.createOwned<ChangesController>();
        branches_ = root.createOwned<BranchController>();
        repository_ = root.createOwned<RepositoryController>();
        sshKeys_ = root.createOwned<SshKeyController>();
        hosts_ = root.createOwned<HostsController>();
        hostWork_ = root.createOwned<HostWorkController>();
        hostFolder_ = root.createOwned<HostFolderController>();
        hostConflicts_ = root.createOwned<HostConflictController>();
        quickPick_ = root.createOwned<QuickPickController>();
        goTo_ = root.createOwned<GoToController>();
        findInFiles_ = root.createOwned<FindInFilesController>();
        context_.output = output_;
        auto* documentHost = root.createOwned<DocumentHostController>();
        auto* shellHosts = root.createOwned<ShellHostsController>(*build_);
        documentHost->bind(context_);
        auto* buildHost = root.createOwned<BuildHostController>(*build_);
        auto* classHost = root.createOwned<ClassHostController>(*explorer_);
        auto* symbolHost = root.createOwned<SymbolHostController>(*references_, *explorer_, *findInFiles_,
                                                                    std::vector<LanguageController*>{ cpp_, bob_ });
        auto* designerHost = root.createOwned<DesignerHostController>();
        auto* debuggerHost = root.createOwned<DebuggerHostController>(*debugger_, *run_);
        auto* createHost = root.createOwned<CreateHostController>(*build_, *explorer_);
        const std::filesystem::path settings = settingsFile_ != nullptr ? settingsFile_->path() : std::filesystem::path();
        createHost->bind(context_, settings.empty() ? settings : settings.parent_path() / "templates");
        designerHost->bind(context_);
        shellHosts->bind(context_);
        buildHost->bind(context_);
        classHost->bind(context_);
        symbolHost->bind(context_);
        auto* gitHost = root.createOwned<GitHostController>(*git_, *explorer_);
        gitHost->bind(context_);
        context_.hosts.documents = documentHost;
        context_.hosts.commands = shellHosts;
        context_.hosts.problems = shellHosts;
        context_.hosts.output = shellHosts;
        context_.hosts.build = buildHost;
        context_.hosts.cmake = buildHost;
        context_.hosts.classes = classHost;
        context_.hosts.symbols = symbolHost;
        context_.hosts.git = gitHost;
        context_.hosts.usage = usage_;
        context_.hosts.undo = classHost;
        context_.hosts.scripts = scripting_;
        context_.hosts.designer = designerHost;
        context_.hosts.debugger = debuggerHost;
        context_.hosts.create = createHost;
        context_.hosts.profiles = root.createOwned<ProfileHostController>(*profiler_, *profiledCode_, *explorer_, *git_);
        context_.hosts.terminal = root.createOwned<TerminalHostController>(*terminal_, *explorer_, *build_);
        if (!options_.claudeSidecar.empty())
        {
            claude_->setSidecarOverride(options_.claudeSidecar, {options_.claudeScenario});
        }
        if (!options_.claudeAccountReply.empty())
        {
            claude_->setAccountReplyOverride(options_.claudeAccountReply);
        }
        if (!options_.claudeToolLog.empty())
        {
            claude_->setToolLogFolder(options_.claudeToolLog);
        }
        else if (const std::string folder = newui::SpecialFolders::localAppData(); !folder.empty())
        {
            claude_->setToolLogFolder(std::filesystem::u8path(folder) / "codetools" / "claude-tool-log");
        }

        // Panels go into the docks in this order; then the docks are built and the saved layout applied.
        context_.documents->bind(context_);
        explorer_->bind(context_);
        output_->bind(context_);
        build_->bind(context_);
        references_->bind(context_, { bob_, cpp_ });   // its panel beside Problems
        quickPick_->bind(context_);
        goTo_->bind(context_, *quickPick_, *references_, *explorer_, { cpp_, bob_ });
        findInFiles_->bind(context_, *references_, *explorer_);
        debugger_->bind(context_);
        usage_->bind(context_, *run_, *debugger_);
        mcp_->bind(context_);
        claude_->bind(context_);
        WorkspaceController::Parts parts;
        parts.explorer = explorer_;
        parts.build = build_;
        parts.debugger = debugger_;
        parts.mcp = mcp_;
        parts.claude = claude_;
        parts.bob = bobService_;
        workspace_->bind(context_, parts);
        run_->bind(context_, *build_, *debugger_, *workspace_, *explorer_, *hostWork_);
        profiler_->bind(context_, *run_, *build_, *workspace_, *explorer_, *git_, *quickPick_);
        newFile_->bind(context_, *createHost, *explorer_);
        newProject_->bind(context_, *createHost, *explorer_, session_);
        addTarget_->bind(context_, *build_, *explorer_, *createHost);
        terminal_->bind(context_, *explorer_, *build_);
        // A program debugged in a terminal shares the dock's place with the Debug panel.
        connect(debugger_->onStopped, [this](DebuggerController&, const scripting::DebugStop&) {
            terminal_->programPaused("debug");
            return newui::SyncReturn::Handled;
        });
        connect(debugger_->onContinued, [this](DebuggerController&) {
            terminal_->programContinued();
            return newui::SyncReturn::Handled;
        });
        connect(terminal_->commandRun().onFinished, [this](CommandRun&, const FolderChanges& changes) {
            claude_->commandFinished(mcp_->commandCaller(), changes);
            return newui::SyncReturn::Handled;
        });
        scripting_->bind(context_, *explorer_, *build_, *debugger_);
        bobService_->bind(context_, *explorer_, *build_);
        bob_->bind(context_, *build_, *bobService_);
        bobClasses_->bind(context_, *explorer_, *bobService_);
        cpp_->bind(context_, *explorer_, *build_);
        languageCommands_->bind(context_, { bob_, cpp_ });
        designerCommands_->bind(context_);
        format_->bind(context_);
        git_->bind(context_, *explorer_, *workspace_, *hostFolder_);
        gitDiffs_->bind(context_, *git_);
        gitEditors_->bind(context_, *git_);
        profiledCode_->bind(context_, *explorer_, *git_);
        connect(cpp_->onDescribing, [this](CppLanguageController&, const std::string& usr, std::string& more) {
            more = profiledCode_->costOf(usr);
            return newui::SyncReturn::Handled;
        });
        heat_->bind(context_, *profiledCode_, *git_);
        connect(heat_->onShowAsked, [this](ProfileHeatController&, bool show) {
            saveSetting(CodeToolsVsix::Settings::kProfileHeat.key, show ? std::nullopt : std::optional<std::wstring>(L"false"), "The heat's setting is not saved: ");
            return newui::SyncReturn::Handled;
        });
        conflicts_->bind(context_, *git_, *gitDiffs_, *build_);
        merges_->bind(context_, *git_, *gitDiffs_, *conflicts_, *claude_);
        changes_->bind(context_, *git_, *gitDiffs_, *explorer_, *claude_, repository_->model());
        branches_->bind(context_, *git_, *quickPick_);
        history_->bind(context_, *git_, *gitDiffs_, *branches_, *quickPick_);
        repository_->bind(context_, *git_, *gitDiffs_, *history_, *branches_, *changes_, *quickPick_, *sshKeys_);
        sshKeys_->bind(context_, *git_);
        hosts_->bind(context_, *quickPick_, *terminal_, *workspace_, { options_.sshConfig, options_.hostHome });
        hostWork_->bind(context_, *hosts_, *git_, *workspace_, *build_, *terminal_, *quickPick_, *hostFolder_);
        hostFolder_->bind(context_, *hosts_, *workspace_, *explorer_, *quickPick_, sessionPath_.parent_path() / "hosts");
        hostConflicts_->bind(context_, *hostFolder_);
        connect(hostFolder_->onStatusChanged, [this](HostFolderController&) {
            setFolderText(explorer_->folder());
            return newui::SyncReturn::Handled;
        });
        connect(hostConflicts_->onLayoutChosen, [this](HostConflictController&, bool middle) {
            saveMergeLayout(middle);
            return newui::SyncReturn::Handled;
        });
        connect(changes_->onOpenConflicts, [this](ChangesController&, const std::string& file) {
            conflicts_->open(file);
            return newui::SyncReturn::Handled;
        });
        connect(changes_->onOpenMerge, [this](ChangesController&, const std::string& file) {
            merges_->open(file);
            return newui::SyncReturn::Handled;
        });
        connect(merges_->onLayoutChosen, [this](MergeController&, bool middle) {
            saveMergeLayout(middle);
            return newui::SyncReturn::Handled;
        });
        connect(gitEditors_->onShowDiff, [this](GitEditorController&, const std::string& file) {
            const std::string relative = git_->model().relative(file);
            if (!relative.empty())
            {
                gitDiffs_->show(relative, DiffKind::Committed);
            }
            return newui::SyncReturn::Handled;
        });
        connect(gitEditors_->onStageChange, [this](GitEditorController&, const std::string& file, git::LineChange change) {
            const std::string relative = git_->model().relative(file);
            if (!relative.empty())
            {
                gitDiffs_->stageLines(relative, change);
            }
            return newui::SyncReturn::Handled;
        });
        // A Designer's controller is a component of the application's own class: its header is where the index
        // finds that class defined.
        connect(context_.documents->onFindClassHeader, [this](DocumentsController&, const std::string& documentPath,
                                                              const std::string& className, std::string& header) {
            header = classHeaderFromIndex(className, documentPath);
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onFolderChanging, [this](ExplorerController&, const std::string& folder) {
            run_->folderChanging();
            if (!hostFolder_->keepsConnection(folder))
            {
                hosts_->folderChanging();
            }
            return newui::SyncReturn::Handled;
        });
        addViewCommands();
        const std::string folder = startFolder();
        context_.docks->build();
        context_.docks->restore(workspace_->layoutOf(folder));
        bindMenus();
        addToolbars();

        connect(context_.docks->onStatusText, [this](newui::DockController&, const std::string& text) {
            setStatus(text);
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onFolderChanged, [this](ExplorerController&, const std::string& folder) {
            setFolderText(folder);
            context_.commands->invalidate();
            build_->setFolder(folder, hostFolder_->hostName());   // it knows the folder already: bound before this
            git_->setFolder(folder);
            explorer_->setBuildDir(build_->localBuildDir().u8string());   // also when the same folder is opened again
            return newui::SyncReturn::Handled;
        });
        connect(build_->onBuildTreeChanged, [this](BuildController&, const std::string& folder) {
            explorer_->setBuildDir(folder);
            return newui::SyncReturn::Handled;
        });

        connect(newui::Application::instance().onQueryEndSession, [this](newui::Application&, bool& canEnd, std::uint32_t) {
            sessionMayEnd(canEnd);
            return newui::SyncReturn::Handled;
        });
        connect(newui::Application::instance().onEndSession, [this](newui::Application&, bool ending, std::uint32_t) {
            if (!ending)
            {
                ::ShutdownBlockReasonDestroy(newui::win32::toHWND(frame().frameHandle()));   // the user cancelled it
            }
            return newui::SyncReturn::Handled;
        });

        mcp_->setApprovedFolders(session_.mcpApprovedFolders);

        // Timers and the explorer's background work need the loop running: started from its first task.
        const bool maximized = session_.maximized;
        newui::RunLoop::current().post(this, [this, folder, maximized]() {
            output_->start();
            build_->start();
            bobService_->start();
            bob_->start();
            bobClasses_->start();
            cpp_->start();
            debugger_->start();
            git_->start();
            gitEditors_->start();
            profiledCode_->start();
            heat_->start();
            conflicts_->start();
            merges_->start();
            watchSettings();
            if (options_.mcp)
            {
                mcp_->start(options_.mcpPipe);
            }
            newui::RunLoop::current().postDelayed(this, std::chrono::milliseconds(250), [this]() {
                statusDebug_->setText(debugger_->stateText());
                return false;   // repeats
            });
            if (maximized)
            {
                ::ShowWindow(newui::win32::toHWND(frame().frameHandle()), SW_MAXIMIZE);
            }
            explorer_->openFolder(folder);   // and with it the folder's state (WorkspaceController)
            if (!options_.debugExe.empty())
            {
                debugger_->launchChoice().exe = std::filesystem::u8path(options_.debugExe);
                run_->setAlwaysLaunchChoice(true);
            }
        });
        OutputController::append("codetools started");
    }

    void IdeWindowController::addViewCommands()
    {
        CommandsController& commands = *context_.commands;
        newui::DockController& docks = *context_.docks;
        commands.add({"file.exit", [this]() { ::PostMessage(newui::win32::toHWND(frame().frameHandle()), WM_CLOSE, 0, 0); }});
        commands.add(mcpSafe({"view.explorer", [&docks]() { docks.showPanel("explorer"); }}));
        commands.add(mcpSafe({"view.output", [&docks]() { docks.showPanel("output"); }}));
        commands.add(mcpSafe({"view.debug", [&docks]() { docks.showPanel("debug"); }}));
        commands.add(mcpSafe({"view.leftArea", [&docks]() { docks.toggle(newui::DockSide::Left); }, {}, newui::vkLetterB, newui::kmCtrl}));
        commands.add(mcpSafe({"view.bottomArea", [&docks]() { docks.toggle(newui::DockSide::Bottom); }, {}, newui::vkLetterJ, newui::kmCtrl}));
        commands.add(mcpSafe({"view.resetLayout", [&docks]() { docks.resetLayout(); }}));
        commands.add({"tools.options", [this]() { showOptions(); }});
    }

    void IdeWindowController::showOptions()
    {
        OptionsDialog dialog;
        dialog.setSettingsPath(settingsFile_ != nullptr ? settingsFile_->path() : std::filesystem::path());
        dialog.onApplied = [this]() { loadSettings(); };
        dialog.setAllowedCommands(mcp_->approvedCommands());
        connect(dialog.onCommandRemoved, [this](OptionsDialog&, const AllowedCommand& command) {
            mcp_->removeApprovedCommand(command);
            return newui::SyncReturn::Handled;
        });
        dialog.showModal(&frame());
        if (dialog.openFileRequested() && settingsFile_ != nullptr && !settingsFile_->path().empty())
        {
            context_.documents->open(settingsFile_->path().wstring());
        }
    }

    void IdeWindowController::bindMenus()
    {
        auto* bar = need<newui::MenuBar>(frame(), "menuBar");
        for (const std::string& missing : context_.commands->bindMenus(*bar, kMenuBindings))
        {
            OutputController::append("menu binding not found: " + missing);
        }
        // The palette's names for commands whose menu items are bound elsewhere, or that have none.
        for (const auto& [id, text] : std::vector<std::pair<std::string, std::string>>{
                 { "build.createBobProject", "Build: Create bob Project" },
                 { "file.clearRecent", "File: Clear Recent Folders" },
                 { "file.removeMissingRecent", "File: Remove Missing Recent Folders" },
                 { "script.runActive", "Tools: Run Active File as a Script" } })
        {
            context_.commands->setLabel(id, text);
        }
        if (newui::MenuItem* recent = CommandsController::findMenuItem(*bar, "File/Open Recent"))
        {
            workspace_->bindRecentMenu(*recent);
        }
        if (newui::MenuItem* scripts = CommandsController::findMenuItem(*bar, "Tools/Scripts"))
        {
            scripting_->bindScriptsMenu(*scripts);
        }
        if (!options_.testClassEdit.empty())
        {
            addTestClassEdit(*bar);
        }
    }

    void IdeWindowController::addToolbars()
    {
        newui::RootView& root = frame().rootView();
        auto* tray = new ToolbarTray();
        root.addChild(tray);
        root.reorderChild(tray, 1);   // under the menu bar
        toolbars_ = root.createOwned<ToolbarsController>(*context_.commands, *tray);
        ToolbarSpec standard;
        standard.id = "standard";
        standard.title = "Standard";
        standard.items = { ToolbarItem::run("file.newFile"), ToolbarItem::run("file.openFolder"), ToolbarItem::run("file.openFile"),
                           ToolbarItem::separator(), ToolbarItem::run("file.save"), ToolbarItem::run("file.saveAll"),
                           ToolbarItem::separator(), ToolbarItem::run("edit.undo"), ToolbarItem::run("edit.redo"),
                           ToolbarItem::separator(), ToolbarItem::run("edit.find") };
        ToolbarSpec debug;
        debug.id = "debug";
        debug.title = "Debug";
        debug.items = { ToolbarItem::run("debug.continue"), ToolbarItem::run("run.start"), ToolbarItem::run("debug.break"),
                        ToolbarItem::run("debug.stop"), ToolbarItem::run("debug.restart"), ToolbarItem::separator(),
                        ToolbarItem::run("debug.stepOver"), ToolbarItem::run("debug.stepInto"), ToolbarItem::run("debug.stepOut"),
                        ToolbarItem::separator(), ToolbarItem::run("debug.toggleBreakpoint"), ToolbarItem::run("debug.attach") };
        for (const ToolbarSpec& spec : { standard, build_->toolbar(), build_->hostToolbar(), debug, claude_->toolbar(), designerCommands_->toolbar() })
        {
            for (const std::string& id : toolbars_->add(spec))
            {
                OutputController::append("toolbar command not found: " + id);
            }
        }
        auto* bar = need<newui::MenuBar>(frame(), "menuBar");
        format_->bindMenu({ { CommandsController::findMenuItem(*bar, "Edit/Format Document"), "edit.formatDocument" },
                            { CommandsController::findMenuItem(*bar, "Edit/Format Selection"), "edit.formatSelection" } });
        for (const std::string& missing : context_.commands->bindMenus(*bar, { { "View/Reset Toolbars", "toolbars.reset" } }))
        {
            OutputController::append("menu binding not found: " + missing);
        }
        if (newui::MenuItem* menu = CommandsController::findMenuItem(*bar, "View/Toolbars"))
        {
            toolbars_->bindMenu(*menu);
        }
        using CodeToolsVsix::Settings;
        toolbars_->setLayout(newui::wideToUtf8(Settings::instance().getString(Settings::kToolbarsLayout)));
        connect(Settings::instance().onChanged, [this](Settings& settings, const std::string& key) {
            if (key == Settings::kToolbarsLayout.key)
            {
                toolbars_->setLayout(newui::wideToUtf8(settings.getString(Settings::kToolbarsLayout)));
            }
            return newui::SyncReturn::Handled;
        });
        // Views re-read their roles by themselves; what built colors of its own (editors, the Claude panel) hears of it here. Once
        // for a switch: every window of the application passes the system's message on.
        connect(newui::UIColorManager::instance().onThemeChanged, [this](newui::UIColorManager&) {
            if (!themePosted_)
            {
                themePosted_ = true;
                newui::RunLoop::current().post(this, [this]() {
                    themePosted_ = false;
                    CodeToolsVsix::ThemeEvents::instance().onChanged(CodeToolsVsix::ThemeEvents::instance());
                });
            }
            return newui::SyncReturn::Ignored;
        });
        connect(gitDiffs_->onSideBySideChosen, [this](GitDiffController&, bool sideBySide) {
            saveSetting(CodeToolsVsix::Settings::kDiffLayout.key, sideBySide ? L"\"side by side\"" : L"\"unified\"", "How diffs open is not saved: ");
            return newui::SyncReturn::Handled;
        });
        connect(changes_->onHistory, [this](ChangesController&, const std::string& file) {
            history_->showFile(file);
            return newui::SyncReturn::Handled;
        });
        connect(history_->onFoldChosen, [this](HistoryController&, bool folded) {
            saveSetting(CodeToolsVsix::Settings::kHistoryShows.key, folded ? L"\"branches and merges\"" : L"\"every commit\"", "What the History tab shows is not saved: ");
            return newui::SyncReturn::Handled;
        });
        connect(toolbars_->onLayoutChanged, [this](ToolbarsController&) {
            saveToolbars();
            return newui::SyncReturn::Handled;
        });
    }

    void IdeWindowController::saveToolbars()
    {
        const std::string layout = toolbars_->layout();
        const std::optional<std::wstring> value =
            layout.empty() ? std::nullopt : std::optional<std::wstring>(newui::utf8ToWide("\"" + layout + "\""));   // ids and words only
        saveSetting(CodeToolsVsix::Settings::kToolbarsLayout.key, value, "The toolbars are not saved: ");
    }

    void IdeWindowController::saveSetting(const std::string& key, const std::optional<std::wstring>& value, const std::string& failed)
    {
        const std::string problem = OptionsCatalog::writeChanges(settingsFile_->path(), {}, { KeyChange{ key, value } });
        if (!problem.empty())
        {
            setStatus(failed + problem);
            return;
        }
        loadSettings();   // the setting is what the file says
    }

    // Tests only (--test-class-edit): a class edit read from a file, since nothing in the UI makes one before CL-3b.
    void IdeWindowController::addTestClassEdit(newui::MenuBar& bar)
    {
        CodeToolsVsix::ClassEdits& edits = context_.documents->classEdits();
        edits.addCheck(CodeToolsVsix::ClassEdits::kTestCheck, &CodeToolsVsix::ClassEdits::testMarkerCheck);
        context_.commands->add({"test.applyClassEdit", [this]() {
            std::string text;
            TestClassEdit read;
            std::ifstream in(options_.testClassEdit, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (text.empty() || json5::from_string(text, read))
            {
                setStatus("test class edit: " + options_.testClassEdit.u8string() + " cannot be read");
                return;
            }
            CodeToolsVsix::ClassEdit edit;
            edit.label = read.label;
            edit.subjects = read.subjects;
            edit.checks = read.checks;
            for (const TestClassEditFile& file : read.files)
            {
                CodeToolsVsix::ClassEditFile changed{newui::utf8ToWide(file.path), {}};
                for (const TestClassEditStep& step : file.edits)
                {
                    changed.edits.push_back(CodeToolsVsix::ByteEdit{static_cast<std::size_t>(step.offset), static_cast<std::size_t>(step.length), step.text});
                }
                edit.files.push_back(std::move(changed));
            }
            std::string error;
            setStatus(context_.documents->classEdits().apply(edit, error) ? "applied \"" + edit.label + "\"" : error);
        }});
        if (newui::MenuItem* menu = CommandsController::findMenuItem(bar, "Edit"))
        {
            menu->addChild(new newui::MenuItem("Apply Test Class Edit"));
        }
        context_.commands->bindMenus(bar, {{"Edit/Apply Test Class Edit", "test.applyClassEdit"}});
    }

    void IdeWindowController::setStatus(const std::string& text)
    {
        if (statusMessage_ != nullptr)
        {
            statusMessage_->setText(text);
        }
    }

    std::string IdeWindowController::classHeaderFromIndex(const std::string& className, const std::string& documentPath) const
    {
        const cpptools::ProjectIndex* index = explorer_ != nullptr ? explorer_->index() : nullptr;
        return index != nullptr ? cpptools::classDefinitionFile(*index, className, documentPath) : std::string();
    }

    void IdeWindowController::setFolderText(const std::string& folder)
    {
        const std::string there = hostFolder_->title();   // a copy of a host's folder is shown as that one
        statusFolder_->setText(there.empty() ? folder : hostFolder_->status());
        frame().setTitle(folder.empty() ? "codetools" : "codetools - " + (there.empty() ? folder : there));
    }

    void IdeWindowController::saveMergeLayout(bool middle)
    {
        saveSetting(CodeToolsVsix::Settings::kMergeLayout.key, middle ? L"\"in the middle\"" : L"\"below\"", "Where the result of a merge shows is not saved: ");
    }

    void IdeWindowController::saveSession()
    {
        WINDOWPLACEMENT placement{};
        placement.length = sizeof(placement);
        if (frame().frameHandle() != nullptr && ::GetWindowPlacement(newui::win32::toHWND(frame().frameHandle()), &placement))
        {
            const RECT& r = placement.rcNormalPosition;
            session_.left = r.left;
            session_.top = r.top;
            session_.width = r.right - r.left;
            session_.height = r.bottom - r.top;
            session_.maximized = placement.showCmd == SW_SHOWMAXIMIZED;
        }
        session_.mcpApprovedFolders = mcp_->approvedFolders();
        session_.save(sessionPath_);   // the folder and the recent list are kept by WorkspaceController
        workspace_->save();
    }

    std::string IdeWindowController::startFolder() const
    {
        if (!options_.folder.empty())
        {
            return options_.folder;
        }
        if (!options_.restoreFolder || session_.folder.empty())
        {
            return std::string();
        }
        std::error_code ec;
        if (paths::CheckedPath::check(newui::utf8ToWide(session_.folder)).isLocal() &&
            !std::filesystem::is_directory(std::filesystem::u8path(session_.folder), ec))
        {
            OutputController::append("workspace: " + session_.folder + " no longer exists and was not opened again");
            return std::string();
        }
        return session_.folder;
    }

    void IdeWindowController::loadSettings()
    {
        if (settingsFile_ == nullptr)
        {
            const std::filesystem::path path = options_.settingsPath.empty() ? CodeToolsVsix::SettingsFile::defaultPath() : options_.settingsPath;
            settingsFile_ = std::make_unique<CodeToolsVsix::SettingsFile>(CodeToolsVsix::Settings::instance(), path);
        }
        for (const std::string& problem : settingsFile_->load())
        {
            OutputController::append("settings: " + problem);
        }
    }

    void IdeWindowController::watchSettings()
    {
        const std::filesystem::path& path = settingsFile_->path();
        if (path.empty())
        {
            return;
        }
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);   // a folder that does not exist cannot be watched
        settingsWatcher_ = std::make_unique<newui::FileWatcher>(newui::RunLoop::current());
        if (settingsWatcher_->watchFile(newui::normalizePath(path.u8string())) == newui::FileWatcher::kInvalidWatch)
        {
            OutputController::append("settings: cannot watch " + path.u8string() + "; changes need a restart");
            return;
        }
        settingsWatcher_->onChanged.add([this](newui::FileWatcher&, const newui::FileWatcher::Changes&) {
            loadSettings();
            return newui::SyncReturn::Handled;
        });
    }

    void IdeWindowController::frameShouldClose(bool& canClose)
    {
        canClose = canClose && context_.documents->mayCloseAll() && hostFolder_->mayClose();
    }

    void IdeWindowController::sessionMayEnd(bool& canEnd)
    {
        const HWND window = newui::win32::toHWND(frame().frameHandle());
        ::ShutdownBlockReasonDestroy(window);   // an earlier one's
        const std::size_t count = context_.documents->unsavedCount();
        if (count == 0)
        {
            return;
        }
        canEnd = false;
        const std::wstring reason = std::to_wstring(count) + (count == 1 ? L" file has" : L" files have") + L" unsaved edits.";
        ::ShutdownBlockReasonCreate(window, reason.c_str());
        setStatus(newui::wideToUtf8(reason) + " Windows was asked to wait.");
    }

    void IdeWindowController::frameWillClose()
    {
        saveSession();
        settingsWatcher_.reset();
        CodeToolsVsix::Settings::instance().setRunLoop(nullptr);   // the singleton outlives this loop
        newui::RunLoop::current().cancelPosts(this);
        // Views go with the window: what holds on to them lets go first.
        // The debugger first: ending the session wakes debug_* calls waiting for a stop, so the pipe's threads can be joined.
        debugger_->shutdown();
        usage_->shutdown();   // it reads the program that run_ ends
        profiler_->shutdown();   // records it
        run_->shutdown();
        hosts_->shutdown();
        hostWork_->shutdown();
        hostConflicts_->shutdown();
        hostFolder_->shutdown();
        terminal_->shutdown();
        scripting_->shutdown();
        sshKeys_->shutdown();
        repository_->shutdown();
        history_->shutdown();
        branches_->shutdown();
        changes_->shutdown();
        merges_->shutdown();
        conflicts_->shutdown();
        gitEditors_->shutdown();
        heat_->shutdown();
        profiledCode_->shutdown();
        gitDiffs_->shutdown();
        git_->shutdown();
        quickPick_->shutdown();
        goTo_->shutdown();
        findInFiles_->shutdown();
        references_->shutdown();
        bobService_->shutdown();   // before the languages: nothing it was asked is answered after it
        bob_->shutdown();
        bobClasses_->shutdown();
        cpp_->shutdown();
        mcp_->shutdown();
        build_->shutdown();
        explorer_->shutdown();
        context_.documents->closeAll();
    }
}
