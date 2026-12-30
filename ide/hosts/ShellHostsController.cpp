#include "ShellHostsController.h"

#include "../BuildController.h"
#include "../CommandsController.h"
#include "../OutputController.h"

#include <build/diagnostics.h>

namespace codetools
{
    std::vector<scripting::CommandInfo> ShellHostsController::commands()
    {
        const CommandsController& all = *context_->commands;
        std::vector<scripting::CommandInfo> result;
        for (const std::string& id : all.ids())
        {
            result.push_back({id, all.enabled(id), all.safeForMcp(id), all.userOnly(id)});
        }
        return result;
    }

    std::optional<scripting::CommandInfo> ShellHostsController::findCommand(const std::string& id)
    {
        const CommandsController& all = *context_->commands;
        if (!all.has(id))
        {
            return std::nullopt;
        }
        return scripting::CommandInfo{id, all.enabled(id), all.safeForMcp(id), all.userOnly(id)};
    }

    void ShellHostsController::runCommand(const std::string& id)
    {
        if (!context_->commands->has(id))
        {
            throw scripting::HostError("no command " + id);
        }
        if (context_->commands->usesHost(id))
        {
            throw scripting::HostError("only the user may run " + id + ": it uses a remote host");
        }
        if (!context_->commands->run(id))
        {
            throw scripting::HostError(id + " is not enabled now");
        }
    }

    std::vector<scripting::Problem> ShellHostsController::problems(std::size_t max, bool notes)
    {
        std::vector<scripting::Problem> result;
        for (const build::Diagnostic& d : build_.problems())
        {
            if (result.size() >= max)
            {
                break;
            }
            if (d.severity == build::Severity::Note && !notes)
            {
                continue;
            }
            scripting::Problem problem{build::severityName(d.severity), d.file.u8string(), d.line, d.column, d.code, d.message, d.tool, {}};
            for (const build::FixIt& fix : d.fixes)
            {
                problem.fixes.push_back({fix.replace, fix.with, fix.line, fix.column, fix.endLine, fix.endColumn});
            }
            result.push_back(std::move(problem));
        }
        return result;
    }

    std::string ShellHostsController::output(std::size_t maxChars)
    {
        return context_->output->tail(maxChars);
    }
}
