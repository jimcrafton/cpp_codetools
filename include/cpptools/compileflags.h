#pragma once

#include <string>
#include <vector>

namespace cpptools {

// The flags to parse one file with, and where they came from.
struct CompileFlags {
    // Ready for Parser::parseBuffer(): no compiler name, no source file, no output options; relative
    // include paths made absolute; "--driver-mode=cl" first when they were an MSVC command line.
    std::vector<std::string> args;
    // The compile_commands.json or compile_flags.txt they came from - empty when nothing was found
    // and args are just defaultCompileArgs() (no include paths: <angle> and "project" includes of
    // the file won't be found).
    std::string origin;
    // They are a host's (setProjectCompileDatabase): complete, and nothing of this computer's belongs with them.
    bool forHost = false;

    bool fromProject() const { return !origin.empty(); }
};

// The flags for filePath, as a build would give them:
//  * from the nearest compile_commands.json - looked for beside each directory from the file's
//    upward, and in its build*/, cmake-build*/ and out/... subdirectories (the newest one wins) - the
//    file's own entry; or, for a file with none (a header, a new file), the entry of the closest
//    source file (same directory first, then the most path in common);
//  * else from the nearest compile_flags.txt (one flag per line, relative paths against its own
//    directory) - and one in the very directory of a compile_commands.json wins over it, because
//    that's the order libclang's own loader uses;
//  * else defaultCompileArgs().
// A header is parsed as C++ whatever the language of the entry it borrowed flags from. Never throws.
CompileFlags compileFlagsFor(const std::string& filePath);

// The build folder whose compile_commands.json compileFlagsFor() uses first for files under sourceRoot (the IDE's
// selected preset), before any it finds by looking. A file it has no entry for, or a missing database, falls back to
// looking. An empty databaseDir clears it. forHost: it is for code built on another system (remote/headers.h); a C file is
// then read as C, and a header as its neighbours are. Any thread.
void setProjectCompileDatabase(const std::string& sourceRoot, const std::string& databaseDir, bool forHost = false);

// Whether compileFlagsFor() keeps each compile_commands.json opened between calls (valid while the file's modification
// time is unchanged) instead of opening it again for every file. On by default; the tests turn it off to compare the two. Any thread.
void setCompileDatabaseCacheEnabled(bool enabled);

// The part of compileFlagsFor() that turns one compile command into parse arguments: commandLine is
// the whole command (compiler first), directory what its relative paths are relative to, and
// sourceFile the file it compiles (dropped from the result).
std::vector<std::string> cleanCommandLine(const std::vector<std::string>& commandLine,
                                          const std::string& directory, const std::string& sourceFile);

} // namespace cpptools
