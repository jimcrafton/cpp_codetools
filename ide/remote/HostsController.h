#pragma once

#include "../IdeContext.h"
#include "../QuickPickController.h"

#include <remote/agent.h>
#include <remote/host.h>

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace codetools
{
    class Askpass;
    class TerminalController;
    class WorkspaceController;

    // Tools > Connect to Host, Open Terminal on Host and Disconnect from Host (docs/remote-host-plan.md). The hosts are the user's setting;
    // only the user connects, so neither MCP nor a script can, and a folder's first connection to a host asks. Opening another folder
    // disconnects. Base: newui::Controller. Owner: the root view (createOwned).
    class HostsController : public newui::Controller, private QuickPickProvider
    {
    public:
        static constexpr const char* kProgramsFolder = "agents";   // beside codetools.exe: the agent for each kind of host

        // Tests: their own ssh config instead of the user's, and a home folder on the host for the agent.
        struct TestPlaces
        {
            std::filesystem::path sshConfig;
            std::string hostHome;
        };

        HostsController();
        ~HostsController() override;

        void bind(IdeContext& context, QuickPickController& quickPick, TerminalController& terminal, WorkspaceController& workspace, TestPlaces places);
        // Another folder is about to open: a connection was made for this one.
        void folderChanging();
        // The connection; null until there is one. Who keeps it finds its calls fail once it has ended.
        std::shared_ptr<remote::Agent> agent() const { return agent_ != nullptr && agent_->ready() ? agent_ : nullptr; }
        const remote::Host& host() const { return host_; }
        const remote::HostInfo& info() const { return info_; }
        // agent() is another one now, or null.
        newui::Delegate<HostsController> onConnectionChanged;
        // For File > Open Folder on Host: the user picks a host, and once connected onFolderWanted is called. folderPicked() ends that; false: no
        // folder was opened, so a connection made only for one ends.
        void pickForFolder();
        void folderPicked(bool opened);
        newui::Delegate<HostsController> onFolderWanted;
        // Its name in the setting now; else `shown` itself.
        static std::string nameOf(const std::string& shown);
        void shutdown();

    protected:
        void beforeDestruction() override;

    private:
        enum class For { Connect, Terminal, Folder };
        struct Tool
        {
            std::string name;
            std::string path;
            std::string version;
        };

        static std::vector<remote::Host> hosts(std::vector<std::string>& problems);   // as the setting has them now

        std::string placeholder() const override;
        void start(QuickPickModel& model) override;
        void picked(const QuickPickItem& item) override;

        void pick(For what);
        void connectTo(const remote::Host& host, bool forFolder);
        void probed(const remote::HostInfo& info, bool missing);
        void ready();
        void listTools(const std::vector<Tool>& tools);
        void closed(const std::string& problem);
        void disconnect();
        void stop();   // the connection, made or being made
        std::function<void(std::function<void()>)> poster();   // posts for this connection only
        void openTerminal(const remote::Host& host);
        void say(const std::string& text);   // status line and Output

        IdeContext* context_ = nullptr;
        QuickPickController* quickPick_ = nullptr;
        TerminalController* terminal_ = nullptr;
        Askpass* askpass_ = nullptr;   // owned (createOwned)
        WorkspaceController* workspace_ = nullptr;
        TestPlaces places_;
        For for_ = For::Connect;
        bool forFolder_ = false;                  // the connection is to open a folder there, not for the one that is open
        remote::Host host_;                       // agent_'s
        remote::HostInfo info_;                   // what it said it is
        std::uint64_t run_ = 0;                   // what an earlier connection posts is dropped
        std::shared_ptr<remote::Agent> agent_;    // null: no connection
    };
}
