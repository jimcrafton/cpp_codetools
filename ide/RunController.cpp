#include "RunController.h"

#include "BuildController.h"
#include "CommandsController.h"
#include "DebuggerController.h"
#include "ExplorerController.h"
#include "LaunchSettingsDialog.h"
#include "OutputController.h"
#include "WorkspaceController.h"
#include "remote/HostWorkController.h"

#include <Settings.h>

#include <build/bobbackend.h>
#include <build/cmakebackend.h>
#include <remote/elf.h>

#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/runloop.h>

#include <chrono>
#include <cstdio>

namespace codetools
{
    namespace
    {
        constexpr const char* kUsagePanel = "performance";   // ProgramUsageController's

        std::string exitText(int code)
        {
            char text[32];
            std::snprintf(text, sizeof(text), code < 0 ? "0x%08X" : "%d", static_cast<unsigned>(code));   // a crash's code is an NTSTATUS
            return text;
        }
    }

    RunController::~RunController() = default;

    void RunController::bind(IdeContext& context, BuildController& build, DebuggerController& debugger, WorkspaceController& workspace,
                             ExplorerController& explorer, HostWorkController& hostWork)
    {
        context_ = &context;
        build_ = &build;
        debugger_ = &debugger;
        workspace_ = &workspace;
        explorer_ = &explorer;
        hostWork_ = &hostWork;
        connect(explorer.explorer()->onRunProduct, [this](CodeToolsVsix::ProjectExplorer&, const std::string& target, CodeToolsVsix::ProductAction action) {
            runProduct(target, action);
            return newui::SyncReturn::Handled;
        });
        connect(debugger.onLaunchWanted, [this](DebuggerController&, DebuggerController::LaunchRequest& request) {
            return fillLaunch(request) ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
        });
        connect(debugger.onLaunchChosen, [this](DebuggerController&, const DebuggerController::LaunchRequest& request) {
            launchOnce(request);
            return newui::SyncReturn::Handled;
        });
        connect(build.onRunFinished, [this](BuildController&, const build::Status& status) {
            buildFinished(status);
            return newui::SyncReturn::Handled;
        });
        connect(hostWork.onDebugReady, [this](HostWorkController&, HostWorkController::DebugStart& start) {
            notStarted_ = debugger_->launchOn(std::move(start.debugger), start.options, start.target).error;
            if (!notStarted_.empty())
            {
                context_->status("Not started: " + notStarted_);
            }
            return newui::SyncReturn::Handled;
        });
        // Connected, what they start may be a program on the host: not for MCP or a script. Known only once it is built.
        const auto maybeOnHost = [this](Command command, bool whileDebugging) {
            command.usesHost = [this, whileDebugging]() { return hostWork_->connected() && (whileDebugging || !debugger_->active()); };
            return command;
        };
        CommandsController& commands = *context.commands;
        commands.add(maybeOnHost(withIcon("Images/icons/toolbar/debug-start.svg", withTooltip([this]() {
            return std::string(debugger_->active() ? "Continue" : "Start Debugging");
        }, {"debug.continue", [this]() {
            if (debugger_->active())
            {
                debugger_->resume();
                return;
            }
            begin(Mode::Debug);
        }, [this]() { return !debugger_->active() || debugger_->paused(); }, newui::vkF5})), false));
        commands.add(maybeOnHost(withIcon("Images/icons/toolbar/run-start.svg", {"run.start", [this]() { begin(Mode::Run); }, [this]() { return !debugger_->active(); }, newui::vkF5, newui::kmCtrl}), true));
        commands.add(withIcon("Images/icons/toolbar/debug-stop.svg", mcpSafe({"debug.stop", [this]() { stop(); }, [this]() { return busy(); }, newui::vkF5, newui::kmShift})));
        commands.add(maybeOnHost(withIcon("Images/icons/toolbar/debug-restart.svg", {"debug.restart", [this]() { restart(); },
                              [this]() { return debugger_->active() && debugger_->launched().has_value(); }, newui::vkF5, newui::kmCtrl | newui::kmShift}), true));
        commands.add(hostCommand({"debug.openHostCore", [this]() { hostWork_->pickCore(); },
                                  [this]() { return hostWork_->connected() && !debugger_->active() && !hostWork_->busy(); }}));
        commands.add(hostCommand({"run.host", [this]() { begin(Mode::Host); }, [this]() { return hostWork_->connected(); }}));
        commands.add({"run.settings", [this]() { editSettings({}); }});
    }

    void RunController::say(const std::string& text)
    {
        context_->status(text);
        OutputController::append("run: " + text);
        notStarted_ = text;   // until something does start
    }

    void RunController::dropStart(const char* why)
    {
        if (pending_)
        {
            pending_.reset();
            notStarted_ = why;
            context_->commands->invalidate();
        }
    }

    bool RunController::startDebugging(std::string& error)
    {
        if (pending_ || debugger_->active())
        {
            error = pending_ ? "a program is being built to start already" : "a program is being debugged already";
            return false;
        }
        if (build_->onHost())
        {
            error = "the user builds on the host " + build_->session().backend()->host() + " now, and only they may start a program there";
            return false;
        }
        if ((alwaysLaunchChoice_ || build_->session().choices().empty()) && debugger_->launchChoice().exe.empty())
        {
            error = "there is nothing to build here: say which program to debug";
            return false;
        }
        begin(Mode::Debug, {}, false);
        error = pending_ ? std::string() : notStarted_;
        return error.empty();
    }

    bool RunController::busy() const
    {
        return debugger_->active() || program_.running() || pending_.has_value() || hostWork_->busy();
    }

    bool RunController::startsLaunchChoice() const
    {
        return alwaysLaunchChoice_ || build_->session().choices().empty();
    }

    bool RunController::buildThere(const std::filesystem::path& built)
    {
        const std::shared_ptr<build::Backend> backend = build_->session().backend();
        if (build_->onHost() || backend == nullptr || backend->kind() != build::CMakeBackend::kKind || (!built.empty() && remote::readProgram(built)))
        {
            return true;   // there already, or what is built here is sent
        }
        if (!build_->buildOnHost(true))
        {
            say(build_->session().status().running ? "a build is running: wait for it, or cancel it" : "this folder can't be built on the host");
            return false;
        }
        OutputController::append("run: a program built here doesn't run on " + build_->hostName() + ", so it is built there; the Build Host toolbar goes back to this computer");
        return true;
    }

    bool RunController::hostReady()
    {
        if (hostWork_->connected() && !hostWork_->busy())
        {
            return true;
        }
        say(hostWork_->busy() ? "the host is still busy with the last thing; Shift+F5 stops it" : "connect to a host first: Tools > Connect to Host...");
        return false;
    }

    void RunController::begin(Mode mode, const std::string& product, bool byUser)
    {
        if (program_.running())
        {
            say(programName_ + " is still running; Shift+F5 stops it");
            return;
        }
        if (pending_)
        {
            return;   // already building for a start
        }
        backToUsage_ = watchingUsage();   // before the build shows its panel
        if (const std::string why = build_->waitsForHost(); !why.empty())
        {
            say(why);
            return;
        }
        if ((mode == Mode::Host || build_->onHost()) && !hostReady())
        {
            return;
        }
        notStarted_.clear();
        const build::BuildSession& session = build_->session();
        if ((!product.empty() || mode == Mode::Profile) && debugger_->active())
        {
            say((product.empty() ? std::string("the program") : product) + " was not started: something is being debugged already (Shift+F5 stops it)");
            return;
        }
        if (product.empty() && startsLaunchChoice())
        {
            beginLaunchChoice(mode);
            return;
        }
        const std::vector<build::TargetInfo> targets = session.targets();
        std::string name = !product.empty() ? product : session.selectedTarget().empty() ? "all" : session.selectedTarget();
        std::filesystem::path built;
        std::string error;
        if (!targets.empty())
        {
            const std::optional<build::TargetInfo> target = pickRunTarget(targets, name, error);
            if (!target)
            {
                say(error);
                context_->docks->showPanel("build");
                return;
            }
            name = target->name;
            built = std::filesystem::u8path(target->artifact);
        }
        if (mode == Mode::Host && !buildThere(built))
        {
            return;
        }
        beginTarget(mode, name, std::nullopt, byUser);
    }

    void RunController::runProduct(const std::string& target, CodeToolsVsix::ProductAction action)
    {
        using CodeToolsVsix::ProductAction;
        std::string error;
        switch (action)
        {
        case ProductAction::Debug:
            begin(Mode::Debug, target);
            break;
        case ProductAction::Run:
            begin(Mode::Run, target);
            break;
        case ProductAction::Profile:
            break;   // ProfileController's: it calls profile()
        case ProductAction::Build:
            if (!build_->run(build::Action::Build, target, error))
            {
                say(error);
            }
            break;
        case ProductAction::LaunchSettings:
            editSettings(target);
            break;
        case ProductAction::MakeStartup:
            if (build_->selectTarget(target))
            {
                context_->status(target + " is what F5 and Ctrl+F5 start now");
            }
            else
            {
                say("the target " + target + " is not in this preset");
            }
            break;
        }
    }

    bool RunController::fillLaunch(DebuggerController::LaunchRequest& request) const
    {
        const CodeToolsVsix::ProjectExplorer* explorer = explorer_->explorer();
        const std::string product = explorer != nullptr && explorer->hasFocus() ? explorer->selectedProduct() : std::string();
        const build::BuildSession& session = build_->session();
        if (build_->onHost())
        {
            return false;   // its programs are not on this computer
        }
        const std::optional<LaunchPrefill> found = prefillLaunch(session.targets(), product, session.selectedTarget(),
            [this](const std::string& target) { return workspace_->launchSettings(target); }, session.folder());
        if (!found)
        {
            return false;
        }
        request.choice.exe = found->exe;
        request.choice.args = found->args;
        request.choice.cwd = found->cwd;
        request.target = found->target;
        request.env = found->env;
        request.source.text = found->source;
        request.source.target = true;
        request.source.built = found->built;
        return true;
    }

    void RunController::launchOnce(const DebuggerController::LaunchRequest& request)
    {
        if (pending_ || program_.running())
        {
            say(pending_ ? "a program is being built to start already" : programName_ + " is still running; Shift+F5 stops it");
            return;
        }
        notStarted_.clear();
        const std::filesystem::path folder = build_->session().folder();
        if (request.saveSettings)
        {
            LaunchSettings settings = workspace_->launchSettings(request.target);
            settings.args = request.choice.args;
            settings.cwd = settingsFolder(request.choice.cwd, settings.cwd, folder);
            const std::string problem = checkLaunchSettings(settings, folder);
            if (!problem.empty())
            {
                say("not started, and the launch settings were not saved: " + problem);
                return;
            }
            workspace_->setLaunchSettings(settings);
        }
        dbg::LaunchOptions options;
        options.exe = request.choice.exe;
        options.args = request.choice.args;
        options.cwd = request.choice.cwd.empty() ? request.choice.exe.parent_path() : request.choice.cwd;
        options.symbolPath = paths::SymbolPath::parse(request.choice.symbolPath);
        if (!request.env.empty())
        {
            for (const auto& [name, value] : withOverrides(build::currentEnvironment(), request.env))
            {
                options.environment.push_back(name + "=" + value);
            }
        }
        if (request.buildFirst)
        {
            beginTarget(Mode::Debug, request.target, options);
            return;
        }
        warnWithoutSymbols(options.exe);
        notStarted_ = debugger_->launch(options).error;
    }

    void RunController::beginTarget(Mode mode, const std::string& target, std::optional<dbg::LaunchOptions> once, bool byUser)
    {
        if (build_->onHost() && !hostReady())
        {
            return;
        }
        // With no targets known yet, the build configures first and then there are some.
        pending_ = Pending{mode, byUser, target, std::nullopt, std::move(once)};
        std::string error;
        const auto bob = std::dynamic_pointer_cast<build::BobBackend>(build_->session().backend());
        if (bob)
        {
            bob->debugNextBuild(mode == Mode::Debug);
        }
        if (!build_->run(build::Action::Build, target, error))
        {
            pending_.reset();
            say(error);
            return;
        }
        if (pending_)
        {
            pending_->firstLine = build_->session().status().firstLine;
        }
        context_->commands->invalidate();
    }

    void RunController::restart()
    {
        if (!debugger_->launched())
        {
            return;
        }
        const DebuggerController::Launch again = *debugger_->launched();
        debugger_->stop();
        notStarted_.clear();
        if (again.target.empty())
        {
            notStarted_ = debugger_->launch(again.options).error;
        }
        else
        {
            beginTarget(Mode::Debug, again.target);
        }
    }

    void RunController::buildFinished(const build::Status& status)
    {
        if (!pending_ || (pending_->firstLine && *pending_->firstLine != status.firstLine))
        {
            return;
        }
        const Pending pending = *pending_;
        pending_.reset();
        context_->commands->invalidate();
        if (!status.succeeded)
        {
            notStarted_ = "not started, the build did not succeed";
            OutputController::append("run: " + notStarted_);
            return;
        }
        if (pending.once)
        {
            if (debugger_->active())
            {
                say("not started: something is being debugged already");
                return;
            }
            warnWithoutSymbols(pending.once->exe);
            notStarted_ = debugger_->launch(*pending.once).error;   // no target: Restart starts it as it was, not with the settings
            return;
        }
        std::string error;
        std::optional<LaunchPlan> plan;
        if (const std::optional<build::TargetInfo> target = pickRunTarget(build_->session().targets(), pending.target, error))
        {
            if (target->type == "EFI application")
            {
                if (pending.mode == Mode::Profile)
                {
                    say(target->name + " runs under QEMU, so it can't be profiled");
                    return;
                }
                runUefi(pending.mode, target->name);
                return;
            }
            if (build_->onHost())
            {
                if (pending.mode == Mode::Profile)
                {
                    say(target->name + " is built on a host now, so it can't be profiled");   // chosen while this was built
                    return;
                }
                if (!pending.byUser)
                {
                    say("not started: only the user may start a program on a host");
                    return;
                }
                runBuiltThere(pending.mode, *target);
                return;
            }
            plan = makeLaunchPlan(*target, workspace_->launchSettings(target->name), build_->session().folder(), error);
        }
        if (!plan)
        {
            say(error);
            return;
        }
        launch(pending.mode, *plan, pending.target, pending.byUser);
    }

    void RunController::beginLaunchChoice(Mode mode)
    {
        const CodeToolsVsix::DebugLaunchChoice& choice = debugger_->launchChoice();
        if (choice.exe.empty())
        {
            if (mode == Mode::Debug)
            {
                context_->commands->run("debug.start");
            }
            else
            {
                say("nothing to run: the folder has nothing to build, and no program was picked with Start Debugging... yet");
            }
            return;
        }
        if (mode == Mode::Debug)
        {
            notStarted_ = debugger_->startLaunch().error;
            return;
        }
        LaunchPlan plan;
        plan.exe = choice.exe;
        plan.args = choice.args;
        plan.cwd = choice.cwd.empty() ? choice.exe.parent_path() : choice.cwd;
        launch(mode, plan, {});
    }

    void RunController::launch(Mode mode, const LaunchPlan& plan, const std::string& target, bool byUser)
    {
        const bool forLinux = remote::readProgram(plan.exe).has_value();
        if (forLinux && mode == Mode::Profile)
        {
            say(plan.exe.filename().u8string() + " is a program for Linux, so it can't be profiled: only programs that run on this computer can");
            return;
        }
        if (forLinux && (!byUser || !hostWork_->connected()))
        {
            say(plan.exe.filename().u8string() + " is a program for Linux: " +
                (byUser ? "connect to a host to start it there (Tools > Connect to Host...)" : "only the user may start it on a host"));
            return;
        }
        if (mode == Mode::Host || forLinux)
        {
            runOnHost(mode, plan, target);
            return;
        }
        if (debugger_->active())
        {
            say("not started: something is being debugged already");   // started over MCP while the build ran
            return;
        }
        if (mode == Mode::Run || mode == Mode::Profile)
        {
            runProgram(plan, mode == Mode::Profile);
            return;
        }
        warnWithoutSymbols(plan.exe);
        dbg::LaunchOptions options;
        options.exe = plan.exe;
        options.args = plan.args;
        options.cwd = plan.cwd;
        if (plan.env)
        {
            for (const auto& [name, value] : *plan.env)
            {
                options.environment.push_back(name + "=" + value);
            }
        }
        notStarted_ = debugger_->launch(options, target).error;
    }

    void RunController::warnWithoutSymbols(const std::filesystem::path& exe)
    {
        std::filesystem::path pdb = exe;
        std::error_code ec;
        if (bobFolder() && !std::filesystem::exists(pdb.replace_extension(".pdb"), ec))
        {
            say("debugging " + exe.filename().u8string() + " without symbols: there is no " + pdb.filename().u8string() +
                " beside it (bobc writes one with -g)");
        }
    }

    bool RunController::watchingUsage() const
    {
        const newui::DockLayout& layout = context_->docks->layout();
        const newui::PanelInfo* usage = layout.find(kUsagePanel);
        const newui::PanelInfo* output = layout.find("output");
        return usage != nullptr && output != nullptr && !usage->floating && !output->floating && usage->side == output->side &&
               !context_->docks->dockCollapsed(usage->side) && layout.selected(usage->side) == kUsagePanel;
    }

    void RunController::programEnded()
    {
        if (programOpen_)
        {
            programOpen_ = false;
            programWaits_ = false;
            onProgramEnded(*this);
        }
    }

    void RunController::runProgram(const LaunchPlan& plan, bool suspended)
    {
        programEnded();   // the last one's end may still be on its way
        const std::uint64_t run = ++programRun_;
        build::ProcessOptions options;
        options.rawCommandLine = build::quoteArgument(plan.exe.u8string()) + (plan.args.empty() ? "" : " " + plan.args);
        options.cwd = plan.cwd;
        options.env = plan.env;
        options.lowPriority = false;
        options.suspended = suspended;
        options.fullSpeed = suspended;   // recorded: Windows' power saving would make the times differ from one recording to the next
        options.maxLineBytes = kMaxLineBytes;
        options.oversizeLine = [](std::size_t bytes) {
            OutputController::appendProgram("(a line of " + std::to_string(bytes) + " bytes was left out)");
        };
        programName_ = plan.exe.filename().u8string();
        context_->output->clearProgram();
        OutputController::appendProgram("> " + options.rawCommandLine);
        if (backToUsage_)
        {
            context_->output->selectProgram();
            context_->docks->showPanel(kUsagePanel);
        }
        else
        {
            context_->output->showProgram();
        }
        std::string error;
        // The end is said on the process's thread, after its last line.
        const auto ended = [this, run, loop = &newui::RunLoop::current(), name = programName_](int code) {
            char seconds[32];
            std::snprintf(seconds, sizeof(seconds), " (%.1f s)", std::chrono::duration<double>(std::chrono::steady_clock::now() - programSince_.load()).count());
            const bool stopped = code == build::Process::kKilledExitCode;
            const std::string how = name + (stopped ? " stopped" : " exited with code " + exitText(code)) + seconds;
            OutputController::appendProgram("== " + how + " ==");
            loop->post(this, [this, run, how]() {   // withdrawn by shutdown()
                if (run == programRun_)
                {
                    context_->status(how);
                    programEnded();
                }
                context_->commands->invalidate();
            });
        };
        programSince_ = std::chrono::steady_clock::now();
        if (!program_.start(options, [](const std::string& line) { OutputController::appendProgram(line); }, ended, error))
        {
            say(error);
            return;
        }
        programOpen_ = true;
        if (suspended)
        {
            programWaits_ = true;
            context_->status("getting ready to record " + programName_ + "...");
            context_->commands->invalidate();
            onProgramSuspended(*this, plan.exe, program_.pid());
            return;
        }
        programStarted();
    }

    std::string RunController::activity() const
    {
        if (debugger_->active())
        {
            const std::optional<DebuggerController::Launch>& launched = debugger_->launched();   // none for a program attached to, or a core dump
            const std::string name = launched ? launched->options.exe.filename().u8string() : std::string();
            const std::string state = debugger_->stateText();
            return name.empty() ? state : state + (state == "Paused" ? ": " : " ") + name;
        }
        if (program_.running() && !programWaits_)
        {
            return "Running " + programName_;
        }
        const std::string there = hostWork_->program();
        return there.empty() ? there : "Running " + there;
    }

    void RunController::programStarted()
    {
        onProgramStarted(*this, programName_, program_.pid());
        context_->status(programName_ + " started");
        context_->commands->invalidate();
    }

    bool RunController::resumeProgram()
    {
        if (!programWaits_)
        {
            return false;
        }
        programWaits_ = false;
        programSince_ = std::chrono::steady_clock::now();
        if (!program_.resume())
        {
            return false;   // killed: its end is on its way
        }
        programStarted();
        return true;
    }

    void RunController::endSuspended()
    {
        if (programWaits_)
        {
            program_.kill();
        }
    }

    void RunController::runBuiltThere(Mode mode, const build::TargetInfo& target)
    {
        std::string error;
        const std::optional<HostPlan> plan = hostReady() ? makeHostPlan(target, workspace_->launchSettings(target.name), build_->session().folder(), hostWork_->buildRoot(), hostWork_->sourceFolder(), error) : std::nullopt;
        if (!plan)
        {
            if (!error.empty())
            {
                say(error);
            }
            return;
        }
        HostWorkController::Program program;
        program.target = target.name;
        program.debug = mode == Mode::Debug;
        program.there = plan->exe;
        program.args = plan->args;
        program.cwdThere = plan->cwd;
        program.env = plan->env;
        if (!hostWork_->run(program, error))
        {
            say(error);
        }
    }

    void RunController::runOnHost(Mode mode, const LaunchPlan& plan, const std::string& target)
    {
        const LaunchSettings settings = target.empty() ? LaunchSettings() : workspace_->launchSettings(target);
        HostWorkController::Program program;
        program.target = target;
        program.debug = mode == Mode::Debug;
        program.bob = bobFolder();
        program.exe = plan.exe;
        program.args = splitArguments(plan.args);
        program.env = withOverrides({}, settings.env);   // on top of the host's own, so %NAME% stays as it is
        program.files = settings.hostFiles;
        program.cwd = settings.cwd.empty() ? std::filesystem::path() : plan.cwd;
        std::string error;
        if (!hostWork_->run(program, error))
        {
            say(error);
        }
    }

    bool RunController::bobFolder() const
    {
        const std::shared_ptr<build::Backend> backend = build_->session().backend();
        return backend && backend->kind() == build::BobBackend::kKind;
    }

    void RunController::runUefi(Mode mode, const std::string& target)
    {
        const auto backend = std::dynamic_pointer_cast<build::BobBackend>(build_->session().backend());
        const build::bob::Project project = backend ? backend->project() : build::bob::Project{};
        const build::bob::Target* found = project.target(target);
        if (found == nullptr)
        {
            say(target + " is not a target in bob.json5");
            return;
        }
        using Settings = CodeToolsVsix::Settings;
        build::bob::UefiRun run;
        std::string error;
        if (!build::bob::planUefiRun(project, build_->session().selected(), *found, std::filesystem::path(Settings::instance().getString(Settings::kBobQemu)),
                                     std::filesystem::path(Settings::instance().getString(Settings::kBobOvmf)), run, error))
        {
            say(error);
            return;
        }
        std::error_code ec;
        std::filesystem::create_directories(run.bootFile.parent_path(), ec);
        if (!ec)
        {
            std::filesystem::copy_file(run.efi, run.bootFile, std::filesystem::copy_options::overwrite_existing, ec);
        }
        if (ec)
        {
            say("can't put " + run.efi.filename().u8string() + " in " + run.esp.u8string() + ": " + ec.message());
            return;
        }
        if (mode == Mode::Debug)
        {
            say("uefi targets can't be debugged yet (B-6): running " + target + " under QEMU");
        }
        LaunchPlan plan;
        plan.exe = run.qemu;
        plan.args = build::commandLine(run.args);
        plan.cwd = run.esp.parent_path();
        runProgram(plan);
    }

    void RunController::cancelStart()
    {
        if (pending_)
        {
            dropStart("it was stopped");
            build_->session().cancel();
        }
    }

    void RunController::stop()
    {
        cancelStart();
        program_.kill();
        hostWork_->cancel();
        if (debugger_->active())
        {
            debugger_->stop();
        }
    }

    void RunController::editSettings(const std::string& product)
    {
        const build::BuildSession& session = build_->session();
        const std::vector<build::TargetInfo> targets = session.targets();
        std::string error;
        const std::optional<build::TargetInfo> target = pickRunTarget(targets, product.empty() ? session.selectedTarget() : product, error);
        if (!target)
        {
            say(targets.empty() ? "configure the project first: its programs are not known yet" : error);
            return;
        }
        LaunchSettingsDialog dialog;
        dialog.setContext(workspace_->launchSettings(target->name), session.folder());
        if (dialog.showModal(context_->frame) == newui::DialogResult::Ok && dialog.result())
        {
            workspace_->setLaunchSettings(*dialog.result());
        }
    }

    void RunController::shutdown()
    {
        pending_.reset();
        programEnded();   // whoever reads it stops first
        program_.kill();
        program_.wait();
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);   // the program's end
        }
    }

    void RunController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
