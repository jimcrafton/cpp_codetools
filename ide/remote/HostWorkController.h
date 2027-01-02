#pragma once

#include "../IdeContext.h"
#include "../QuickPickController.h"

#include <build/process.h>
#include <dbg/isession.h>
#include <remote/cores.h>
#include <remote/debuggers.h>
#include <remote/process.h>
#include <remote/push.h>
#include <remote/terminal.h>

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace codetools
{
    class BuildController;
    class GitController;
    class HostFolderController;
    class HostsController;
    class TerminalController;
    class WorkspaceController;

    // What a connected host does for the open folder (docs/remote-host-plan.md, RH-2, RH-3): Tools > Push to Host, a program built here that runs
    // there (RunController asks), a program built there, both with or without a debugger, a core dump there, and the backend that builds there
    // (BuildController asks).
    // One thing at a time; only the user starts any. Base: newui::Controller. Owner: the root view (createOwned).
    class HostWorkController : public newui::Controller, private QuickPickProvider
    {
    public:
        static constexpr std::size_t kMaxShown = 20;             // files named in Output, of each kind
        static constexpr std::size_t kMaxLineBytes = 64u << 10;  // a longer line of the program's output is dropped

        struct Program
        {
            std::string target;
            bool debug = false;               // onDebugReady instead of running it
            bool inTerminal = true;           // run() sets it, from the setting
            bool bob = false;                 // built here by bobc: says so when it has no debug information
            std::string there;                // built there: its path; exe and files are empty then
            std::string cwdThere;
            std::filesystem::path exe;        // built here: sent first
            std::vector<std::string> args;
            build::Environment env;           // on top of the host's
            std::vector<std::string> files;   // sent along: files and folders, relative to the open folder
            std::filesystem::path cwd;        // here; one that is sent is used there
        };

        ~HostWorkController() override;

        void bind(IdeContext& context, HostsController& hosts, GitController& git, WorkspaceController& workspace, BuildController& build,
                  TerminalController& terminals, QuickPickController& quickPick, HostFolderController& hostFolder);
        bool connected() const;
        bool busy() const { return working_ || process_.running() || (terminal_ && terminal_->running()); }
        // The program that runs there without a debugger, "app on Dev box"; empty: none.
        std::string program() const { return process_.running() || (terminal_ && terminal_->running()) ? program_ : std::string(); }
        // The open project's work folder on the connected host.
        std::string workFolder() const;
        // Where it is built there, and its files in that: the work folder and the pushed project, or for a folder opened on the host just that one.
        std::string buildRoot() const;
        std::string sourceFolder() const;
        // Sends the program with its files, and runs it in the Terminal panel's Program tab, where it is typed to, or (as the user set it) with its
        // output in Output's Program tab. False, and why.
        bool run(Program program, std::string& error);
        // Lists the core dumps there, for the user to pick one or name another; it is opened with onDebugReady.
        void pickCore();
        struct DebugStart
        {
            std::string target;
            dbg::LaunchOptions options;
            std::unique_ptr<dbg::IDebugSession> debugger;   // for the listener to take
        };
        // The program (or the core dump) is there, and so is a debugger for it.
        newui::Delegate<HostWorkController, DebugStart&> onDebugReady;
        void cancel();
        // After HostsController::shutdown(): nothing on the host is waited for then.
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        std::string placeholder() const override { return "Open a core dump on the host"; }
        void start(QuickPickModel& model) override;
        void picked(const QuickPickItem& item) override;
        void openCore(const std::string& path);

        void push();
        // `work` on the worker; what it gives back runs on this thread after it.
        void start(std::function<std::function<void()>()> work);
        void launch(const std::shared_ptr<remote::Agent>& agent, const std::string& host, const std::string& name, const remote::HostProcessOptions& options, bool inTerminal);
        // A new terminal in the Program tab, for one program. nullptr: there is none, said.
        std::shared_ptr<remote::HostTerminal> newTerminal(const std::shared_ptr<remote::Agent>& agent, const std::string& host, const std::string& name);
        // On the worker: finds the debugger; what it gives back starts it.
        std::function<void()> prepareDebug(const std::shared_ptr<remote::Agent>& agent, const remote::HostInfo& info, const std::string& host, const std::string& wanted, const Program& program,
                                           const remote::HostProcessOptions& there, remote::DebugPlace place, const std::string& bobScript);
        // On the worker: bobDebug.py, for lldb, into the work folder's debug/. Its path there; empty: why not.
        std::string sendBobScript(remote::Agent& agent, const std::string& host, const remote::DebugPlace& place, const std::string& script, std::string& error);
        // On the worker. nullopt: none, and why.
        std::optional<remote::HostDebugger> findDebugger(const std::shared_ptr<remote::Agent>& agent, const std::string& host, const std::string& wanted, std::string& error);
        static std::string wantedDebugger(const std::string& host);   // the setting
        void notStarted(const Program& program, const std::string& why);
        // To the status line and Output.
        void report(const std::string& host, const std::string& place, const remote::PushResult& result);
        void say(const std::string& text);

        IdeContext* context_ = nullptr;
        HostsController* hosts_ = nullptr;
        GitController* git_ = nullptr;
        HostFolderController* hostFolder_ = nullptr;
        WorkspaceController* workspace_ = nullptr;
        remote::SumCache sums_;
        std::atomic<bool> cancel_{false};
        bool working_ = false;
        TerminalController* terminals_ = nullptr;
        QuickPickController* quickPick_ = nullptr;
        std::vector<remote::HostCore> cores_;     // what the quick pick shows
        std::string program_;              // the last one started without a debugger, and where
        remote::HostProcess process_;
        std::shared_ptr<remote::HostTerminal> terminal_;   // of the last program run without a debugger
        std::thread worker_;
    };
}
