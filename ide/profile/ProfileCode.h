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

    // "Box<int>::get<3>" as "Box<...>::get<...>": the same for all instances of a template. Lambdas keep their brackets.
    std::string withoutArguments(const std::string& name);

    // The functions that are instances of one template, when there are several.
    struct ProfileInstances
    {
        struct Template
        {
            std::string key;                        // stays the same when the declarations are found again
            std::string name;                       // "Box<...>::get"
            std::vector<std::uint32_t> functions;   // in Profile::functions
        };
        std::vector<Template> all;
        std::vector<std::uint32_t> ofFunction;   // by Profile::functions, in `all`; kNone: not one of several
    };
    ProfileInstances instancesOf(const profile::Profile& profile, const ProfileDeclarations& declarations);

    // What a declaration cost, and who called it: the callers of its outermost call in each stack.
    struct DeclarationCost
    {
        profile::GroupSamples samples;
        std::uint32_t caller = profile::Profile::kNone;   // the one with most samples, in Profile::functions
        std::size_t callerSamples = 0;                    // through it
        std::size_t callers = 0;                          // functions, or declarations where they are known
    };
    // By ProfileDeclarations::all. `totals`: aggregate() over the same tree.
    std::vector<DeclarationCost> declarationCosts(const profile::CallTree& tree, const profile::Totals& totals, const ProfileDeclarations& declarations);
    // For the hover: "4.1% of the last profile, called mostly from paint". `part`: of a time that is selected. "" without samples.
    std::string costText(const profile::Profile& profile, const ProfileDeclarations& declarations, const DeclarationCost& cost, std::size_t samples, bool part);

    // A loop of a function, for a list.
    struct HotLoop
    {
        std::size_t line = 0;      // 1-based, in the text as it is now
        std::size_t endLine = 0;
        std::size_t samples = 0;   // with what it calls
        std::string text;          // its first line
    };
    // The loops with at least kLeastHeat of `samples` that one of `lines` is in, hottest first. `lines`: where the function has samples.
    constexpr double kLeastHeat = 0.005;   // a part of the samples; less isn't shown
    std::vector<HotLoop> hotLoops(const SourceCost& cost, const std::vector<std::size_t>& lines, const std::wstring& text, std::size_t samples);
}
