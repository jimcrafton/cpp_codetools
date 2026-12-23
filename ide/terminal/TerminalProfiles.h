// The shells a terminal tab can run. The setting CodeTools.terminal.profiles lists them, separated by ';', the default
// first: a name of ours ("PowerShell", "Command Prompt", "Developer PowerShell"), or "Name = command line".
#pragma once

#include <build/process.h>

#include <string>
#include <vector>

namespace codetools
{
    struct TerminalProfile
    {
        enum class Kind { PowerShell, CommandPrompt, DeveloperPowerShell, Custom };

        std::string name;
        Kind kind = Kind::PowerShell;
        std::string command;   // Custom: the command line

        // Its environment is the Visual Studio one (build::DevEnvironmentSource).
        bool wantsDevEnvironment() const { return kind == Kind::DeveloperPowerShell; }
    };

    // Entries that are no profile, and names given twice, are left out; never empty (ours, when nothing is left).
    std::vector<TerminalProfile> terminalProfiles(const std::string& setting);

    // The program and its arguments; empty when env's PATH has no such program.
    std::vector<std::string> profileCommand(const TerminalProfile& profile, const build::Environment& env);
}
