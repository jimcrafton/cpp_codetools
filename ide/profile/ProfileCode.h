#pragma once

#include "ProfileSource.h"

#include <cpptools/projectindex.h>
#include <lex/cpp_loops.h>
#include <profile/aggregate.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

// A profile's numbers on the code as it is now (docs/profiler-plan.md, PF-3). No window, any thread.
namespace codetools
{
    // What a source file's lines and loops cost.
    struct SourceCost
    {
        struct Line
        {
            std::size_t line = 0;   // 1-based, in the text as it is now
            profile::GroupSamples samples;
        };
        struct Loop
        {
            lex::cpp::Loop extent;
            profile::GroupSamples samples;   // of its lines and what they call; each sample once
        };
        std::vector<Line> lines;   // those that have samples, by line
        std::vector<Loop> loops;   // the same, in file order
    };
    // `files`: the file's places in Profile::files (more than one when parts of the program were compiled from different versions of it),
    // each with where its lines are now. `loops`: of the text as it is now. nullopt: `cancelled` became true.
    std::optional<SourceCost> costOf(const profile::Profile& profile, const profile::CallTree& tree, const profile::Selection& selection,
                                     const std::map<std::uint32_t, LineMap>& files, const std::vector<lex::cpp::Loop>& loops,
                                     const std::atomic<bool>* cancelled = nullptr);

    // The functions of a profile by the declaration they were compiled from: all instances of a template are one, and lambdas belong to
    // the function they are written in.
    struct ProfileDeclarations
    {
        struct Declaration
        {
            std::string usr;
            std::string name;                       // qualified
            std::vector<std::uint32_t> functions;   // in Profile::functions
        };
        std::vector<Declaration> all;
        std::vector<std::uint32_t> ofFunction;   // by Profile::functions, in `all`; kNone: the index doesn't know it
    };
    // The index's declarations in a file.
    using SymbolsIn = std::function<std::vector<cpptools::IndexedSymbol>(const std::string& path)>;
    // Where a line of Profile::files[file] is in the text the index read; nullopt: not there any more.
    using LineNow = std::function<std::optional<std::size_t>(std::uint32_t file, std::size_t line)>;
    ProfileDeclarations declarationsOf(const profile::Profile& profile, const SymbolsIn& symbolsIn, const LineNow& lineNow);
}
