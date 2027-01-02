// What a Linux program needs from the host it is to run on, from its file.
#pragma once

#include "remote/host.h"

#include <filesystem>
#include <optional>
#include <string>

namespace remote {

struct Program {
    std::string machine;       // as uname -m says it: "x86_64", "aarch64"
    std::string interpreter;   // the loader, "/lib64/ld-linux-x86-64.so.2"; empty: static
    std::string glibc;         // the newest version its functions need, "2.34"; empty: none
    // bobDebug.py, which bobc -g puts into a program for gdb (bob's docs/debugging.md): made for this program's own strings and arrays.
    // Empty: not a bob program, or one without debug information.
    std::string bobScript;
};

// nullopt: not a program for 64-bit Linux. The file is not trusted: anything odd in it is that too.
std::optional<Program> readProgram(const std::filesystem::path& file);

// The folder as the program's debug information spells it: with the capitals it was built with, which the debuggers on Linux go by, and '/'.
std::string recordedFolder(const std::filesystem::path& program, const std::filesystem::path& folder);

// Why it can't run there; empty when it can, as far as one can tell from here.
std::string cannotRun(const Program& program, const HostInfo& host);

} // namespace remote
