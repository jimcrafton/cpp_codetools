// What the terminal starts, and with which environment.
#pragma once

#include "PtySession.h"

#include <build/process.h>

#include <string>
#include <vector>

namespace codetools
{
    // `env` without the variables that would make a `claude` started in the shell bill an API account (the names the Claude
    // sidecar is kept from, docs/ide-claude-panel-plan.md §5a).
    build::Environment shellEnvironment(build::Environment env);

    // PowerShell 7 from env's PATH, else Windows PowerShell; empty when there is neither.
    std::vector<std::string> shellCommand(const build::Environment& env);

    // The program, command line and environment that run one command in a new PowerShell, or in cmd, and end with its exit code:
    // that of the last program it ran, else 0 or 1 by whether the command succeeded. Without the user's PowerShell profile or
    // cmd's AutoRun, and cmd does not look for programs in the current folder. No args when env's PATH has no such shell.
    PtyOptions powerShellRun(const std::string& command, build::Environment env);
    PtyOptions commandPromptRun(const std::string& command, build::Environment env);
}
