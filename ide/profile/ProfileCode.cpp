#include "ProfileCode.h"

#include <algorithm>
#include <set>
#include <unordered_map>
#include <utility>

namespace codetools
{
    using profile::Profile;

    namespace
    {
        bool isFunction(const cpptools::IndexedSymbol& symbol)
        {
            using Kind = cpptools::SymbolKind;
            return symbol.isDefinition && (symbol.kind == Kind::Function || symbol.kind == Kind::Method || symbol.kind == Kind::Constructor || symbol.kind == Kind::Destructor);
        }

        bool holds(const cpptools::IndexedSymbol& symbol, std::size_t line)
        {
            return symbol.extentStart.line <= line && line <= symbol.extentEnd.line;
        }

        // The innermost function around a line. Of several on that one line, the one the PDB's name names; null when none is.
        const cpptools::IndexedSymbol* functionAt(const std::vector<cpptools::IndexedSymbol>& functions, std::size_t line, const std::string& name)
        {
            const cpptools::IndexedSymbol* best = nullptr;
            bool several = false;
            const auto named = [&name](const cpptools::IndexedSymbol& symbol) { return !symbol.name.empty() && name.find(symbol.name) != std::string::npos; };
            for (const cpptools::IndexedSymbol& symbol : functions)
            {
                if (!holds(symbol, line))
                {
                    continue;
                }
                const auto length = [](const cpptools::IndexedSymbol& of) { return of.extentEnd.line - of.extentStart.line; };
                if (best == nullptr || length(symbol) < length(*best))
                {
                    best = &symbol;
                    several = false;
                }
                else if (length(symbol) == length(*best) && symbol.usr != best->usr)
                {
                    if (named(symbol) == named(*best))
                    {
                        several = true;
                    }
                    else if (named(symbol))
                    {
                        best = &symbol;
                        several = false;
                    }
                }
            }
            return several ? nullptr : best;
        }
    }

    std::optional<SourceCost> costOf(const Profile& profile, const profile::CallTree& tree, const profile::Selection& selection,
                                     const std::map<std::uint32_t, LineMap>& files, const std::vector<lex::cpp::Loop>& loops, const std::atomic<bool>* cancelled)
    {
        // Where each frame is now; 0: not in this file, or its line is gone.
        std::vector<std::size_t> lineOf(profile.frames.size(), 0);
        std::set<std::size_t> known;
        for (std::size_t i = 0; i < profile.frames.size(); ++i)
        {
            const Profile::Frame& frame = profile.frames[i];
            const auto file = frame.line == 0 ? files.end() : files.find(frame.file);
            if (file != files.end())
            {
                lineOf[i] = file->second.now(frame.line).value_or(0);
                if (lineOf[i] != 0)
                {
                    known.insert(lineOf[i]);
                }
            }
        }
        SourceCost cost;
        if (known.empty())
        {
            return cost;
        }
        // Each frame's group, from the group of its line.
        const auto count = [&](const std::map<std::size_t, std::uint32_t>& groups, std::size_t most) {
            std::vector<std::uint32_t> groupOf(profile.frames.size(), Profile::kNone);
            for (std::size_t i = 0; i < lineOf.size(); ++i)
            {
                const auto group = lineOf[i] == 0 ? groups.end() : groups.find(lineOf[i]);
                groupOf[i] = group == groups.end() ? Profile::kNone : group->second;
            }
            return profile::samplesOf(profile, tree, selection, groupOf, most, cancelled);
        };

        const std::vector<std::size_t> lines(known.begin(), known.end());
        std::map<std::size_t, std::uint32_t> groups;
        for (std::size_t i = 0; i < lines.size(); ++i)
        {
            groups[lines[i]] = static_cast<std::uint32_t>(i);
        }
        const auto byLine = count(groups, lines.size());
        if (!byLine)
        {
            return std::nullopt;
        }
        for (std::size_t i = 0; i < lines.size(); ++i)
        {
            if ((*byLine)[i].total != 0)
            {
                cost.lines.push_back({ lines[i], (*byLine)[i] });
            }
        }

        // Loops of the same depth don't overlap, so a line is in one of them at most.
        std::size_t deepest = 0;
        for (const lex::cpp::Loop& loop : loops)
        {
            deepest = loop.depth > deepest ? loop.depth : deepest;
        }
        std::vector<profile::GroupSamples> ofLoop(loops.size());
        for (std::size_t depth = 1; depth <= deepest; ++depth)
        {
            groups.clear();
            for (std::size_t i = 0; i < loops.size(); ++i)
            {
                if (loops[i].depth != depth)
                {
                    continue;
                }
                for (auto line = known.lower_bound(loops[i].line); line != known.end() && *line <= loops[i].endLine; ++line)
                {
                    groups.emplace(*line, static_cast<std::uint32_t>(i));   // two on one line: the first
                }
            }
            if (groups.empty())
            {
                continue;
            }
            const auto byLoop = count(groups, loops.size());
            if (!byLoop)
            {
                return std::nullopt;
            }
            for (std::size_t i = 0; i < loops.size(); ++i)
            {
                if (loops[i].depth == depth)
                {
                    ofLoop[i] = (*byLoop)[i];
                }
            }
        }
        for (std::size_t i = 0; i < loops.size(); ++i)
        {
            if (ofLoop[i].total != 0)
            {
                cost.loops.push_back({ loops[i], ofLoop[i] });
            }
        }
        return cost;
    }

    ProfileDeclarations declarationsOf(const Profile& profile, const SymbolsIn& symbolsIn, const LineNow& lineNow)
    {
        ProfileDeclarations made;
        made.ofFunction.assign(profile.functions.size(), Profile::kNone);
        std::vector<std::optional<std::vector<cpptools::IndexedSymbol>>> functionsIn(profile.files.size());
        std::unordered_map<std::string, std::uint32_t> ids;   // by USR
        for (const Profile::Frame& frame : profile.frames)
        {
            if (frame.file == Profile::kNone || frame.line == 0 || made.ofFunction[frame.function] != Profile::kNone)
            {
                continue;
            }
            std::optional<std::vector<cpptools::IndexedSymbol>>& functions = functionsIn[frame.file];
            if (!functions)
            {
                functions = profile::isSystemSource(profile.files[frame.file].path) ? std::vector<cpptools::IndexedSymbol>() : symbolsIn(profile.files[frame.file].path);
                functions->erase(std::remove_if(functions->begin(), functions->end(), [](const cpptools::IndexedSymbol& symbol) { return !isFunction(symbol); }), functions->end());
            }
            const std::optional<std::size_t> line = functions->empty() ? std::nullopt : lineNow(frame.file, frame.line);
            const cpptools::IndexedSymbol* symbol = line ? functionAt(*functions, *line, profile.functions[frame.function].name) : nullptr;
            if (symbol == nullptr)
            {
                continue;   // another of the function's lines may tell
            }
            const auto [found, added] = ids.try_emplace(symbol->usr, static_cast<std::uint32_t>(made.all.size()));
            if (added)
            {
                made.all.push_back({ symbol->usr, symbol->qualifiedName, {} });
            }
            made.ofFunction[frame.function] = found->second;
            made.all[found->second].functions.push_back(frame.function);
        }
        return made;
    }
}
