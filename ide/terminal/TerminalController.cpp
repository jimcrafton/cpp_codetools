#include "TerminalController.h"

#include "../CommandsController.h"
#include "../ExplorerController.h"
#include "../OutputController.h"
#include "Shell.h"

#include <memory>

namespace codetools
{
    void TerminalController::bind(IdeContext& context, ExplorerController& explorer)
    {
        context_ = &context;
        explorer_ = &explorer;
        context.commands->add({"terminal.toggle", [this]() { toggle(); }});   // not mcpSafe: it starts a shell
    }

    void TerminalController::toggle()
    {
        if (session_.running())
        {
            session_.close();
            context_->status("terminal closed");
            return;
        }
        PtyOptions options;
        options.env = shellEnvironment(build::currentEnvironment());
        options.args = shellCommand(*options.env);
        options.cwd = std::filesystem::u8path(explorer_->folder());
        if (options.args.empty())
        {
            context_->status("terminal: no PowerShell found on PATH");
            return;
        }
        const auto lines = std::make_shared<RawLines>();   // only the reader thread uses it
        const auto onBytes = [lines](std::string_view bytes, bool drained) {
            for (const std::string& line : lines->take(bytes, drained))
            {
                OutputController::appendProgram(line);
            }
        };
        const auto onExit = [](int code) {
            const bool closed = code == build::Process::kKilledExitCode;
            OutputController::appendProgram(closed ? std::string("== terminal closed ==") : "== terminal exited with code " + std::to_string(code) + " ==");
        };
        OutputController::appendProgram("> " + build::commandLine(options.args));
        context_->output->showProgram();
        std::string error;
        if (!session_.start(options, onBytes, onExit, error))
        {
            OutputController::appendProgram("terminal: " + error);
            context_->status("terminal: " + error);
            return;
        }
        context_->status("terminal started");
    }

    void TerminalController::shutdown()
    {
        session_.close();
    }

    void TerminalController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
