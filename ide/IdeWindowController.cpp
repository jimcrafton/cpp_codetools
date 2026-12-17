#include "IdeWindowController.h"

#include "BuildController.h"
#include "ClaudeController.h"
#include "CommandsController.h"
#include "DebuggerController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpController.h"
#include "OutputController.h"

#include <Settings.h>
#include <SettingsFile.h>

#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/filewatcher.h>
#include <newui/frame.h>
#include <newui/menus.h>
#include <newui/rootview.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <stdexcept>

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
            {"File/Open Folder...", "file.openFolder"},
            {"File/Open File...", "file.openFile"},
            {"File/Save", "file.save"},
            {"File/Close Tab", "file.closeTab"},
            {"File/Exit", "file.exit"},
            {"View/Explorer", "view.explorer"},
            {"View/Output", "view.output"},
            {"View/Debug", "view.debug"},
            {"View/Build", "view.build"},
            {"View/Problems", "view.problems"},
            {"View/Left Area", "view.leftArea"},
            {"View/Bottom Area", "view.bottomArea"},
            {"View/Reset Layout", "view.resetLayout"},
            {"Build/Configure", "build.configure"},
            {"Build/Build", "build.build"},
            {"Build/Rebuild", "build.rebuild"},
            {"Build/Clean", "build.clean"},
            {"Build/Cancel Build", "build.cancel"},
            {"Debug/Start Debugging...", "debug.start"},
            {"Debug/Attach to Process...", "debug.attach"},
            {"Debug/Open Crash Dump...", "debug.openDump"},
            {"Debug/Continue", "debug.continue"},
            {"Debug/Step Over", "debug.stepOver"},
            {"Debug/Step Into", "debug.stepInto"},
            {"Debug/Step Out", "debug.stepOut"},
            {"Debug/Break", "debug.break"},
            {"Debug/Detach", "debug.detach"},
            {"Debug/Stop Debugging", "debug.stop"},
            {"Debug/Toggle Breakpoint", "debug.toggleBreakpoint"},
            {"View/Claude", "view.claude"},
            {"View/Claude Usage", "view.claudeUsage"},
            {"View/Claude Log", "view.claudeLog"},
            {"Claude/Open Panel", "claude.ask"},
            {"Claude/Ask About Active Document", "claude.askAboutActiveDocument"},
            {"Claude/New Conversation", "claude.newConversation"},
            {"Claude/Stop", "claude.stop"},
        };
    }

    IdeWindowController::IdeWindowController(newui::Frame& frame, IdeOptions options, std::filesystem::path sessionPath)
        : newui::FrameController(frame), options_(std::move(options)), sessionPath_(std::move(sessionPath)), session_(Session::load(sessionPath_))
    {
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
        mcp_ = root.createOwned<McpController>(*explorer_, *output_, *debugger_, *build_);
        claude_ = root.createOwned<ClaudeController>(*mcp_, *explorer_);
        if (!options_.claudeSidecar.empty())
        {
            claude_->setSidecarOverride(options_.claudeSidecar, {options_.claudeScenario});
        }
        if (!options_.claudeAccountReply.empty())
        {
            claude_->setAccountReplyOverride(options_.claudeAccountReply);
        }
        claude_->setSettingsPath(settingsFile_->path());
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
        debugger_->bind(context_);
        mcp_->bind(context_);
        claude_->bind(context_);
        addViewCommands();
        context_.docks->build();
        context_.docks->restore(session_.docks);
        bindMenus();

        connect(context_.docks->onStatusText, [this](newui::DockController&, const std::string& text) {
            setStatus(text);
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onFolderChanged, [this](ExplorerController&, const std::string& folder) {
            setFolderText(folder);
            build_->setFolder(folder);
            return newui::SyncReturn::Handled;
        });

        CodeToolsVsix::DebugLaunchChoice& launch = debugger_->launchChoice();
        launch.exe = options_.debugExe.empty() ? session_.debugExe : options_.debugExe;
        launch.args = session_.debugArgs;
        launch.cwd = session_.debugCwd;
        launch.symbolPath = session_.debugSymbols;
        build_->setPreferredPreset(session_.buildPreset);
        build_->setPreferredTarget(session_.buildTarget);
        mcp_->setApprovedFolders(session_.mcpApprovedFolders);
        mcp_->setApprovedFiles(session_.mcpApprovedFiles);
        mcp_->setApprovedDumps(session_.mcpApprovedDumps);
        mcp_->setApprovedReads(session_.mcpApprovedReads);

        // Timers and the explorer's background work need the loop running: started from its first task.
        const std::string folder = options_.folder.empty() ? session_.folder : options_.folder;
        const bool maximized = session_.maximized;
        newui::RunLoop::current().post(this, [this, folder, maximized]() {
            output_->start();
            build_->start();
            debugger_->start();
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
                ::ShowWindow(frame().frameHandle(), SW_MAXIMIZE);
            }
            explorer_->openFolder(folder);
        });
        OutputController::append("codetools started");
    }

    void IdeWindowController::addViewCommands()
    {
        CommandsController& commands = *context_.commands;
        newui::DockController& docks = *context_.docks;
        commands.add({"file.exit", [this]() { ::PostMessage(frame().frameHandle(), WM_CLOSE, 0, 0); }});
        commands.add(mcpSafe({"view.explorer", [&docks]() { docks.showPanel("explorer"); }}));
        commands.add(mcpSafe({"view.output", [&docks]() { docks.showPanel("output"); }}));
        commands.add(mcpSafe({"view.debug", [&docks]() { docks.showPanel("debug"); }}));
        commands.add(mcpSafe({"view.leftArea", [&docks]() { docks.toggle(newui::DockSide::Left); }, {}, newui::vkLetterB, newui::kmCtrl}));
        commands.add(mcpSafe({"view.bottomArea", [&docks]() { docks.toggle(newui::DockSide::Bottom); }, {}, newui::vkLetterJ, newui::kmCtrl}));
        commands.add(mcpSafe({"view.resetLayout", [&docks]() { docks.resetLayout(); }}));
    }

    void IdeWindowController::bindMenus()
    {
        auto* bar = need<newui::MenuBar>(frame(), "menuBar");
        for (const std::string& missing : context_.commands->bindMenus(*bar, kMenuBindings))
        {
            OutputController::append("menu binding not found: " + missing);
        }
    }

    void IdeWindowController::setStatus(const std::string& text)
    {
        if (statusMessage_ != nullptr)
        {
            statusMessage_->setText(text);
        }
    }

    void IdeWindowController::setFolderText(const std::string& folder)
    {
        statusFolder_->setText(folder);
        frame().setTitle(folder.empty() ? "codetools" : "codetools - " + folder);
    }

    void IdeWindowController::saveSession()
    {
        WINDOWPLACEMENT placement{};
        placement.length = sizeof(placement);
        if (frame().frameHandle() != nullptr && ::GetWindowPlacement(frame().frameHandle(), &placement))
        {
            const RECT& r = placement.rcNormalPosition;
            session_.left = r.left;
            session_.top = r.top;
            session_.width = r.right - r.left;
            session_.height = r.bottom - r.top;
            session_.maximized = placement.showCmd == SW_SHOWMAXIMIZED;
        }
        session_.docks = context_.docks->state();
        session_.folder = explorer_->folder();
        const CodeToolsVsix::DebugLaunchChoice& launch = debugger_->launchChoice();
        session_.debugExe = launch.exe.u8string();
        session_.debugArgs = launch.args;
        session_.debugCwd = launch.cwd.u8string();
        session_.debugSymbols = launch.symbolPath;
        const std::string preset = build_->selectedPreset();
        if (!preset.empty())
        {
            session_.buildPreset = preset;
        }
        session_.buildTarget = build_->preferredTarget();
        session_.mcpApprovedFolders = mcp_->approvedFolders();
        session_.mcpApprovedFiles = mcp_->approvedFiles();
        session_.mcpApprovedDumps = mcp_->approvedDumps();
        session_.mcpApprovedReads = mcp_->approvedReads();
        session_.save(sessionPath_);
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

    void IdeWindowController::frameWillClose()
    {
        saveSession();
        settingsWatcher_.reset();
        CodeToolsVsix::Settings::instance().setRunLoop(nullptr);   // the singleton outlives this loop
        newui::RunLoop::current().cancelPosts(this);
        // Views go with the window: what holds on to them lets go first.
        // The debugger first: ending the session wakes debug_* calls waiting for a stop, so the pipe's threads can be joined.
        debugger_->shutdown();
        mcp_->shutdown();
        build_->shutdown();
        explorer_->shutdown();
        context_.documents->closeAll();
    }
}
