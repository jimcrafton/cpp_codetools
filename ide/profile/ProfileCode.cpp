#include "ProfileCode.h"

#include "ProfileHeat.h"
#include "ProfileLayout.h"

#include <newui/utils.h>

#include <algorithm>
#include <cstdio>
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

    std::string withoutArguments(const std::string& name)
    {
        std::string made;
        std::size_t depth = 0;
        for (std::size_t i = 0; i < name.size(); ++i)
        {
            const char c = name[i];
            if (c == '<' && depth == 0)
            {
                const bool named = i == 0 || name[i - 1] == ':' || name[i - 1] == '`';   // "<lambda_1>"
                const std::size_t end = named ? name.find('>', i) : std::string::npos;
                if (named && end == std::string::npos)
                {
                    return name;
                }
                if (named)
                {
                    made.append(name, i, end - i + 1);
                    i = end;
                    continue;
                }
                constexpr const char* kOperator = "operator";
                const std::size_t length = std::char_traits<char>::length(kOperator);
                if (made.size() >= length && made.compare(made.size() - length, length, kOperator) == 0)
                {
                    return name;   // where the operator ends and its arguments start can't be told
                }
                made += "<...>";
            }
            if (c == '<')
            {
                ++depth;
            }
            else if (c == '>' && depth != 0)
            {
                --depth;
            }
            else if (depth == 0)
            {
                made += c;
            }
        }
        return depth == 0 ? made : name;
    }

    ProfileInstances instancesOf(const Profile& profile, const ProfileDeclarations& declarations)
    {
        ProfileInstances made;
        made.ofFunction.assign(profile.functions.size(), Profile::kNone);
        std::map<std::string, ProfileInstances::Template> found;
        for (std::size_t i = 0; i < declarations.ofFunction.size(); ++i)
        {
            if (declarations.ofFunction[i] == Profile::kNone)
            {
                continue;
            }
            const std::string name = withoutArguments(profile.functions[i].name);
            if (name == profile.functions[i].name)
            {
                continue;   // not an instance
            }
            const std::string key = declarations.all[declarations.ofFunction[i]].usr + " " + name;   // a lambda in it is not the template
            ProfileInstances::Template& one = found[key];
            one.key = key;
            one.name = name;
            one.functions.push_back(static_cast<std::uint32_t>(i));
        }
        for (auto& [key, one] : found)
        {
            if (one.functions.size() < 2)
            {
                continue;
            }
            for (const std::uint32_t function : one.functions)
            {
                made.ofFunction[function] = static_cast<std::uint32_t>(made.all.size());
            }
            made.all.push_back(std::move(one));
        }
        return made;
    }

    std::vector<DeclarationCost> declarationCosts(const profile::CallTree& tree, const profile::Totals& totals, const ProfileDeclarations& declarations)
    {
        const std::vector<profile::CallTree::Node>& nodes = tree.nodes();
        const auto declarationAt = [&](std::uint32_t node) {
            const std::uint32_t function = nodes[node].function;
            return function == Profile::kNone ? Profile::kNone : declarations.ofFunction[function];
        };
        std::vector<DeclarationCost> made(declarations.all.size());
        // Samples by who called: declarations first, then functions without one.
        struct Caller
        {
            std::size_t samples = 0;
            std::uint32_t function = Profile::kNone;
            std::size_t most = 0;   // of one function of the declaration
        };
        std::vector<std::map<std::uint64_t, Caller>> callers(made.size());
        for (std::size_t i = 0; i < nodes.size(); ++i)
        {
            const auto node = static_cast<std::uint32_t>(i);
            const std::uint32_t declaration = totals.total[i] == 0 ? Profile::kNone : declarationAt(node);
            if (declaration == Profile::kNone)
            {
                continue;
            }
            made[declaration].samples.own += totals.own[i];
            std::uint32_t above = nodes[i].caller;
            while (above != Profile::kNone && declarationAt(above) != declaration)
            {
                above = nodes[above].caller;
            }
            if (above != Profile::kNone)
            {
                continue;   // counted by its outermost call
            }
            made[declaration].samples.total += totals.total[i];
            const std::uint32_t caller = nodes[i].caller == Profile::kNone ? Profile::kNone : nodes[nodes[i].caller].function;
            if (caller == Profile::kNone)
            {
                continue;
            }
            const std::uint32_t known = declarations.ofFunction[caller];
            Caller& by = callers[declaration][known != Profile::kNone ? known : std::uint64_t{ declarations.all.size() } + caller];
            by.samples += totals.total[i];
            if (totals.total[i] > by.most)
            {
                by.most = totals.total[i];
                by.function = caller;
            }
        }
        for (std::size_t i = 0; i < made.size(); ++i)
        {
            made[i].callers = callers[i].size();
            for (const auto& [id, by] : callers[i])
            {
                if (by.samples > made[i].callerSamples)
                {
                    made[i].caller = by.function;
                    made[i].callerSamples = by.samples;
                }
            }
        }
        return made;
    }

    std::string costText(const Profile& profile, const ProfileDeclarations& declarations, const DeclarationCost& cost, std::size_t samples, bool part)
    {
        if (cost.samples.total == 0 || samples == 0)
        {
            return {};
        }
        const double share = 100.0 * static_cast<double>(cost.samples.total) / static_cast<double>(samples);
        char number[32];
        std::snprintf(number, sizeof(number), share < 0.1 ? "Less than 0.1%%" : "%.1f%%", share);
        std::string text = number + std::string(part ? " of the selected time in the last profile" : " of the last profile");
        if (cost.caller != Profile::kNone)
        {
            const std::uint32_t known = declarations.ofFunction[cost.caller];
            const std::string name = known != Profile::kNone ? declarations.all[known].name : shortName(profile.functions[cost.caller].name);
            // "Mostly" is more than half of it.
            const char* how = cost.callers == 1 ? ", called from " : cost.callerSamples * 2 > cost.samples.total ? ", called mostly from " : ", called most often from ";
            text += how + (name.empty() ? "(no name)" : name);
        }
        return text;
    }

    std::vector<HotLoop> hotLoops(const SourceCost& cost, const std::vector<std::size_t>& lines, const std::wstring& text, std::size_t samples)
    {
        std::vector<HotLoop> made;
        for (const SourceCost::Loop& loop : cost.loops)
        {
            const bool here = std::any_of(lines.begin(), lines.end(), [&loop](std::size_t line) { return loop.extent.line <= line && line <= loop.extent.endLine; });
            if (here && static_cast<double>(loop.samples.total) >= kLeastHeat * static_cast<double>(samples))
            {
                made.push_back({ loop.extent.line, loop.extent.endLine, loop.samples.total, {}, loop.samples.own });
            }
        }
        std::size_t line = 1;   // `made` is in file order
        std::size_t at = 0;
        for (HotLoop& loop : made)
        {
            for (; line < loop.line && at != std::wstring::npos; ++line)
            {
                const std::size_t end = text.find(L'\n', at);
                at = end == std::wstring::npos ? end : end + 1;
            }
            if (at == std::wstring::npos)
            {
                break;
            }
            const std::size_t first = text.find_first_not_of(L" \t", at);
            const std::size_t end = text.find_first_of(L"\r\n", at);
            if (first != std::wstring::npos && (end == std::wstring::npos || first < end))
            {
                loop.text = newui::wideToUtf8(text.substr(first, end == std::wstring::npos ? end : end - first));
            }
        }
        std::stable_sort(made.begin(), made.end(), [](const HotLoop& a, const HotLoop& b) { return a.samples > b.samples; });
        return made;
    }

    std::vector<std::uint32_t> firstVersions(const Profile& profile)
    {
        const ProfileFiles files(profile);
        std::vector<std::uint32_t> first;
        first.reserve(profile.files.size());
        for (const Profile::SourceFile& file : profile.files)
        {
            first.push_back(files.find(file.path).front());   // it is in there itself
        }
        return first;
    }

    std::optional<FileCosts> fileCosts(const Profile& profile, const profile::CallTree& tree, const profile::Selection& selection, std::size_t samples,
                                       const std::atomic<bool>* cancelled)
    {
        const std::vector<std::uint32_t> first = firstVersions(profile);
        std::vector<std::uint32_t> groupOf;
        groupOf.reserve(profile.frames.size());
        for (const Profile::Frame& frame : profile.frames)
        {
            groupOf.push_back(frame.file == Profile::kNone ? Profile::kNone : first[frame.file]);
        }
        auto files = profile::samplesOf(profile, tree, selection, groupOf, profile.files.size(), cancelled);
        if (!files)
        {
            return std::nullopt;
        }
        FileCosts costs;
        costs.files = std::move(*files);
        costs.elsewhere = samples;
        for (const profile::GroupSamples& file : costs.files)
        {
            costs.elsewhere -= file.own;
        }
        return costs;
    }

    std::vector<MapFile> mapFiles(const Profile& profile, const std::vector<std::string>& project, LineCounts& lines, const std::atomic<bool>* stopped)
    {
        const ProfileFiles files(profile);
        const std::vector<std::uint32_t> first = firstVersions(profile);
        std::vector<std::size_t> lastLine(profile.files.size(), 0);
        for (const Profile::Frame& frame : profile.frames)
        {
            if (frame.file != Profile::kNone && lastLine[first[frame.file]] < frame.line)
            {
                lastLine[first[frame.file]] = frame.line;
            }
        }
        std::vector<MapFile> made;
        std::vector<bool> taken(profile.files.size(), false);
        const auto add = [&](const std::string& path, std::uint32_t file) {
            if (stopped != nullptr && *stopped)
            {
                return;
            }
            MapFile one;
            one.path = path;
            one.file = file;
            one.system = profile::isSystemSource(path);
            one.lines = lines.of(path).value_or(file == Profile::kNone ? 0 : lastLine[file]);
            made.push_back(std::move(one));
        };
        for (const std::string& path : project)
        {
            const std::vector<std::uint32_t> found = files.find(path);
            const std::uint32_t file = found.empty() ? Profile::kNone : found.front();
            if (file == Profile::kNone || !taken[file])
            {
                add(path, file);
            }
            if (file != Profile::kNone)
            {
                taken[file] = true;
            }
        }
        for (std::size_t i = 0; i < profile.files.size(); ++i)
        {
            if (first[i] == i && !taken[i])
            {
                add(profile.files[i].path, static_cast<std::uint32_t>(i));
            }
        }
        return made;
    }
}
