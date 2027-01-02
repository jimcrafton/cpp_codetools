// Who keeps a file open, for a linker that can't write its output: a program that still runs is the usual reason.
#pragma once

#include "build/diagnostics.h"

#include <filesystem>
#include <string>
#include <vector>

namespace build {

struct FileUser {
    unsigned long pid = 0;
    std::string name;   // the program's file name, UTF-8; what Windows calls it when that can't be read
};

// The programs that run `file`, have loaded it or have it open (Windows' Restart Manager). Empty when there are none, or none can be found out.
std::vector<FileUser> usersOf(const std::filesystem::path& file);

// For an error about a file a tool couldn't write (LNK1104, LNK1168, LNK1201, lld-link's "permission denied"): "app.exe is in use by app.exe
// (process 1234)...", and what to do about it. Empty for any other, and when nobody uses the file. A relative name is looked for in `folders`.
std::string whyNotWritten(const Diagnostic& problem, const std::vector<std::filesystem::path>& folders);

} // namespace build
