// The user's folders for every project (docs/ide-plan.md, "Tools and Directories"): programs, headers and libraries a
// CMake build finds beside what Visual Studio's environment has, and folders New Project can name.
#pragma once

#include "build/process.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace build {

struct Directories {
    std::vector<std::filesystem::path> tools;       // before everything on PATH
    std::vector<std::filesystem::path> includes;    // after INCLUDE's own
    std::vector<std::filesystem::path> libraries;   // after LIB's own
    std::map<std::string, std::filesystem::path> named;

    // `base` with the first three added.
    Environment apply(const Environment& base) const;
    bool operator==(const Directories& o) const;
};

// The lists as they are typed: folders separated by ';' (quotes around one are dropped), and for `named`, name=folder.
struct DirectoryLists {
    std::string tools;
    std::string includes;
    std::string libraries;
    std::string named;
};
// What is no folder of this computer's, or has no name, is left out and reported in `problems`.
Directories readDirectories(const DirectoryLists& lists, std::vector<std::string>& problems);

// Process-wide, as setBobToolOptions: the IDE sets them from its settings, and a CMake backend uses them from its next run.
void setDirectories(const Directories& directories);
Directories directories();

} // namespace build
