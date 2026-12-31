#include "HostWorkController.h"

#include "HostTerminalSource.h"
#include "HostsController.h"

#include "../BuildController.h"
#include "../CommandsController.h"
#include "../DocumentsController.h"
#include "../OutputController.h"
#include "../WorkspaceController.h"
#include "../git/GitController.h"
#include "../terminal/TerminalController.h"

#include <Settings.h>

#include <remote/cmakebackend.h>
#include <remote/debuggers.h>
#include <remote/elf.h>
#include <remote/shell.h>
#include <remote/work.h>

#include <newui/runloop.h>
#include <newui/utils.h>

#include <chrono>
#include <cstdio>
#include <utility>

namespace codetools
{
    namespace
    {
        std::string count(std::size_t n, const char* what)
        {
            return std::to_string(n) + " " + what + (n == 1 ? "" : "s");
        }

        void list(const std::string& title, const std::vector<std::string>& files)
        {
            for (std::size_t i = 0; i < files.size() && i < HostWorkController::kMaxShown; ++i)
            {
                OutputController::append("    " + title + files[i]);
            }
            if (files.size() > HostWorkController::kMaxShown)
            {
                OutputController::append("    and " + std::to_string(files.size() - HostWorkController::kMaxShown) + " more");
            }
        }
    }

    HostWorkController::~HostWorkController() = default;

    void HostWorkController::bind(IdeContext& context, HostsController& hosts, GitController& git, WorkspaceController& workspace, BuildController& build,
                                  TerminalController& terminals)
    {
        context_ = &context;
        hosts_ = &hosts;
        git_ = &git;
        workspace_ = &workspace;
        terminals_ = &terminals;
        connect(terminals.onProgramEnded, [this](TerminalController&) {
            context_->commands->invalidate();
            return newui::SyncReturn::Handled;
        });
        context.commands->add(hostCommand({ "remote.push", [this]() { push(); }, [this]() { return connected() && workspace_->hasFolder() && !busy(); } }));
        connect(hosts.onConnectionChanged, [this, &build](HostsController&) {
            build.offerHost(connected() ? hosts_->host().name : std::string());
            context_->commands->invalidate();
            return newui::SyncReturn::Handled;
        });
        connect(build.onMakeHostBackend, [this](BuildController& sender, std::shared_ptr<build::Backend>& backend) {
            if (!connected() || !workspace_->hasFolder())
            {
                return newui::SyncReturn::Ignored;
            }
            remote::RemoteCMakeBackend::Options options;
            options.folder = sender.session().folder();
            options.host = hosts_->host().name;
            options.info = hosts_->info();
            options.agent = hosts_->agent();
            options.git = git_->client();
            options.work = workspace_->hostWork();
            backend = std::make_shared<remote::RemoteCMakeBackend>(std::move(options));
            return newui::SyncReturn::Handled;
        });
    }

    bool HostWorkController::connected() const
    {
        return hosts_->agent() != nullptr;
    }

    void HostWorkController::start(std::function<std::function<void()>()> work)
    {
        if (worker_.joinable())
        {
            worker_.join();   // it has ended: working_ is false
        }
        cancel_ = false;
        working_ = true;
        context_->commands->invalidate();
        worker_ = std::thread([this, loop = &newui::RunLoop::current(), work = std::move(work)]() {
            std::function<void()> then = work();
            loop->post(this, [this, then = std::move(then)]() {
                working_ = false;
                then();
                context_->commands->invalidate();
            });
        });
    }

    void HostWorkController::push()
    {
        if (busy() || !connected() || !workspace_->hasFolder())
        {
            return;
        }
        if (!context_->documents->saveAll())
        {
            say("Not pushed: not every file could be saved.");
            return;
        }
        const std::string host = hosts_->host().name;
        const std::string work = workspace_->hostWork();
        say("Pushing to " + host + "...");
        start([this, agent = hosts_->agent(), client = git_->client(), folder = workspace_->folder(), host, work]() -> std::function<void()> {
            remote::PushResult result;
            remote::FileList list = remote::filesOf(folder, client.get(), cancel_, result.error);
            if (result.error.empty())
            {
                result = remote::push(*agent, work, remote::kSourceArea, list.files, sums_, cancel_, {});
                result.notes.insert(result.notes.begin(), list.notes.begin(), list.notes.end());
            }
            return [this, host, work, result = std::move(result)]() { report(host, "~/.codetools/work/" + work + "/" + remote::kSourceArea, result); };
        });
    }

    void HostWorkController::report(const std::string& host, const std::string& place, const remote::PushResult& result)
    {
        if (!result.conflicts.empty())
        {
            const std::size_t n = result.conflicts.size();
            say("Nothing was sent to " + host + ": " + count(n, "file") + (n == 1 ? " was" : " were") + " changed there since the last push.");
            list("changed there: ", result.conflicts);
            OutputController::append("    They are in " + place + " on the host. Keep what you need of them, delete them there, and push again.");
        }
        else if (!result.error.empty())
        {
            say("Not sent to " + host + ": " + result.error);
        }
        else
        {
            say(result.sent.empty() && result.removed.empty() ? "Pushed to " + host + ": it has everything already."
                                                              : "Pushed to " + host + ": " + count(result.sent.size(), "file") + " sent, " + std::to_string(result.removed.size()) + " deleted.");
            list("sent ", result.sent);
            list("deleted ", result.removed);
        }
        for (const std::string& note : result.notes)
        {
            OutputController::append("    " + note);
        }
    }

    bool HostWorkController::run(Program program, std::string& error)
    {
        if (busy() || !connected())
        {
            error = busy() ? "the host is still busy with the last thing; Shift+F5 stops it" : "not connected to a host: Tools > Connect to Host...";
            return false;
        }
        const std::string host = hosts_->host().name;
        const std::string area = remote::kRunArea + remote::nameFrom(program.target.empty() ? program.exe.stem().u8string() : program.target);
        const std::string work = workspace_->hostWork();
        const std::string source = workFolder() + "/" + remote::kSourceArea;
        const std::string there = workFolder() + "/" + area;
        const std::string name = program.there.empty() ? program.exe.filename().u8string() : program.there.substr(program.there.rfind('/') + 1);
        using Settings = CodeToolsVsix::Settings;
        const std::string wanted = remote::debuggerSetting(newui::wideToUtf8(Settings::instance().getString(Settings::kRemoteDebuggers)), host);
        program.inTerminal = Settings::instance().getBool(Settings::kRemoteInTerminal);
        if (program.inTerminal && program.debug)
        {
            program.env.emplace("TERM", "xterm-256color");   // the agent gives it to what it starts itself
        }
        if (!program.debug && !program.inTerminal)
        {
            context_->output->clearProgram();
            context_->output->showProgram();
            OutputController::appendProgram("> " + name + " on " + host);
        }
        if (!program.there.empty())
        {
            remote::HostProcessOptions options;
            options.args = { program.there };
            options.args.insert(options.args.end(), program.args.begin(), program.args.end());
            options.cwd = program.cwdThere;
            options.env.assign(program.env.begin(), program.env.end());
            if (!program.debug)
            {
                launch(hosts_->agent(), host, name, options, program.inTerminal);
                context_->commands->invalidate();
                return true;
            }
            context_->status("Starting the debugger on " + host + "...");
            start([this, agent = hosts_->agent(), info = hosts_->info(), program, host, wanted, options, source]() { return prepareDebug(agent, info, host, wanted, program, options, source); });
            return true;
        }
        context_->status("Sending " + name + " to " + host + "...");
        start([this, agent = hosts_->agent(), info = hosts_->info(), folder = workspace_->folder(), program, host, area, work, there, name, wanted]() -> std::function<void()> {
            remote::PushResult result;
            const std::optional<remote::Program> needs = remote::readProgram(program.exe);
            result.error = needs ? remote::cannotRun(*needs, info) : "it is not a program for Linux";
            remote::FileList list;
            if (result.error.empty())
            {
                list = remote::filesNamed(folder, program.files, cancel_, result.error);
            }
            for (const remote::LocalFile& file : list.files)
            {
                if (file.path == name)
                {
                    result.error = "a file sent along has the program's name";
                }
            }
            if (!result.error.empty())
            {
                return [this, host, name, program, result]() {
                    notStarted(program, result.error);
                    context_->status(name + " can't run on " + host + ": " + result.error);
                };
            }
            const remote::PathMap map(folder, there);
            remote::HostProcessOptions options;
            options.cwd = there;
            const std::string cwd = map.toRemote(program.cwd);
            for (const remote::LocalFile& file : list.files)
            {
                if (!cwd.empty() && (there + "/" + file.path).rfind(cwd + "/", 0) == 0)
                {
                    options.cwd = cwd;
                }
            }
            list.files.push_back({ name, program.exe, true });
            result = remote::push(*agent, work, area, list.files, sums_, cancel_, {});
            result.notes.insert(result.notes.begin(), list.notes.begin(), list.notes.end());
            options.args = { there + "/" + name };
            options.args.insert(options.args.end(), program.args.begin(), program.args.end());
            options.env.assign(program.env.begin(), program.env.end());
            std::function<void()> debug;
            if (program.debug && result.error.empty() && result.conflicts.empty())
            {
                debug = prepareDebug(agent, info, host, wanted, program, options, {});
            }
            return [this, agent, host, name, there, program, result, options, debug]() {
                report(host, there, result);
                if (!result.error.empty() || !result.conflicts.empty() || cancel_)
                {
                    notStarted(program, !result.conflicts.empty() ? "files it was sent with were changed on the host (Output, IDE tab)" : result.error.empty() ? "stopped" : result.error);
                    return;
                }
                if (debug)
                {
                    debug();
                    return;
                }
                launch(agent, host, name, options, program.inTerminal);
            };
        });
        return true;
    }

    std::string HostWorkController::workFolder() const
    {
        return hosts_->info().home + "/.codetools/work/" + workspace_->hostWork();
    }

    void HostWorkController::notStarted(const Program& program, const std::string& why)
    {
        if (program.debug || program.inTerminal)
        {
            say("Not started: " + why);
            return;
        }
        OutputController::appendProgram("== not started: " + why + " ==");
    }

    std::function<void()> HostWorkController::prepareDebug(const std::shared_ptr<remote::Agent>& agent, const remote::HostInfo& info, const std::string& host, const std::string& wanted,
                                                           const Program& program, const remote::HostProcessOptions& there, const std::string& source)
    {
        std::string error;
        std::optional<remote::HostDebugger> debugger;
        std::vector<std::string> environment;
        const std::vector<remote::HostTool> tools = remote::toolsOn(agent, cancel_, error);
        if (error.empty())
        {
            debugger = remote::chooseDebugger(tools, wanted, error);
            error = error.empty() ? "" : "no debugger on " + host + ": " + error;
        }
        if (error.empty() && !there.env.empty())
        {
            environment = remote::hostEnvironment(agent, info.home, there.env, cancel_, error);
        }
        if (!error.empty())
        {
            return [this, program, error]() { notStarted(program, error); };
        }
        return [this, agent, info, host, program, there, source, debugger = *debugger, environment]() {
            if (cancel_)
            {
                notStarted(program, "stopped");
                return;
            }
            const std::string name = there.args.front().substr(there.args.front().rfind('/') + 1);
            const std::shared_ptr<remote::HostTerminal> terminal = program.inTerminal ? newTerminal(agent, host, name) : nullptr;
            if (program.inTerminal && !terminal)
            {
                return;
            }
            DebugStart start;
            start.target = program.target;
            start.options.host = host;
            start.options.terminalShown = terminal != nullptr;
            start.options.exe = std::filesystem::u8path(there.args.front());
            start.options.cwd = std::filesystem::u8path(there.cwd);
            for (std::size_t i = 1; i < there.args.size(); ++i)
            {
                start.options.args += (i == 1 ? "" : " ") + remote::shellQuote(there.args[i]);   // DapSession splits them as a shell does
            }
            start.options.environment = environment;
            start.debugger = remote::debugSession(agent, debugger, info.home,
                                                  source.empty() ? std::nullopt : std::optional<remote::PathMap>(std::in_place, workspace_->folder(), source), terminal);
            say("Debugging " + name + " on " + host + " with " + debugger.program);
            onDebugReady.syncCallFirst(*this, start);
        };
    }

    void HostWorkController::launch(const std::shared_ptr<remote::Agent>& agent, const std::string& host, const std::string& name, const remote::HostProcessOptions& wanted, bool inTerminal)
    {
        if (inTerminal)
        {
            const std::shared_ptr<remote::HostTerminal> terminal = newTerminal(agent, host, name);
            std::string error;
            if (terminal && !terminal->start(wanted, error))
            {
                terminal->ended(std::nullopt);
                say("Not started: " + error);
            }
            else if (terminal)
            {
                terminal_ = terminal;
                say(name + " started on " + host + ", in the Terminal panel");
            }
            return;
        }
        remote::HostProcessOptions options = wanted;
        options.maxLineBytes = kMaxLineBytes;
        options.oversizeLine = [](std::size_t bytes) { OutputController::appendProgram("(a line of " + std::to_string(bytes) + " bytes was left out)"); };
        const auto ended = [this, loop = &newui::RunLoop::current(), name, started = std::chrono::steady_clock::now()](int code, const std::string& problem) {
            char seconds[32];
            std::snprintf(seconds, sizeof(seconds), " (%.1f s)", std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
            const std::string how = !problem.empty() ? ": " + problem : code == build::Process::kKilledExitCode ? " stopped" : " exited with code " + std::to_string(code);
            OutputController::appendProgram("== " + name + how + seconds + " ==");
            loop->post(this, [this]() { context_->commands->invalidate(); });
        };
        std::string error;
        if (!process_.start(agent, options, [](const std::string& line) { OutputController::appendProgram(line); }, ended, error))
        {
            OutputController::appendProgram("== not started: " + error + " ==");
            return;
        }
        context_->status(name + " started on " + host);
    }

    std::shared_ptr<remote::HostTerminal> HostWorkController::newTerminal(const std::shared_ptr<remote::Agent>& agent, const std::string& host, const std::string& name)
    {
        auto terminal = std::make_shared<remote::HostTerminal>(agent);
        std::string error;
        if (!terminals_->showProgram(name + " on " + host, std::make_unique<HostTerminalSource>(terminal), error))
        {
            say("Not started: " + error);
            return nullptr;
        }
        return terminal;
    }

    void HostWorkController::cancel()
    {
        cancel_ = true;
        process_.kill();
        if (terminal_)
        {
            terminal_->ended(std::nullopt);
        }
    }

    void HostWorkController::shutdown()
    {
        cancel();
        if (worker_.joinable())
        {
            worker_.join();
        }
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
    }

    void HostWorkController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void HostWorkController::say(const std::string& text)
    {
        context_->status(text);
        OutputController::append(text);
    }
}
