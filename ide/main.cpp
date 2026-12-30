// codetools: the IDE shell. The window comes from Resources/codetools.newui; IdeWindowController builds the rest.

#include "IdeWindowController.h"

#include <build/bobanalysis.h>
#include <CppDiagnostics.h>
#include <NativeEditor.h>

#ifdef CPPTOOLS_GUI_AUTOMATION
#include <newui/automation.h>
#endif
#include <newui/application.h>
#include <newui/bundle.h>
#include <newui/frame.h>
#include <newui/rootview.h>
#include <newui/utils.h>
#include <paths/paths.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

// Defined in the reflectgen-generated .cpp (newui target).
extern void registerReflectionData();

namespace
{
    // Tests (--record-path-touches): every path paths::CheckedPath asks the filesystem about, one UTF-8 line each, so a
    // GUI test can show a share was never touched.
    struct PathTouchLog
    {
        static std::filesystem::path& file()
        {
            static std::filesystem::path path;
            return path;
        }
        static void record(const std::wstring& path)
        {
            static std::mutex mutex;
            std::lock_guard<std::mutex> lock(mutex);
            std::ofstream(file(), std::ios::app | std::ios::binary) << std::filesystem::path(path).u8string() << "\n";
        }
    };
}

int main(int argc, char** argv)
{
    registerReflectionData();
    // The editors build their root views with this module handle (the DLL's, in VS); here it is the exe.
    CodeToolsVsix::NativeEditManager::setModuleHandle(::GetModuleHandleW(nullptr));

    // Arguments: [folder] [--no-restore] [--debug-exe <exe>] [--automation <pipe>] [--no-mcp] [--session <file>] [--settings <file>] [--mcp-pipe <name>]
    //            [--claude-sidecar <exe> --claude-scenario <name>] [--claude-account-reply <file>] [--ssh-config <file>] [--test-host-home <folder>] [--record-path-touches <file>]
    codetools::IdeOptions options;
    std::string automationPipe;
    std::filesystem::path sessionPath = codetools::Session::defaultPath();
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--automation" && i + 1 < argc)
        {
            automationPipe = argv[++i];
        }
        else if (arg == "--session" && i + 1 < argc)
        {
            sessionPath = std::filesystem::u8path(argv[++i]);   // tests keep theirs apart from the user's
        }
        else if (arg == "--settings" && i + 1 < argc)
        {
            options.settingsPath = std::filesystem::u8path(argv[++i]);   // tests again
        }
        else if (arg == "--mcp-pipe" && i + 1 < argc)
        {
            options.mcpPipe = newui::utf8ToWide(argv[++i]);   // a test's own pipe name
        }
        else if (arg == "--claude-sidecar" && i + 1 < argc)
        {
            options.claudeSidecar = std::filesystem::u8path(argv[++i]);   // tests: the fake sidecar
        }
        else if (arg == "--ssh-config" && i + 1 < argc)
        {
            options.sshConfig = std::filesystem::u8path(argv[++i]);   // tests: a host of their own
        }
        else if (arg == "--test-host-home" && i + 1 < argc)
        {
            options.hostHome = argv[++i];   // tests: the agent goes there, not into the user's home folder
        }
        else if (arg == "--claude-account-reply" && i + 1 < argc)
        {
            options.claudeAccountReply = std::filesystem::u8path(argv[++i]);   // tests: the account's answer, from a file
        }
        else if (arg == "--record-path-touches" && i + 1 < argc)
        {
            PathTouchLog::file() = std::filesystem::u8path(argv[++i]);
            paths::setTouchObserver(&PathTouchLog::record);
        }
        else if (arg == "--claude-tool-log" && i + 1 < argc)
        {
            options.claudeToolLog = std::filesystem::u8path(argv[++i]);   // instead of %LOCALAPPDATA%\codetools\claude-tool-log
        }
        else if (arg == "--test-hold-diagnostics" && i + 1 < argc)
        {
            CodeToolsVsix::CppDocument::setTestHold(std::filesystem::u8path(argv[++i]));   // tests: the diagnostics wait while it exists
        }
#ifdef CPPCODETOOLS_BOB_FAULT_HOOKS
        else if (arg == "--test-bob-faults")
        {
            build::BobAnalysis::setTestFaults(true);   // tests: a "# bob-test-fault: null" line crashes bob
        }
#endif
        else if (arg == "--test-class-edit" && i + 1 < argc)
        {
            options.testClassEdit = std::filesystem::u8path(argv[++i]);
        }
        else if (arg == "--claude-scenario" && i + 1 < argc)
        {
            options.claudeScenario = argv[++i];
        }
        else if (arg == "--no-restore")
        {
            options.restoreFolder = false;   // start without the last folder
        }
        else if (arg == "--no-mcp")
        {
            options.mcp = false;
        }
        else if (arg == "--debug-exe" && i + 1 < argc)
        {
            options.debugExe = argv[++i];
        }
        else if (options.folder.empty())
        {
            std::error_code ec;
            options.folder = std::filesystem::absolute(std::filesystem::path(arg), ec).u8string();   // its state is kept by its full path
        }
    }

    newui::Application& app = newui::Application::instance();
    app.setName("codetools");
    newui::Frame* frame = app.createFrame<newui::Frame>();
    app.setFrame(frame);
    frame->setName("codetools");
    if (!newui::Bundle::instance().loadFrame(*frame))
    {
        std::printf("codetools: could not load Resources/codetools.newui\n");
        app.freeFrames();
        return 1;
    }
    auto* window = new codetools::IdeWindowController(*frame, options, sessionPath);
    frame->addComponent(window);
    window->applySavedBounds();
    // The controller is freed before app.run() returns, so a load error is read as it goes.
    std::string loadError;
    window->onFreeing() += [&loadError, window](newui::Component&) {
        loadError = window->loadError();
        return newui::SyncReturn::Handled;
    };

#ifdef CPPTOOLS_GUI_AUTOMATION
    if (!automationPipe.empty())
    {
        newui::Automation::expose(frame->rootView());
        if (!newui::Automation::start(automationPipe, app.runLoop()))
        {
            std::printf("codetools: could not start automation on pipe '%s'\n", automationPipe.c_str());
        }
    }
#endif
    app.run();
#ifdef CPPTOOLS_GUI_AUTOMATION
    newui::Automation::stop();
#endif
    if (!loadError.empty())
    {
        std::printf("codetools: %s\n", loadError.c_str());
        return 1;
    }
    return 0;
}
