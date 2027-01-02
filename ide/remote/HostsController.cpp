#include "HostsController.h"

#include "../Askpass.h"
#include "../CommandsController.h"
#include "../OutputController.h"
#include "../WorkspaceController.h"
#include "../terminal/TerminalController.h"

#include <remote/debuggers.h>
#include <remote/shell.h>

#include <Settings.h>

#include <newui/bundle.h>
#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <algorithm>
#include <utility>

namespace codetools
{
    namespace
    {
        constexpr std::size_t kMaxTools = 100;   // from one host
        constexpr const char* kEditHosts = "edit";   // the item's id; a host's is its place in the list

        std::vector<TerminalProfile> terminalProfile(const remote::Host& host, const std::filesystem::path& sshConfig, std::string& error)
        {
            const std::unique_ptr<remote::HostConnection> connection = remote::connectionTo(host, build::currentEnvironment(), sshConfig, error);
            if (connection == nullptr)
            {
                return {};
            }
            return { { host.name, TerminalProfile::Kind::Custom, build::commandLine(connection->terminal()) } };
        }
    }

    HostsController::HostsController() = default;
    HostsController::~HostsController() = default;

    void HostsController::bind(IdeContext& context, QuickPickController& quickPick, TerminalController& terminal, WorkspaceController& workspace, TestPlaces places)
    {
        context_ = &context;
        quickPick_ = &quickPick;
        terminal_ = &terminal;
        workspace_ = &workspace;
        places_ = std::move(places);
        askpass_ = createOwned<Askpass>();
        askpass_->bind(context, "ssh");
        context.commands->add(hostCommand({ "remote.connect", [this]() { pick(For::Connect); } }));
        context.commands->add(hostCommand({ "remote.terminal", [this]() { pick(For::Terminal); } }));
        context.commands->add(hostCommand({ "remote.disconnect", [this]() { disconnect(); }, [this]() { return agent_ != nullptr; } }));
        connect(terminal.onMoreProfiles, [this](TerminalController&, std::vector<TerminalProfile>& more) {
            std::vector<std::string> problems;
            for (const remote::Host& host : hosts(problems))
            {
                std::string error;
                for (TerminalProfile& profile : terminalProfile(host, places_.sshConfig, error))
                {
                    more.push_back(std::move(profile));
                }
            }
            return newui::SyncReturn::Handled;
        });
    }

    void HostsController::folderChanging()
    {
        if (agent_ != nullptr)
        {
            disconnect();
        }
    }

    void HostsController::shutdown()
    {
        if (context_ == nullptr)
        {
            return;
        }
        stop();
        askpass_->shutdown();
        newui::RunLoop::current().cancelPosts(this);
    }

    void HostsController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    std::vector<remote::Host> HostsController::hosts(std::vector<std::string>& problems)
    {
        using Settings = CodeToolsVsix::Settings;
        return remote::readHosts(newui::wideToUtf8(Settings::instance().getString(Settings::kRemoteHosts)), problems);
    }

    void HostsController::pick(For what)
    {
        for_ = what;
        quickPick_->open(*this);
    }

    void HostsController::pickForFolder()
    {
        pick(For::Folder);
    }

    void HostsController::folderPicked(bool opened)
    {
        if (forFolder_ && !opened && agent_ != nullptr)
        {
            disconnect();
        }
        forFolder_ = false;
    }

    std::string HostsController::nameOf(const std::string& shown)
    {
        std::vector<std::string> problems;
        for (const remote::Host& host : hosts(problems))
        {
            if (host.shown() == shown)
            {
                return host.name;
            }
        }
        return shown;
    }

    std::string HostsController::placeholder() const
    {
        return for_ == For::Connect ? "Connect to a host" : for_ == For::Folder ? "Open a folder on a host" : "Open a terminal on a host";
    }

    void HostsController::start(QuickPickModel& model)
    {
        std::vector<std::string> problems;
        std::vector<QuickPickItem> items;
        for (const remote::Host& host : hosts(problems))
        {
            QuickPickItem item;
            item.text = host.name;
            item.detail = host.shown();
            item.id = std::to_string(items.size());
            items.push_back(std::move(item));
        }
        const bool none = items.empty();
        QuickPickItem edit;
        edit.text = "Edit Hosts...";
        edit.detail = "Options, Remote Hosts";
        edit.id = kEditHosts;
        items.push_back(std::move(edit));
        model.add(std::move(items));
        model.setNote(!problems.empty() ? problems.front() : none ? "No hosts yet. Add one in Options: Dev box = ssh me@devbox" : "");
    }

    void HostsController::picked(const QuickPickItem& item)
    {
        // Once the popup is gone: a dialog may follow.
        if (item.id == kEditHosts)
        {
            newui::RunLoop::current().post(this, [this]() { context_->commands->run("tools.options"); });
            return;
        }
        std::vector<std::string> problems;
        for (const remote::Host& host : hosts(problems))
        {
            if (host.name == item.text)
            {
                newui::RunLoop::current().post(this, [this, host, what = for_]() {
                    if (what == For::Folder && agent() != nullptr && host_.shown() == host.shown())
                    {
                        onFolderWanted(*this);
                    }
                    else if (what != For::Terminal)
                    {
                        connectTo(host, what == For::Folder);
                    }
                    else
                    {
                        openTerminal(host);
                    }
                });
                return;
            }
        }
    }

    void HostsController::connectTo(const remote::Host& host, bool forFolder)
    {
        stop();
        forFolder_ = forFolder;
        std::string error;
        remote::Agent::Options options;
        options.env = build::currentEnvironment();
        const std::unique_ptr<remote::HostConnection> connection = remote::connectionTo(host, options.env, places_.sshConfig, error);
        if (connection == nullptr)
        {
            say("Can't connect to " + host.name + ": " + error);
            return;
        }
        const AskpassHooks hooks = askpass_->hooks();
        for (const auto& [name, value] : connection->environment())
        {
            options.env[name] = value;
        }
        for (const auto& [name, value] : hooks.env)
        {
            options.env[name] = value;
        }
        const std::string home = places_.hostHome.empty() ? std::string() : "export HOME=" + remote::shellQuote(places_.hostHome) + "; ";
        options.args = connection->run(home + remote::Agent::script(), !hooks.env.empty());
        options.programs = std::filesystem::u8path(newui::Bundle::instance().executableDir()) / kProgramsFolder;
        std::vector<std::string> problems;
        options.toolFolders = remote::toolFolders(newui::wideToUtf8(CodeToolsVsix::Settings::instance().getString(CodeToolsVsix::Settings::kRemoteToolFolders)), host.name, problems);
        for (const std::string& problem : problems)
        {
            OutputController::append("Options > Remote Hosts > Tool folders on hosts: " + problem);
        }
        ++run_;
        remote::Agent::Events events;
        events.probed = [this, post = poster()](const remote::HostInfo& info, bool missing) {
            post([this, info, missing]() { probed(info, missing); });
        };
        events.ready = [this, post = poster()]() { post([this]() { ready(); }); };
        events.closed = [this, post = poster()](const std::string& problem) { post([this, problem]() { closed(problem); }); };
        events.errorLine = [](const std::string& line) { OutputController::append(line); };
        host_ = host;
        agent_ = std::make_shared<remote::Agent>();
        if (hooks.started)
        {
            hooks.started(agent_->process());   // before it runs: it may ask at once
        }
        say("Connecting to " + host.name + " (" + host.shown() + ")...");
        if (!agent_->start(options, std::move(events), error))
        {
            stop();
            say("Can't connect to " + host.name + ": " + error);
        }
        context_->commands->invalidate();
    }

    std::function<void(std::function<void()>)> HostsController::poster()
    {
        return [this, run = run_, loop = &newui::RunLoop::current()](std::function<void()> then) {
            loop->post(this, [this, run, then = std::move(then)]() {
                if (run == run_)
                {
                    then();
                }
            });
        };
    }

    void HostsController::probed(const remote::HostInfo& info, bool missing)
    {
        askpass_->finished();   // signed in: nothing asks any more
        info_ = info;
        const std::string host = host_.shown();
        const bool folder = workspace_->hasFolder() && !forFolder_;
        const bool known = !folder || workspace_->hostAllowed(host);
        if (missing || !known)
        {
            std::string question = std::string("Connect") + (folder ? " this folder" : "") + " to " + host_.name + " (" + host + ", " + info.shown() + ")?";
            if (missing)
            {
                question += "\n\ncodetools puts a small helper program into ~/.codetools/agent there. It runs as you, only while you are connected.";
            }
            const std::uint64_t run = run_;
            const bool yes = newui::Dialog::showMessageBox(context_->frame->frameHandle(), question, "Connect to Host", newui::MessageBoxButtons::YesNo,
                                                           newui::MessageBoxIcon::Question) == newui::DialogResult::Yes;
            if (run != run_)
            {
                return;   // it was lost, or stopped, while the question was open
            }
            if (!yes)
            {
                stop();
                say("Not connected to " + host_.name + ".");
                return;
            }
            if (!known)
            {
                workspace_->allowHost(host);
            }
        }
        agent_->proceed();
    }

    void HostsController::ready()
    {
        say("Connected to " + host_.name + ": " + info_.shown());
        onConnectionChanged(*this);
        if (forFolder_)
        {
            onFolderWanted(*this);
        }
        context_->commands->invalidate();
        const auto tools = std::make_shared<std::vector<Tool>>();   // the agent's thread fills it, and gives it away with the last message
        agent_->open("tools", "{}", [this, tools, post = poster()](remote::Message& message) {
            if (message.type == "tool" && tools->size() < kMaxTools)
            {
                tools->push_back({ message.text("name"), message.text("path"), message.text("version") });
            }
            else if (message.type == "end" && message.text("error").empty())
            {
                post([this, tools]() { listTools(*tools); });
            }
            return true;
        });
    }

    void HostsController::listTools(const std::vector<Tool>& tools)
    {
        struct Kind
        {
            const char* title;
            std::vector<std::string> names;
        };
        static const std::vector<Kind> kinds = { { "C++ compiler", { "g++", "clang++" } }, { "CMake", { "cmake" } }, { "Build tool", { "ninja", "make" } },
                                                 { "Git", { "git" } }, { "Debugger", { "lldb-dap", "gdb" } } };
        for (const Kind& kind : kinds)
        {
            bool any = false;
            for (const std::string& name : kind.names)
            {
                for (const Tool& tool : tools)
                {
                    if (tool.name == name || tool.name.rfind(name + "-", 0) == 0)   // lldb-dap-20
                    {
                        any = true;
                        OutputController::append(std::string("    ") + kind.title + ": " + (tool.version.empty() ? tool.name : tool.version) + "  (" + tool.path + ")");
                    }
                }
            }
            if (!any)
            {
                OutputController::append(std::string("    ") + kind.title + ": none found");
            }
        }
    }

    void HostsController::closed(const std::string& problem)
    {
        const bool was = agent_->ready();
        stop();
        say((was ? "Disconnected from " : "Can't connect to ") + host_.name + ": " + problem);
    }

    void HostsController::disconnect()
    {
        const bool was = agent_->ready();
        stop();
        say(was ? "Disconnected from " + host_.name + "." : "Stopped connecting to " + host_.name + ".");
    }

    void HostsController::stop()
    {
        ++run_;
        askpass_->finished();   // first: a question that waits ends
        if (agent_ != nullptr)
        {
            agent_->stop();     // ends it and all it runs; a worker may hold on to the object
            agent_.reset();
            onConnectionChanged(*this);
        }
        context_->commands->invalidate();
    }

    void HostsController::openTerminal(const remote::Host& host)
    {
        std::string error;
        const std::vector<TerminalProfile> profile = terminalProfile(host, places_.sshConfig, error);
        if (profile.empty())
        {
            say("Can't open a terminal on " + host.name + ": " + error);
            return;
        }
        terminal_->open(profile.front());
    }

    void HostsController::say(const std::string& text)
    {
        context_->status(text);
        OutputController::append(text);
    }
}
