#include "TerminalHostController.h"

#include "../BuildController.h"
#include "../ExplorerController.h"
#include "../terminal/CommandMatch.h"
#include "../terminal/Shell.h"
#include "../terminal/TerminalController.h"

#include <paths/paths.h>

#include <newui/utils.h>

#include <filesystem>

namespace codetools
{
    using scripting::HostError;

    namespace
    {
        using Kind = TerminalProfile::Kind;

        // Ours only: how a profile of the user's takes a command is not known.
        TerminalProfile profileNamed(const std::string& name)
        {
            for (const TerminalProfile& profile : terminalProfiles(""))
            {
                if (name.empty() || newui::toLowerCase(name) == newui::toLowerCase(profile.name))
                {
                    return profile;   // PowerShell is the first
                }
            }
            throw HostError("a command runs in PowerShell, Command Prompt or Developer PowerShell, not in \"" + name +
                            "\" (the IDE can't know how another profile takes a command)");
        }

        build::Environment environmentOf(const TerminalProfile& profile, build::DevEnvironmentSource& source)
        {
            build::Environment env = build::currentEnvironment();
            if (profile.wantsDevEnvironment())
            {
                std::string error;
                const std::optional<build::DevEnvironment> found = source.get(error);   // kept since prepareProfile()
                if (!found)
                {
                    throw HostError(error);
                }
                env = found->apply(env);
            }
            return shellEnvironment(std::move(env));
        }
    }

    TerminalHostController::TerminalHostController(TerminalController& terminal, ExplorerController& explorer, BuildController& build)
        : terminal_(terminal), explorer_(explorer), build_(build), devEnvironment_(build.session().devEnvironment())
    {
    }

    void TerminalHostController::prepareProfile(const std::string& profile)
    {
        environmentOf(profileNamed(profile), *devEnvironment_);
    }

    std::string TerminalHostController::localFolder() const
    {
        const std::string folder = explorer_.folder();
        if (folder.empty())
        {
            throw HostError("no folder is open to run a command in");
        }
        if (!paths::CheckedPath::check(newui::utf8ToWide(folder)).isLocal())
        {
            throw HostError(folder + " is not on this computer: commands run in a local folder only");
        }
        return folder;
    }

    scripting::TerminalPlan TerminalHostController::planCommand(const std::string& command, const std::string& profile)
    {
        const TerminalProfile chosen = profileNamed(profile);
        if (command.find_first_not_of(" \t\r\n") == std::string::npos)
        {
            throw HostError("no command to run");
        }
        if (command.find('\0') != std::string::npos)
        {
            throw HostError("a command can't hold a zero character");
        }
        if (chosen.kind == Kind::CommandPrompt && command.find_first_of("\r\n") != std::string::npos)
        {
            throw HostError("Command Prompt runs one line, and would leave out the rest without a word");
        }
        if (terminal_.commandRun().run().running)
        {
            throw HostError("a command is already running: terminal_output waits for it, terminal_cancel stops it");
        }
        scripting::TerminalPlan plan;
        plan.command = command;
        plan.profile = chosen.name;
        plan.folder = localFolder();
        if (const std::optional<std::vector<std::string>> words = plainCommand(command))
        {
            plan.program = programOf(words->front(), std::filesystem::u8path(plan.folder), environmentOf(chosen, *devEnvironment_)).u8string();
        }
        return plan;
    }

    unsigned long long TerminalHostController::startCommand(const scripting::TerminalPlan& plan)
    {
        if (localFolder() != plan.folder)
        {
            throw HostError("another folder is open now: the command was not run");
        }
        const TerminalProfile profile = profileNamed(plan.profile);
        build::Environment env = environmentOf(profile, *devEnvironment_);
        CommandRun::Request request;
        request.command = plan.command;
        request.profile = plan.profile;
        request.timeoutSeconds = plan.timeoutSeconds;
        if (plan.withoutShell)
        {
            std::optional<std::vector<std::string>> words = plainCommand(plan.command);
            if (!words || plan.program.empty())
            {
                throw std::runtime_error("TerminalHostController::startCommand: only a plain command runs without a shell");
            }
            words->front() = plan.program;
            request.options.args = std::move(*words);
            request.options.env = std::move(env);
        }
        else
        {
            request.options = profile.kind == Kind::CommandPrompt ? commandPromptRun(plan.command, std::move(env)) : powerShellRun(plan.command, std::move(env));
            if (request.options.args.empty())
            {
                throw HostError(plan.profile + " was not found on PATH");
            }
        }
        request.options.cwd = std::filesystem::u8path(plan.folder);
        request.skippedFolders.push_back(build_.session().binaryDir());
        return terminal_.runCommand(std::move(request));
    }

    std::optional<scripting::TerminalRun> TerminalHostController::commandRun(unsigned long long id)
    {
        const scripting::TerminalRun& run = terminal_.commandRun().run();
        return id != 0 && run.id == id ? std::optional<scripting::TerminalRun>(run) : std::nullopt;
    }

    std::string TerminalHostController::commandOutput(unsigned long long id, bool& cut)
    {
        cut = false;
        return commandRun(id) ? terminal_.commandRun().output(cut) : std::string();
    }

    void TerminalHostController::cancelCommand(unsigned long long id)
    {
        if (commandRun(id))
        {
            terminal_.commandRun().cancel();
        }
    }
}
