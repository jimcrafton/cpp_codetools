#include "IdeWindowController.h"

#include "BuildController.h"
#include "CommandsController.h"
#include "DebuggerController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpController.h"
#include "OutputController.h"

#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/menus.h>
#include <newui/rootview.h>
#include <newui/runloop.h>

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
        };
    }

    IdeWindowController::IdeWindowController(newui::Frame& frame, IdeOptions options, std::filesystem::path sessionPath)
        : newui::FrameController(frame), options_(std::move(options)), sessionPath_(std::move(sessionPath)), session_(Session::load(sessionPath_))
    {
    }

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

        context_.frame = &window;
        context_.status = [this](const std::string& text) { setStatus(text); };
        context_.commands = root.createOwned<CommandsController>(root);
        context_.docks = root.createOwned<newui::DockController>(window);
        context_.docks->setDockStyle(newui::DockSide::Left, newui::DockStyle::Tabbed);
        context_.docks->setDockStyle(newui::DockSide::Bottom, newui::DockStyle::Tabbed);
        context_.documents = root.createOwned<DocumentsController>(*need<newui::SubView>(window, "documentArea"));
        explorer_ = root.createOwned<ExplorerController>();
        output_ = root.createOwned<OutputController>();
        debugger_ = root.createOwned<DebuggerController>();
        build_ = root.createOwned<BuildController>();
        mcp_ = root.createOwned<McpController>(*explorer_, *output_, *debugger_, *build_);

        // Panels go into the docks in this order; then the docks are built and the saved layout applied.
        context_.documents->bind(context_);
        explorer_->bind(context_);
        output_->bind(context_);
        build_->bind(context_);
        debugger_->bind(context_);
        mcp_->bind(context_);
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

        // Timers and the explorer's background work need the loop running: started from its first task.
        const std::string folder = options_.folder.empty() ? session_.folder : options_.folder;
        const bool maximized = session_.maximized;
        newui::RunLoop::current().post(this, [this, folder, maximized]() {
            output_->start();
            build_->start();
            debugger_->start();
            if (options_.mcp)
            {
                mcp_->start();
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
        commands.add({"view.explorer", [&docks]() { docks.showPanel("explorer"); }});
        commands.add({"view.output", [&docks]() { docks.showPanel("output"); }});
        commands.add({"view.debug", [&docks]() { docks.showPanel("debug"); }});
        commands.add({"view.leftArea", [&docks]() { docks.toggle(newui::DockSide::Left); }, {}, newui::vkLetterB, newui::kmCtrl});
        commands.add({"view.bottomArea", [&docks]() { docks.toggle(newui::DockSide::Bottom); }, {}, newui::vkLetterJ, newui::kmCtrl});
        commands.add({"view.resetLayout", [&docks]() { docks.resetLayout(); }});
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
        session_.save(sessionPath_);
    }

    void IdeWindowController::frameWillClose()
    {
        saveSession();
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
