#pragma once

#include "../IdeContext.h"

#include <build/process.h>
#include <remote/process.h>
#include <remote/push.h>

#include <newui/controllers.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace codetools
{
    class BuildController;
    class GitController;
    class HostsController;
    class WorkspaceController;

    // What a connected host does for the open folder (docs/remote-host-plan.md, RH-2, RH-3): Tools > Push to Host, a program built here that runs
    // there (RunController asks), and the backend that builds there (BuildController asks). One thing at a time; only the user starts any. Base: newui::Controller. Owner: the root view (createOwned).
    class HostWorkController : public newui::Controller
    {
    public:
        static constexpr std::size_t kMaxShown = 20;             // files named in Output, of each kind
        static constexpr std::size_t kMaxLineBytes = 64u << 10;  // a longer line of the program's output is dropped

        struct Program
        {
            std::string target;
            std::filesystem::path exe;
            std::vector<std::string> args;
            build::Environment env;
            std::vector<std::string> files;   // sent along: files and folders, relative to the open folder
            std::filesystem::path cwd;        // here; one that is sent is used there
        };

        ~HostWorkController() override;

        void bind(IdeContext& context, HostsController& hosts, GitController& git, WorkspaceController& workspace, BuildController& build);
        bool connected() const;
        bool busy() const { return working_ || process_.running(); }
        // Sends the program with its files, and runs it: its output goes to the Program tab. False, and why.
        bool run(const Program& program, std::string& error);
        void cancel();
        // After HostsController::shutdown(): nothing on the host is waited for then.
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        void push();
        // `work` on the worker; what it gives back runs on this thread after it.
        void start(std::function<std::function<void()>()> work);
        void launch(const std::shared_ptr<remote::Agent>& agent, const std::string& host, const std::string& name, const remote::HostProcessOptions& options);
        // To the status line and Output.
        void report(const std::string& host, const std::string& place, const remote::PushResult& result);
        void say(const std::string& text);

        IdeContext* context_ = nullptr;
        HostsController* hosts_ = nullptr;
        GitController* git_ = nullptr;
        WorkspaceController* workspace_ = nullptr;
        remote::SumCache sums_;
        std::atomic<bool> cancel_{false};
        bool working_ = false;
        remote::HostProcess process_;
        std::thread worker_;
    };
}
