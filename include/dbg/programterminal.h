// A terminal for a program that is debugged through DAP: it can be typed to, and shows what the program prints (remote/terminal.h).
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dbg {

// For one launch: run() or open(), once, and then ended(). lldb-dap has its program started in the terminal; gdb wants the terminal's name.
class ProgramTerminal {
public:
    struct Program {
        std::vector<std::string> args;
        std::string cwd;
        std::vector<std::pair<std::string, std::string>> env;   // on top of the computer's own
    };

    virtual ~ProgramTerminal() = default;
    ProgramTerminal(const ProgramTerminal&) = delete;
    ProgramTerminal& operator=(const ProgramTerminal&) = delete;

    // Both wait until it is done, `stopped` says yes (asked again and again), or it takes too long.
    // The process's id; 0, with `error`: it didn't start.
    virtual std::uint32_t run(const Program& program, const std::function<bool()>& stopped, std::string& error) = 0;
    // The terminal's file name; empty, with `error`: there is none.
    virtual std::string open(const std::function<bool()>& stopped, std::string& error) = 0;
    // The debugging is over, whether or not anything ran. nullopt: the program was ended, or never started. Again: nothing happens.
    virtual void ended(std::optional<int> exitCode) = 0;

protected:
    ProgramTerminal() = default;
};

} // namespace dbg
