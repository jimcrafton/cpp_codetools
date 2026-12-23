// What the terminal starts, and with which environment.
#pragma once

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
}
