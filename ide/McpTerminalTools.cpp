// terminal_run, terminal_output and terminal_cancel: commands in the Terminal panel's Claude tab, each allowed by the user first
// (docs/ide-mcp-security.md, "Commands").

#include "McpController.h"

#include "McpArgs.h"
#include "OutputController.h"
#include "terminal/CommandQuestion.h"

#include <newui/frame.h>
#include <newui/rootview.h>

#include <algorithm>
#include <chrono>
#include <thread>

namespace codetools
{
    using scripting::HostError;

    McpController::Verdict McpController::checkCommand(PermissionRequest& request, const json5::value& args)
    {
        request.kind = Ask::Command;
        request.plan = context_->hosts.terminal->planCommand(argString(args, "command"), argString(args, "profile"));
        request.path = shownCommand(request.plan.command);
        if (!mcp::jget(args, "timeoutSeconds").is_null())
        {
            const long long seconds = argInt(args, "timeoutSeconds", 0);
            if (seconds < 1 || seconds > kMaxCommandSeconds)
            {
                throw HostError("timeoutSeconds must be from 1 to " + std::to_string(kMaxCommandSeconds));
            }
            request.plan.timeoutSeconds = static_cast<std::size_t>(seconds);
        }
        if (commandApproved(request.plan))
        {
            request.plan.withoutShell = true;   // no shell may read it as something else than what was compared
            return Verdict::Run;
        }
        if (request.path.size() > kMaxCommandChars)
        {
            throw HostError("the command is too long to show the user whole (at most " + std::to_string(kMaxCommandChars) +
                            " characters): put it in a file they can read, and run that");
        }
        return Verdict::AskUser;
    }

    bool McpController::commandApproved(const scripting::TerminalPlan& plan) const
    {
        // No program: not a plain command, or not one that can start without a shell.
        const AllowedCommand command{plan.profile, plan.command};
        return !plan.program.empty() && std::any_of(approvedCommands_.begin(), approvedCommands_.end(),
                                                    [&command](const AllowedCommand& approved) { return sameCommand(approved, command); });
    }

    void McpController::approveCommand(const scripting::TerminalPlan& plan)
    {
        if (!plan.program.empty() && !commandApproved(plan))
        {
            approvedCommands_.push_back({plan.profile, plan.command});
            onApprovedCommandsChanged(*this);
        }
    }

    void McpController::removeApprovedCommand(const AllowedCommand& command)
    {
        approvedCommands_.erase(std::remove(approvedCommands_.begin(), approvedCommands_.end(), command), approvedCommands_.end());
        OutputController::append("mcp: no longer allowed without asking: " + shownCommand(command.command));
        onApprovedCommandsChanged(*this);
    }

    bool McpController::showCommand(const PermissionRequest& request)
    {
        std::vector<std::string> notes{"Runs in " + request.plan.profile + ", in " + shownCommand(request.plan.folder) +
                                       ". It can do anything you can."};
        if (namesNetworkPath(request.plan.command))
        {
            notes.push_back("It names a network path: opening one sends your Windows sign-in to that computer.");
        }
        if (!request.plan.program.empty())
        {
            notes.push_back("Always allow: this exact command runs in this folder without asking, from now on. For a build or a test program that "
                            "means it runs whatever the next build makes, and Claude can change the sources and CMakeLists first.");
        }
        requestCommand_->setQuestion(request.path, std::move(notes));
        const float width = context_->frame->rootView().bounds().size().width;
        if (requestCommand_->commandRows(width) > kMaxCommandRows)
        {
            return false;
        }
        requestCommand_->parent()->setVisible(true);
        fitCommand();
        return true;
    }

    void McpController::fitCommand()
    {
        newui::View* row = requestCommand_->parent();
        const float height = requestCommand_->heightFor(context_->frame->rootView().bounds().size().width);
        if (row->desiredSize().height != height)
        {
            row->setDesiredSize(newui::Size(0.0f, height));
            context_->frame->rootView().updateLayout();
        }
    }

    mcp::JsonReply McpController::startCommand(const PermissionRequest& request)
    {
        try
        {
            commandRun_ = context_->hosts.terminal->startCommand(request.plan);
            commandCaller_ = request.pid;
            showStatus("ran " + request.path);
            return mcp::ResultBuilder().num("runId", static_cast<double>(commandRun_)).finish();
        }
        catch (const std::exception& e)
        {
            return mcp::errorResult(e.what());
        }
    }

    // On the pipe thread, where waiting holds nobody up.
    mcp::JsonReply McpController::commandResult(long long waitSeconds, long long maxChars)
    {
        waitSeconds = waitSeconds < 0 ? 0 : waitSeconds > kMaxScriptWaitSeconds ? kMaxScriptWaitSeconds : waitSeconds;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(waitSeconds);
        struct Now
        {
            std::optional<scripting::TerminalRun> run;
            std::string output;
            bool cut = false;
        };
        while (true)
        {
            // Shared: a wait that is given up leaves its task behind.
            const auto now = std::make_shared<Now>();
            const bool last = std::chrono::steady_clock::now() >= deadline;
            if (!waitOnUi([this, now, last]() {
                    now->run = context_->hosts.terminal->commandRun(commandRun_);
                    if (now->run && (last || !now->run->running))
                    {
                        now->output = context_->hosts.terminal->commandOutput(commandRun_, now->cut);
                    }
                }))
            {
                return mcp::errorResult(closing_ ? "codetools is closing" : "the IDE did not answer in time (a dialog may be open)");
            }
            if (!now->run)
            {
                return mcp::errorResult("terminal_run has not run a command yet");
            }
            if (now->run->running && !last)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(kClassEditPollMs));
                continue;
            }
            const std::size_t from = tailStart(now->output, maxChars);
            mcp::ResultBuilder b;
            b.str("command", now->run->command).str("profile", now->run->profile).str("folder", now->run->folder).boolean("running", now->run->running);
            if (now->run->running)
            {
                b.str("note", "still running: terminal_output with waitSeconds waits for it, terminal_cancel stops it");
            }
            else
            {
                b.num("exitCode", now->run->exitCode);
            }
            if (!now->run->stopped.empty())
            {
                b.str("stopped", now->run->stopped);
            }
            if (now->cut || from > 0)
            {
                b.boolean("startLeftOut", true);
            }
            return b.str("output", now->output.substr(from)).finish();
        }
    }

    mcp::JsonReply McpController::cancelCommand()
    {
        const std::optional<scripting::TerminalRun> run = context_->hosts.terminal->commandRun(commandRun_);
        const bool running = run && run->running;
        if (running)
        {
            context_->hosts.terminal->cancelCommand(commandRun_);   // only what terminal_run started
        }
        return mcp::ResultBuilder().boolean("wasRunning", running).finish();
    }
}
