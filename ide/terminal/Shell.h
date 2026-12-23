// What the terminal starts, and its raw output as text lines for the Output panel (TM-0; TM-1's VT parser replaces that).
#pragma once

#include <build/process.h>

#include <string>
#include <string_view>
#include <vector>

namespace codetools
{
    // `env` without the variables that would make a `claude` started in the shell bill an API account (the names the Claude
    // sidecar is kept from, docs/ide-claude-panel-plan.md §5a).
    build::Environment shellEnvironment(build::Environment env);

    // PowerShell 7 from env's PATH, else Windows PowerShell; empty when there is neither.
    std::vector<std::string> shellCommand(const build::Environment& env);

    // Splits raw terminal bytes into UTF-8 lines with the control characters made visible (ESC as U+241B).
    class RawLines
    {
    public:
        // drained: nothing more is waiting, so an unfinished line (a prompt) is given out too, but never half a character.
        std::vector<std::string> take(std::string_view bytes, bool drained);

    private:
        std::string pending_;
    };
}
