#pragma once

// The phases cpptools_bench runs. Each writes its results into the open JSON object it is given and prints a
// short summary to stdout. Run one phase per process (--phase) when memory numbers matter: peak memory is
// per process.

#include "bench_util.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace bench {

struct Options {
    std::filesystem::path source;          // the source tree (what is lexed; files outside it are ignored)
    std::filesystem::path build;           // the folder holding compile_commands.json
    std::string label;                     // a name for the corpus in the results ("cpp_codetools", "llvm")
    std::size_t lexLimit = 2000;           // files lexed, spread over the tree (plus the 20 largest); 0 = all
    std::size_t keystrokes = 200;          // simulated edits per file in the incremental lexing test
    std::size_t clangFiles = 20;           // translation units in the libclang phase
    std::size_t indexLimit = 300;          // translation units in the index phase; 0 = all
    unsigned threads = 0;                  // index workers; 0 = the index's default (all cores but one)
    std::vector<std::string> skipFolders;  // folder names (lower case) not lexed
};

// The main files of the compile database in options.build that lie under options.source and exist, sorted.
// Empty when there is no compile_commands.json (the reason in `error`).
std::vector<std::filesystem::path> compileDatabaseFiles(const Options& options, std::string& error);

void runLexPhase(const Options& options, Json& out);
void runClangPhase(const Options& options, Json& out);
void runIndexPhase(const Options& options, Json& out);

// Writes the parse flags compileFlagsFor() finds for `file` as a compile_flags.txt (one argument per line), so the
// GUI benchmark's copy of the file parses as it does in its own tree. False if nothing was found.
bool writeCompileFlags(const Options& options, const std::filesystem::path& file, const std::filesystem::path& out);

} // namespace bench
