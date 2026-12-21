#include "RunController.h"

#include "BuildController.h"
#include "CommandsController.h"
#include "DebuggerController.h"
#include "LaunchSettingsDialog.h"
#include "OutputController.h"
#include "WorkspaceController.h"

#include <newui/dockcontroller.h>
#include <newui/frame.h>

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
        commands.add({"debug.continue", [this]() {
            if (debugger_->active())
            {
                debugger_->resume();
                return;
            }
            begin(Mode::Debug);
        }, {}, newui::vkF5});
        commands.add({"run.start", [this]() { begin(Mode::Run); }, [this]() { return !debugger_->active(); }, newui::vkF5, newui::kmCtrl});
        commands.add(mcpSafe({"debug.stop", [this]() { stop(); }, [this]() { return busy(); }, newui::vkF5, newui::kmShift}));
        commands.add({"run.settings", [this]() { editSettings(); }});
    }

    void RunController::say(const std::string& text)
    {
        context_->status(text);
        OutputController::append("run: " + text);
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
        // With no targets known yet, the build configures first and then there are some.
        pending_ = Pending{mode, name, std::nullopt};
        if (!build_->run(build::Action::Build, name, error))
        {
            pending_.reset();
            say(error);
            return;
        }
        if (pending_)
        {
            pending_->firstLine = session.status().firstLine;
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
        if (!status.succeeded)
        {
            OutputController::append("run: not started, the build did not succeed");
            return;
        }
        std::string error;
        std::optional<LaunchPlan> plan;
        if (const std::optional<build::TargetInfo> target = pickRunTarget(build_->session().targets(), pending.target, error))
        {
            plan = makeLaunchPlan(*target, workspace_->launchSettings(target->name), build_->session().folder(), error);
        }
        if (!plan)
        {
            say(error);
            return;
        }
        launch(pending.mode, *plan);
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
            debugger_->startLaunch();
            return;
        }
        LaunchPlan plan;
        plan.exe = choice.exe;
        plan.args = choice.args;
        plan.cwd = choice.cwd.empty() ? choice.exe.parent_path() : choice.cwd;
        runProgram(plan);
    }

    void RunController::launch(Mode mode, const LaunchPlan& plan)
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
        debugger_->launch(options);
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
        const auto ended = [name = programName_, started = std::chrono::steady_clock::now()](int code) {
            char seconds[32];
            std::snprintf(seconds, sizeof(seconds), " (%.1f s)", std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
            const bool stopped = code == build::Process::kKilledExitCode;
            OutputController::appendProgram("== " + name + (stopped ? " stopped" : " exited with code " + exitText(code)) + seconds + " ==");
        };
        if (!program_.start(options, [](const std::string& line) { OutputController::appendProgram(line); }, ended, error))
        {
            say(error);
            return;
        }
        context_->status(programName_ + " started");
    }

    void RunController::stop()
    {
        if (pending_)
        {
            pending_.reset();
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
    }

    void RunController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
