#include "HostWorkController.h"

#include "HostFolderController.h"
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

#include <build/bobproject.h>

#include <remote/cmakebackend.h>
#include <remote/debuggers.h>
#include <remote/elf.h>
#include <remote/shell.h>
#include <remote/work.h>

#include <newui/runloop.h>
#include <newui/textinputdialog.h>
#include <newui/utils.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace codetools
{
    namespace
    {
        constexpr const char* kOtherCore = "other";   // the item's id; a core dump's is its place in the list

        // "2026-12-31 00:12, 1.3 MB"
        std::string about(const remote::HostCore& core)
        {
            char when[32] = "";
            const std::time_t seconds = static_cast<std::time_t>(core.changed);
            std::tm local = {};
            if (::localtime_s(&local, &seconds) == 0)
            {
                std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M, ", &local);
            }
            char size[32];
            std::snprintf(size, sizeof(size), "%.1f MB", static_cast<double>(core.size) / (1024.0 * 1024.0));
            return std::string(when) + size + (core.packed ? ", compressed" : "");
        }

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
                                  TerminalController& terminals, QuickPickController& quickPick, HostFolderController& hostFolder)
    {
        hostFolder_ = &hostFolder;
        quickPick_ = &quickPick;
        context_ = &context;
        hosts_ = &hosts;
        git_ = &git;
        workspace_ = &workspace;
        terminals_ = &terminals;
        connect(terminals.onProgramEnded, [this](TerminalController&) {
            context_->commands->invalidate();
            return newui::SyncReturn::Handled;
        });
        context.commands->add(hostCommand({ "remote.push", [this]() { push(); }, [this]() { return connected() && workspace_->hasFolder() && !hostFolder_->isOpen() && !busy(); } }));
        connect(hosts.onConnectionChanged, [this, &build](HostsController&) {
            build.offerHost(connected() ? hosts_->host().name : std::string());
            context_->commands->invalidate();
            return newui::SyncReturn::Handled;
        });
        connect(build.onMakeHostBackend, [this](BuildController& sender, std::shared_ptr<build::Backend>& backend) {
            if (!connected() || !workspace_->hasFolder() || (hostFolder_->isOpen() && !hostFolder_->connected()))   // another host has nothing to do with it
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
            if (hostFolder_->isOpen())
            {
                options.inPlace = hostFolder_->hostPath();
                options.settled = [gate = hostFolder_->gate()](const std::atomic<bool>& cancel, std::string& error) { return gate->wait(cancel, error); };
            }
            options.builtinHeaders = std::filesystem::u8path(newui::Bundle::instance().executableDir()) / "clang" / "include";
            backend = std::make_shared<remote::RemoteCMakeBackend>(std::move(options));
            return newui::SyncReturn::Handled;
        });
        connect(build.onStarting, [this](BuildController& sender) {
            if (sender.onHost() && hostFolder_->isOpen())
            {
                hostFolder_->sendAll();
            }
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
        const std::string source = sourceFolder();
        const std::string there = workFolder() + "/" + area;
        const std::string name = program.there.empty() ? program.exe.filename().u8string() : program.there.substr(program.there.rfind('/') + 1);
        using Settings = CodeToolsVsix::Settings;
        const std::string wanted = wantedDebugger(host);
        program.inTerminal = Settings::instance().getBool(Settings::kRemoteInTerminal);
        if (program.inTerminal && program.debug && !remote::debugsInTerminal(hosts_->info()))
        {
            program.inTerminal = false;
            OutputController::append("run: macOS doesn't let lldb-dap debug in the Terminal panel: what " + name + " prints is in the Debug console, and it gets no input");
        }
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
            remote::DebugPlace place;
            place.cwd = hosts_->info().home;
            place.map.emplace(workspace_->folder(), source);
            start([this, agent = hosts_->agent(), info = hosts_->info(), program, host, wanted, options, place]() { return prepareDebug(agent, info, host, wanted, program, options, place, {}); });
            return true;
        }
        context_->status("Sending " + name + " to " + host + "...");
        start([this, agent = hosts_->agent(), info = hosts_->info(), folder = workspace_->folder(), program, host, area, work, workThere = workFolder(), there, name, wanted]() -> std::function<void()> {
            remote::PushResult result;
            const std::optional<remote::Program> needs = remote::readProgram(program.exe);
            result.error = needs ? remote::cannotRun(*needs, info)
                                 : "it is a program for this computer. To run a CMake project there, pick " + host + " in the Build Host toolbar, and Ctrl+F5 builds and starts it there";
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
                remote::DebugPlace place;
                place.cwd = info.home;
                place.map.emplace(folder, workThere + "/" + remote::kSourceArea);
                if (!needs->bobScript.empty())
                {
                    place.builtFrom = remote::recordedFolder(program.exe, folder);
                    place.workFolder = workThere;
                }
                debug = prepareDebug(agent, info, host, wanted, program, options, place, needs->bobScript);
            }
            const bool noSymbols = program.debug && program.bob && needs->bobScript.empty();
            return [this, agent, host, name, there, program, result, options, debug, noSymbols]() {
                report(host, there, result);
                if (noSymbols)
                {
                    say(name + " has no debug information, so no breakpoints: that takes a bobc with -g for Linux, and its libbobrt.a with bobDebug.py beside it");
                }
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

    std::string HostWorkController::buildRoot() const
    {
        return hostFolder_->connected() ? hostFolder_->hostPath() : workFolder();
    }

    std::string HostWorkController::sourceFolder() const
    {
        return hostFolder_->connected() ? hostFolder_->hostPath() : workFolder() + "/" + remote::kSourceArea;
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
                                                           const Program& program, const remote::HostProcessOptions& there, remote::DebugPlace place, const std::string& bobScript)
    {
        std::string error;
        const std::optional<remote::HostDebugger> debugger = findDebugger(agent, host, wanted, error);
        std::vector<std::string> environment;
        if (error.empty() && !there.env.empty())
        {
            environment = remote::hostEnvironment(agent, info.home, there.env, cancel_, error);
        }
        if (!error.empty())
        {
            return [this, program, error]() { notStarted(program, error); };
        }
        std::string scriptError;
        if (!bobScript.empty() && debugger->adapter == dbg::DapSession::Adapter::Lldb)   // gdb takes it from the program itself
        {
            place.bobScript = sendBobScript(*agent, host, place, bobScript, scriptError);
        }
        return [this, agent, host, program, there, place, debugger = *debugger, environment, scriptError]() mutable {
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
            if (!scriptError.empty())
            {
                say("bob's strings, arrays and objects are shown as plain memory: " + scriptError);
            }
            place.terminal = terminal;
            start.debugger = remote::debugSession(agent, debugger, place);
            say("Debugging " + name + " on " + host + " with " + debugger.program);
            onDebugReady.syncCallFirst(*this, start);
        };
    }

    std::string HostWorkController::sendBobScript(remote::Agent& agent, const std::string& host, const remote::DebugPlace& place, const std::string& script, std::string& error)
    {
        // push() sends files: ours is .codetools/remote/<host>/debug/bobDebug.py.
        const std::filesystem::path folder = remote::RemoteCMakeBackend::cacheOf(place.map->local(), host) / "debug";
        const std::filesystem::path file = folder / "bobDebug.py";
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << script;
        out.close();
        if (!out)
        {
            error = "can't write " + file.u8string();
            return {};
        }
        const remote::PushResult sent = remote::push(agent, place.workFolder.substr(place.workFolder.rfind('/') + 1), remote::kDebugArea + std::string("bob"), { { "bobDebug.py", file, false } }, sums_, cancel_, {});
        error = !sent.conflicts.empty() ? "debug/bob/bobDebug.py in the project's work folder was changed on the host; delete it there" : sent.error;
        return error.empty() ? place.workFolder + "/" + remote::kDebugArea + "bob/bobDebug.py" : std::string();
    }

    std::string HostWorkController::wantedDebugger(const std::string& host)
    {
        using Settings = CodeToolsVsix::Settings;
        return remote::debuggerSetting(newui::wideToUtf8(Settings::instance().getString(Settings::kRemoteDebuggers)), host);
    }

    std::optional<remote::HostDebugger> HostWorkController::findDebugger(const std::shared_ptr<remote::Agent>& agent, const std::string& host, const std::string& wanted, std::string& error)
    {
        std::optional<remote::HostDebugger> debugger;
        const std::vector<remote::HostTool> tools = remote::toolsOn(agent, cancel_, error);
        if (error.empty())
        {
            debugger = remote::chooseDebugger(tools, wanted, error);
            error = error.empty() ? "" : "no debugger on " + host + ": " + error;
        }
        return debugger;
    }

    void HostWorkController::pickCore()
    {
        if (busy() || !connected())
        {
            return;
        }
        const std::string host = hosts_->host().name;
        std::string windowsFolder;
        if (hosts_->host().kind == remote::Host::Kind::Wsl)
        {
            std::error_code error;
            const std::filesystem::path folder = std::filesystem::temp_directory_path(error) / "wsl-crashes";   // where WSL puts them
            windowsFolder = !error && std::filesystem::is_directory(folder, error) ? folder.u8string() : std::string();
        }
        context_->status("Looking for core dumps on " + host + "...");
        start([this, agent = hosts_->agent(), home = hosts_->info().home, host, windowsFolder, folder = workspace_->hasFolder() ? buildRoot() : std::string()]() -> std::function<void()> {
            std::string error;
            std::vector<remote::HostCore> cores = remote::coresOn(agent, home, folder, windowsFolder, cancel_, error);
            return [this, agent, host, error, cores = std::move(cores)]() mutable {
                if (cancel_ || agent != hosts_->agent())
                {
                    return;   // stopped, or another connection
                }
                context_->status(!error.empty() ? "Looking for core dumps on " + host + ": " + error : count(cores.size(), "core dump") + " on " + host);
                cores_ = std::move(cores);
                quickPick_->open(*this);
            };
        });
    }

    void HostWorkController::start(QuickPickModel& model)
    {
        std::vector<QuickPickItem> items;
        for (const remote::HostCore& core : cores_)
        {
            QuickPickItem item;
            item.text = core.name();
            item.detail = about(core);
            item.id = std::to_string(items.size());
            items.push_back(std::move(item));
        }
        QuickPickItem other;
        other.text = "Another File...";
        other.detail = "its path on the host";
        other.id = kOtherCore;
        items.push_back(std::move(other));
        model.add(std::move(items));
        if (cores_.empty())
        {
            model.setNote("None found. Options, Remote Hosts, Keep core dumps lets programs leave them.");
        }
    }

    void HostWorkController::picked(const QuickPickItem& item)
    {
        // Once the popup is gone: a dialog may follow.
        if (item.id == kOtherCore)
        {
            newui::RunLoop::current().post(this, [this]() {
                std::u16string text;
                if (newui::TextInputDialog::ask(context_->frame, "Open Core Dump on Host", "Its full path on the host:", text))
                {
                    openCore(newui::utf16ToUtf8(text));
                }
            });
            return;
        }
        for (std::size_t i = 0; i < cores_.size(); ++i)
        {
            if (item.id != std::to_string(i))
            {
                continue;
            }
            const remote::HostCore core = cores_[i];
            if (core.packed)
            {
                const std::string command = remote::unpackCommand(core);
                say(core.name() + " is compressed. Unpack it in a terminal on the host" + (command.empty() ? std::string() : ": " + command) + ", then open the new file.");
                return;
            }
            newui::RunLoop::current().post(this, [this, path = core.path]() { openCore(path); });
            return;
        }
    }

    void HostWorkController::openCore(const std::string& given)
    {
        const std::string home = hosts_->info().home;
        const std::string path = given.rfind("~/", 0) == 0 ? home + given.substr(1) : given;
        if (busy() || !connected())
        {
            say(busy() ? "Not opened: the host is still busy with the last thing; Shift+F5 stops it" : "Not opened: not connected to a host");
            return;
        }
        const std::string host = hosts_->host().name;
        const std::string name = path.substr(path.rfind('/') + 1);
        context_->status("Opening " + name + " on " + host + "...");
        start([this, agent = hosts_->agent(), home, host, wanted = wantedDebugger(host), path, name]() -> std::function<void()> {
            std::string error;
            const std::optional<remote::HostDebugger> debugger = findDebugger(agent, host, wanted, error);
            return [this, agent, home, host, path, name, debugger, error]() {
                if (!debugger || cancel_)
                {
                    say("Not opened: " + (debugger ? std::string("stopped") : error));
                    return;
                }
                DebugStart start;
                start.options.host = host;
                start.options.core = path;
                // A program built there has the host's names for the project's files; one built here has them as they are.
                remote::DebugPlace place;
                place.cwd = home;
                if (workspace_->hasFolder())
                {
                    place.map.emplace(workspace_->folder(), sourceFolder());
                    place.workFolder = workFolder();
                    std::error_code ec;
                    if (std::filesystem::exists(workspace_->folder() / build::bob::Project::kFile, ec))
                    {
                        place.builtFrom = workspace_->folder().generic_u8string();   // or a C++ program's: its names stay as they are
                    }
                }
                start.debugger = remote::debugSession(agent, *debugger, place);
                say("Opening " + name + " on " + host + " with " + debugger->program);
                onDebugReady.syncCallFirst(*this, start);
            };
        });
    }

    void HostWorkController::launch(const std::shared_ptr<remote::Agent>& agent, const std::string& host, const std::string& name, const remote::HostProcessOptions& given, bool inTerminal)
    {
        program_ = name + " on " + host;
        remote::HostProcessOptions wanted = given;
        if (CodeToolsVsix::Settings::instance().getBool(CodeToolsVsix::Settings::kRemoteCoreDumps))
        {
            wanted.args = remote::leavingCores(wanted.args);
        }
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
