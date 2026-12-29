#include "RunController.h"

#include "BuildController.h"
#include "CommandsController.h"
#include "DebuggerController.h"
#include "LaunchSettingsDialog.h"
#include "OutputController.h"
#include "WorkspaceController.h"

#include <Settings.h>

#include <build/bobbackend.h>

#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/runloop.h>

#include <chrono>
#include <cstdio>

namespace codetools
{
    namespace
    {
        std::string exitText(int code)
        {
            char text[32];
            std::snprintf(text, sizeof(text), code < 0 ? "0x%08X" : "%d", static_cast<unsigned>(code));   // a crash's code is an NTSTATUS
            return text;
        }
    }

    RunController::~RunController() = default;

    void RunController::bind(IdeContext& context, BuildController& build, DebuggerController& debugger, WorkspaceController& workspace)
    {
        context_ = &context;
        build_ = &build;
        debugger_ = &debugger;
        workspace_ = &workspace;
        connect(build.onRunFinished, [this](BuildController&, const build::Status& status) {
            buildFinished(status);
            return newui::SyncReturn::Handled;
        });
        CommandsController& commands = *context.commands;
        commands.add(withIcon("Images/icons/toolbar/debug-start.svg", withTooltip([this]() {
            return std::string(debugger_->active() ? "Continue" : "Start Debugging");
        }, {"debug.continue", [this]() {
            if (debugger_->active())
            {
                debugger_->resume();
                return;
            }
            begin(Mode::Debug);
        }, [this]() { return !debugger_->active() || debugger_->paused(); }, newui::vkF5})));
        commands.add(withIcon("Images/icons/toolbar/run-start.svg", {"run.start", [this]() { begin(Mode::Run); }, [this]() { return !debugger_->active(); }, newui::vkF5, newui::kmCtrl}));
        commands.add(withIcon("Images/icons/toolbar/debug-stop.svg", mcpSafe({"debug.stop", [this]() { stop(); }, [this]() { return busy(); }, newui::vkF5, newui::kmShift})));
        commands.add(withIcon("Images/icons/toolbar/debug-restart.svg", {"debug.restart", [this]() { restart(); },
                              [this]() { return debugger_->active() && debugger_->launched().has_value(); }, newui::vkF5, newui::kmCtrl | newui::kmShift}));
        commands.add({"run.settings", [this]() { editSettings(); }});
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
        if ((alwaysLaunchChoice_ || build_->session().choices().empty()) && debugger_->launchChoice().exe.empty())
        {
            error = "there is nothing to build here: say which program to debug";
            return false;
        }
        begin(Mode::Debug);
        error = pending_ ? std::string() : notStarted_;
        return error.empty();
    }

    bool RunController::busy() const
    {
        return debugger_->active() || program_.running() || pending_.has_value();
    }

    void RunController::begin(Mode mode)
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
        notStarted_.clear();
        const build::BuildSession& session = build_->session();
        if (alwaysLaunchChoice_ || session.choices().empty())
        {
            beginLaunchChoice(mode);
            return;
        }
        const std::vector<build::TargetInfo> targets = session.targets();
        std::string name = session.selectedTarget().empty() ? "all" : session.selectedTarget();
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
        }
        beginTarget(mode, name);
    }

    void RunController::beginTarget(Mode mode, const std::string& target)
    {
        // With no targets known yet, the build configures first and then there are some.
        pending_ = Pending{mode, target, std::nullopt};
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
        std::string error;
        std::optional<LaunchPlan> plan;
        if (const std::optional<build::TargetInfo> target = pickRunTarget(build_->session().targets(), pending.target, error))
        {
            if (target->type == "EFI application")
            {
                runUefi(pending.mode, target->name);
                return;
            }
            plan = makeLaunchPlan(*target, workspace_->launchSettings(target->name), build_->session().folder(), error);
        }
        if (!plan)
        {
            say(error);
            return;
        }
        launch(pending.mode, *plan, pending.target);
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
        runProgram(plan);
    }

    void RunController::launch(Mode mode, const LaunchPlan& plan, const std::string& target)
    {
        if (debugger_->active())
        {
            say("not started: something is being debugged already");   // started over MCP while the build ran
            return;
        }
        if (mode == Mode::Run)
        {
            runProgram(plan);
            return;
        }
        if (bobFolder())
        {
            std::filesystem::path pdb = plan.exe;
            std::error_code ec;
            if (!std::filesystem::exists(pdb.replace_extension(".pdb"), ec))
            {
                say("debugging " + plan.exe.filename().u8string() + " without symbols: there is no " + pdb.filename().u8string() +
                    " beside it (bobc writes one with -g)");
            }
        }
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

    void RunController::runProgram(const LaunchPlan& plan)
    {
        build::ProcessOptions options;
        options.rawCommandLine = build::quoteArgument(plan.exe.u8string()) + (plan.args.empty() ? "" : " " + plan.args);
        options.cwd = plan.cwd;
        options.env = plan.env;
        options.lowPriority = false;
        options.maxLineBytes = kMaxLineBytes;
        options.oversizeLine = [](std::size_t bytes) {
            OutputController::appendProgram("(a line of " + std::to_string(bytes) + " bytes was left out)");
        };
        programName_ = plan.exe.filename().u8string();
        context_->output->clearProgram();
        OutputController::appendProgram("> " + options.rawCommandLine);
        context_->output->showProgram();
        std::string error;
        // The end is said on the process's thread, after its last line.
        const auto ended = [this, loop = &newui::RunLoop::current(), name = programName_, started = std::chrono::steady_clock::now()](int code) {
            char seconds[32];
            std::snprintf(seconds, sizeof(seconds), " (%.1f s)", std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
            const bool stopped = code == build::Process::kKilledExitCode;
            OutputController::appendProgram("== " + name + (stopped ? " stopped" : " exited with code " + exitText(code)) + seconds + " ==");
            loop->post(this, [this]() { context_->commands->invalidate(); });   // withdrawn by shutdown()
        };
        if (!program_.start(options, [](const std::string& line) { OutputController::appendProgram(line); }, ended, error))
        {
            say(error);
            return;
        }
        context_->status(programName_ + " started");
        context_->commands->invalidate();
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

    void RunController::stop()
    {
        if (pending_)
        {
            dropStart("it was stopped");
            build_->session().cancel();
        }
        program_.kill();
        if (debugger_->active())
        {
            debugger_->stop();
        }
    }

    void RunController::editSettings()
    {
        const build::BuildSession& session = build_->session();
        const std::vector<build::TargetInfo> targets = session.targets();
        std::string error;
        const std::optional<build::TargetInfo> target = pickRunTarget(targets, session.selectedTarget(), error);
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
