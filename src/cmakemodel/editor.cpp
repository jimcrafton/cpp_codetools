#include <cmakemodel/editor.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>

namespace cmakemodel
{
    namespace
    {
        using lex::cmake::Argument;
        using lex::cmake::Command;

        bool equalsAny(std::wstring_view value, std::initializer_list<std::wstring_view> words)
        {
            return std::find(words.begin(), words.end(), value) != words.end();
        }

        bool isDeclarationKeyword(std::wstring_view value)
        {
            return equalsAny(value, {L"STATIC", L"SHARED", L"MODULE", L"OBJECT", L"INTERFACE", L"UNKNOWN", L"GLOBAL",
                                     L"EXCLUDE_FROM_ALL", L"WIN32", L"MACOSX_BUNDLE"});
        }

        bool isScopeKeyword(std::wstring_view value)
        {
            return equalsAny(value, {L"PRIVATE", L"PUBLIC", L"INTERFACE", L"LINK_PRIVATE", L"LINK_PUBLIC",
                                     L"LINK_INTERFACE_LIBRARIES"});
        }

        const wchar_t* scopeName(LinkScope scope)
        {
            switch (scope)
            {
            case LinkScope::Public:
                return L"PUBLIC";
            case LinkScope::Interface:
                return L"INTERFACE";
            default:
                return L"PRIVATE";
            }
        }

        std::wstring lowered(std::wstring_view text)
        {
            std::wstring out(text);
            for (wchar_t& c : out)
            {
                c = static_cast<wchar_t>(std::towlower(c));
            }
            return out;
        }

        // A source as CMake files spell it, for comparing: '/', no "./" or current-dir prefix, case folded (Windows).
        std::wstring comparablePath(std::wstring_view path)
        {
            std::wstring p(path);
            std::replace(p.begin(), p.end(), L'\\', L'/');
            for (std::wstring_view prefix : {std::wstring_view(L"${CMAKE_CURRENT_SOURCE_DIR}/"),
                                             std::wstring_view(L"${CMAKE_CURRENT_LIST_DIR}/"), std::wstring_view(L"./")})
            {
                if (p.compare(0, prefix.size(), prefix) == 0)
                {
                    p.erase(0, prefix.size());
                }
            }
            return lowered(p);
        }

        // "${NAME}" exactly: the variable's name; empty otherwise.
        std::wstring variableName(const Argument& arg)
        {
            const std::wstring& v = arg.value;
            if (v.size() > 3 && v.compare(0, 2, L"${") == 0 && v.back() == L'}'
                && v.find_first_of(L"${}", 2) == v.size() - 1)
            {
                return v.substr(2, v.size() - 3);
            }
            return {};
        }

        std::wstring quoted(std::wstring_view value)
        {
            if (value.find_first_of(L" \t()#\";\\") == std::wstring_view::npos && !value.empty())
            {
                return std::wstring(value);
            }
            std::wstring out = L"\"";
            for (wchar_t c : value)
            {
                if (c == L'"' || c == L'\\')
                {
                    out += L'\\';
                }
                out += c;
            }
            return out + L"\"";
        }

        EditPlan refused(std::wstring reason, std::uint32_t line = 0)
        {
            EditPlan plan;
            plan.status = EditStatus::Refused;
            plan.reason = std::move(reason);
            plan.line = line;
            return plan;
        }

        EditPlan unchanged(std::wstring reason, std::uint32_t line = 0)
        {
            EditPlan plan = refused(std::move(reason), line);
            plan.status = EditStatus::Unchanged;
            return plan;
        }

        EditPlan changed(TextEdit edit)
        {
            EditPlan plan;
            plan.status = EditStatus::Changed;
            plan.edits.push_back(std::move(edit));
            return plan;
        }

        std::wstring quote(std::wstring_view s)
        {
            return L"'" + std::wstring(s) + L"'";
        }
    }

    // A run of items in one command: a declaration's sources, one keyword section of target_sources /
    // target_link_libraries, or a set()'s values.
    struct CMakeFileEditor::Group
    {
        std::size_t command = 0;
        std::wstring keyword;                 // "PRIVATE", ...; empty for none
        std::optional<std::size_t> keywordArg;
        std::vector<std::size_t> items;       // argument indexes
        std::size_t anchor = 0;               // the argument an item goes after when there are none
        bool removable = false;               // the command may go once it has nothing left but the target
    };

    struct CMakeFileEditor::Declaration
    {
        std::size_t command = 0;
        Group sources;
    };

    bool applyEdits(std::wstring& text, const std::vector<TextEdit>& edits)
    {
        std::vector<TextEdit> sorted = edits;
        std::stable_sort(sorted.begin(), sorted.end(), [](const TextEdit& a, const TextEdit& b) { return a.offset < b.offset; });
        std::size_t end = 0;
        for (const TextEdit& e : sorted)
        {
            if (e.offset < end || e.offset > text.size() || e.length > text.size() - e.offset)
            {
                return false;
            }
            end = e.offset + e.length;
        }
        for (auto it = sorted.rbegin(); it != sorted.rend(); ++it)
        {
            text.replace(it->offset, it->length, it->text);
        }
        return true;
    }

    CMakeFileEditor::CMakeFileEditor(std::wstring text)
        : text_(std::move(text)), parsed_(lex::cmake::parse(text_))
    {
        if (text_.find(L"\r\n") != std::wstring::npos)
        {
            newline_ = L"\r\n";
        }
    }

    // ---- text positions ----

    std::size_t CMakeFileEditor::lineStart(std::size_t offset) const
    {
        while (offset > 0 && text_[offset - 1] != L'\n')
        {
            --offset;
        }
        return offset;
    }

    std::size_t CMakeFileEditor::lineEnd(std::size_t offset) const
    {
        while (offset < text_.size() && text_[offset] != L'\n' && text_[offset] != L'\r')
        {
            ++offset;
        }
        return offset;
    }

    std::size_t CMakeFileEditor::nextLineStart(std::size_t offset) const
    {
        std::size_t at = lineEnd(offset);
        if (at < text_.size() && text_[at] == L'\r')
        {
            ++at;
        }
        if (at < text_.size() && text_[at] == L'\n')
        {
            ++at;
        }
        return at;
    }

    std::wstring CMakeFileEditor::indentAt(std::size_t offset) const
    {
        const std::size_t start = lineStart(offset);
        std::size_t at = start;
        while (at < text_.size() && (text_[at] == L' ' || text_[at] == L'\t'))
        {
            ++at;
        }
        return text_.substr(start, at - start);
    }

    bool CMakeFileEditor::onlySpaceBetween(std::size_t from, std::size_t to) const
    {
        for (std::size_t i = from; i < to && i < text_.size(); ++i)
        {
            if (text_[i] != L' ' && text_[i] != L'\t')
            {
                return false;
            }
        }
        return true;
    }

    std::size_t CMakeFileEditor::endOfLineAfter(std::size_t offset) const
    {
        const std::size_t end = lineEnd(offset);
        for (const lex::cmake::Comment& c : parsed_.comments)
        {
            if (c.offset >= offset && c.offset < end && onlySpaceBetween(offset, c.offset))
            {
                return c.end;
            }
        }
        return offset;
    }

    // ---- finding things ----

    std::optional<CMakeFileEditor::Declaration> CMakeFileEditor::findDeclaration(std::wstring_view target, std::uint32_t declaredAt,
                                                                                 EditPlan& refusal) const
    {
        std::vector<std::size_t> found;
        for (std::size_t i = 0; i < parsed_.commands.size(); ++i)
        {
            const Command& c = parsed_.commands[i];
            if (!(c.is(L"add_executable") || c.is(L"add_library")) || c.args.empty() || c.args[0].value != target)
            {
                continue;
            }
            const bool elsewhere = std::any_of(c.args.begin() + 1, c.args.end(), [](const Argument& a) {
                return a.value == L"IMPORTED" || a.value == L"ALIAS";
            });
            if (!elsewhere)
            {
                found.push_back(i);
            }
        }
        if (declaredAt != 0 && found.size() > 1)
        {
            std::vector<std::size_t> at;
            for (std::size_t i : found)
            {
                if (parsed_.commands[i].line + 1 == declaredAt)
                {
                    at.push_back(i);
                }
            }
            if (!at.empty())
            {
                found = at;
            }
        }
        if (found.empty())
        {
            refusal = refused(L"this file has no add_executable/add_library for " + quote(target));
            return std::nullopt;
        }
        const Command& c = parsed_.commands[found.front()];
        if (found.size() > 1)
        {
            refusal = refused(quote(target) + L" is declared more than once in this file", c.line + 1);
            return std::nullopt;
        }
        for (const std::wstring& opener : parsed_.enclosing(c))
        {
            if (opener == L"foreach" || opener == L"while" || opener == L"function" || opener == L"macro")
            {
                refusal = refused(quote(target) + L" is declared inside a " + opener + L"(): edit it by hand", c.line + 1);
                return std::nullopt;
            }
        }
        if (!c.complete)
        {
            refusal = refused(L"the declaration of " + quote(target) + L" is missing its ')'", c.line + 1);
            return std::nullopt;
        }
        Declaration d;
        d.command = found.front();
        d.sources.command = d.command;
        d.sources.anchor = c.args.size() - 1;
        for (std::size_t a = 1; a < c.args.size(); ++a)
        {
            if (!c.args[a].isParen() && !isDeclarationKeyword(c.args[a].value))
            {
                d.sources.items.push_back(a);
            }
        }
        return d;
    }

    std::vector<std::size_t> CMakeFileEditor::callsFor(std::wstring_view command, std::wstring_view target) const
    {
        std::vector<std::size_t> out;
        for (std::size_t i = 0; i < parsed_.commands.size(); ++i)
        {
            const Command& c = parsed_.commands[i];
            if (c.is(command) && c.complete && !c.args.empty() && c.args[0].value == target)
            {
                out.push_back(i);
            }
        }
        return out;
    }

    std::vector<CMakeFileEditor::Group> CMakeFileEditor::groupsOf(std::size_t command, bool keywordGroups) const
    {
        const Command& c = parsed_.commands[command];
        std::vector<Group> groups;
        Group current;
        current.command = command;
        current.anchor = 0;
        current.removable = keywordGroups;
        for (std::size_t a = 1; a < c.args.size(); ++a)
        {
            const Argument& arg = c.args[a];
            if (arg.isParen())
            {
                continue;
            }
            if (keywordGroups && isScopeKeyword(arg.value))
            {
                if (current.keywordArg || !current.items.empty())
                {
                    groups.push_back(current);
                }
                current.keyword = arg.value;
                current.keywordArg = a;
                current.items.clear();
                current.anchor = a;
                continue;
            }
            if (!keywordGroups && (arg.value == L"CACHE" || arg.value == L"PARENT_SCOPE"))
            {
                break;
            }
            current.items.push_back(a);
        }
        if (current.keywordArg || !current.items.empty())
        {
            groups.push_back(current);
        }
        return groups;
    }

    // ---- making edits ----

    TextEdit CMakeFileEditor::insertInto(const Group& group, std::wstring_view value) const
    {
        const Command& c = parsed_.commands[group.command];
        const std::wstring item = quoted(value);
        if (group.items.empty())
        {
            return {c.args[group.anchor].end, 0, L" " + item};
        }

        bool ownLines = true;    // every item starts its own line: the new one does too
        bool sorted = group.items.size() >= 2;
        for (std::size_t n = 0; n < group.items.size(); ++n)
        {
            const Argument& arg = c.args[group.items[n]];
            ownLines = ownLines && onlySpaceBetween(lineStart(arg.offset), arg.offset);
            sorted = sorted && !arg.isDynamic()
                     && (n == 0 || lowered(c.args[group.items[n - 1]].value) <= lowered(arg.value));
        }
        if (sorted)
        {
            for (std::size_t index : group.items)
            {
                const Argument& arg = c.args[index];
                if (lowered(value) < lowered(arg.value))
                {
                    return {arg.offset, 0, item + (ownLines ? newline_ + indentAt(arg.offset) : std::wstring(L" "))};
                }
            }
        }
        const Argument& last = c.args[group.items.back()];
        if (ownLines)
        {
            return {endOfLineAfter(last.end), 0, newline_ + indentAt(last.offset) + item};
        }
        return {last.end, 0, L" " + item};
    }

    TextEdit CMakeFileEditor::insertCommandAfter(std::size_t after, const std::wstring& command) const
    {
        const Command& c = parsed_.commands[after];
        return {endOfLineAfter(c.end), 0, newline_ + indentAt(c.offset) + command};
    }

    EditPlan CMakeFileEditor::removeItems(const std::vector<Group>& groups, std::wstring_view value, bool isPath) const
    {
        const std::wstring wanted = isPath ? comparablePath(value) : std::wstring(value);
        std::map<std::size_t, std::set<std::size_t>> removedByCommand;
        std::map<std::size_t, bool> removable;
        std::uint32_t firstLine = 0;
        for (const Group& g : groups)
        {
            const Command& c = parsed_.commands[g.command];
            std::size_t matched = 0;
            for (std::size_t index : g.items)
            {
                const std::wstring& v = c.args[index].value;
                if ((isPath ? comparablePath(v) : v) == wanted)
                {
                    removedByCommand[g.command].insert(index);
                    ++matched;
                    if (firstLine == 0)
                    {
                        firstLine = c.args[index].line + 1;
                    }
                }
            }
            if (matched > 0 && matched == g.items.size() && g.keywordArg)
            {
                removedByCommand[g.command].insert(*g.keywordArg);
            }
            removable[g.command] = g.removable;
        }
        if (removedByCommand.empty())
        {
            return unchanged(quote(value) + L" isn't listed here");
        }

        std::vector<std::pair<std::size_t, std::size_t>> ranges;
        for (const auto& [index, removed] : removedByCommand)
        {
            const Command& c = parsed_.commands[index];
            std::size_t remaining = 0;
            for (std::size_t a = 1; a < c.args.size(); ++a)
            {
                remaining += removed.count(a) == 0 && !c.args[a].isParen() ? 1 : 0;
            }
            if (remaining == 0 && removable[index])
            {
                const std::size_t start = lineStart(c.offset);
                const bool wholeLines = onlySpaceBetween(start, c.offset) && endOfLineAfter(c.end) == c.end
                                        && onlySpaceBetween(c.end, lineEnd(c.end));
                ranges.emplace_back(wholeLines ? start : c.offset, wholeLines ? nextLineStart(c.end) : c.end);
                continue;
            }
            for (std::size_t a : removed)
            {
                const Argument& arg = c.args[a];
                const std::size_t start = lineStart(arg.offset);
                const bool firstOnLine = onlySpaceBetween(start, arg.offset);
                if (firstOnLine && onlySpaceBetween(arg.end, lineEnd(arg.end)))
                {
                    ranges.emplace_back(start, nextLineStart(arg.end));
                    continue;
                }
                // Join onto the last argument that stays, so removing neighbours leaves "a.cpp)", not a lone ")".
                std::size_t kept = a;
                while (kept > 0 && removed.count(kept - 1) != 0)
                {
                    --kept;
                }
                const std::size_t previous = kept > 0 ? c.args[kept - 1].end : c.openParen + 1;
                bool commentBetween = false;
                for (const lex::cmake::Comment& comment : parsed_.comments)
                {
                    commentBetween = commentBetween || (comment.offset >= previous && comment.offset < arg.offset);
                }
                if (commentBetween)
                {
                    ranges.emplace_back(firstOnLine ? start : arg.offset, arg.end);
                }
                else
                {
                    ranges.emplace_back(previous, arg.end);
                }
            }
        }

        std::sort(ranges.begin(), ranges.end());
        EditPlan plan;
        plan.status = EditStatus::Changed;
        plan.line = firstLine;
        for (const auto& [from, to] : ranges)
        {
            if (!plan.edits.empty() && from <= plan.edits.back().offset + plan.edits.back().length)
            {
                TextEdit& last = plan.edits.back();
                last.length = std::max(last.offset + last.length, to) - last.offset;
                continue;
            }
            plan.edits.push_back({from, to - from, L""});
        }
        return plan;
    }

    // ---- sources ----

    EditPlan CMakeFileEditor::addSource(std::wstring_view target, std::wstring_view source, std::uint32_t declaredAt) const
    {
        EditPlan refusal;
        const std::optional<Declaration> decl = findDeclaration(target, declaredAt, refusal);
        const std::vector<std::size_t> calls = callsFor(L"target_sources", target);
        if (!decl && calls.empty())
        {
            return refusal;
        }
        const int level = decl ? parsed_.commands[decl->command].parent : -1;

        std::vector<Group> groups;
        std::vector<std::wstring> variables;
        bool literalInDeclaration = false;
        if (decl)
        {
            groups.push_back(decl->sources);
            for (std::size_t index : decl->sources.items)
            {
                const Argument& arg = parsed_.commands[decl->command].args[index];
                literalInDeclaration = literalInDeclaration || !arg.isDynamic();
                const std::wstring name = variableName(arg);
                if (!name.empty())
                {
                    variables.push_back(name);
                }
            }
        }
        std::optional<Group> privateSection;
        for (std::size_t call : calls)
        {
            for (const Group& g : groupsOf(call, true))
            {
                groups.push_back(g);
                if (g.keyword == L"PRIVATE" && parsed_.commands[call].parent == level)
                {
                    privateSection = g;
                }
            }
        }
        std::vector<std::size_t> sets;
        for (const std::wstring& name : variables)
        {
            for (std::size_t call : callsFor(L"set", name))
            {
                const std::vector<Group> values = groupsOf(call, false);
                bool plain = true;
                for (const Argument& arg : parsed_.commands[call].args)
                {
                    plain = plain && arg.value != L"CACHE" && arg.value != L"PARENT_SCOPE";
                }
                if (plain)
                {
                    sets.push_back(call);
                    groups.insert(groups.end(), values.begin(), values.end());
                }
            }
        }

        const std::wstring wanted = comparablePath(source);
        for (const Group& g : groups)
        {
            for (std::size_t index : g.items)
            {
                const Argument& arg = parsed_.commands[g.command].args[index];
                if (comparablePath(arg.value) == wanted)
                {
                    return unchanged(quote(source) + L" is already listed for " + quote(target), arg.line + 1);
                }
            }
        }

        if (decl && literalInDeclaration)
        {
            return changed(insertInto(decl->sources, source));
        }
        if (privateSection)
        {
            return changed(insertInto(*privateSection, source));
        }
        if (!variables.empty())
        {
            const std::uint32_t line = parsed_.commands[decl->command].line + 1;
            if (variables.size() > 1)
            {
                return refused(L"the sources of " + quote(target) + L" come from several variables", line);
            }
            if (sets.empty())
            {
                return refused(L"the sources of " + quote(target) + L" come from ${" + variables.front()
                                   + L"}, which isn't set with a plain set() in this file (file(GLOB)?)",
                               line);
            }
            if (sets.size() > 1)
            {
                return refused(L"${" + variables.front() + L"} is set more than once in this file", line);
            }
            const std::vector<Group> values = groupsOf(sets.front(), false);
            Group g = values.empty() ? Group{} : values.front();
            g.command = sets.front();
            return changed(insertInto(g, source));
        }
        if (decl)
        {
            return changed(insertInto(decl->sources, source));
        }
        return refused(L"target_sources for " + quote(target) + L" has no PRIVATE section", parsed_.commands[calls.front()].line + 1);
    }

    EditPlan CMakeFileEditor::removeSource(std::wstring_view target, std::wstring_view source, std::uint32_t declaredAt) const
    {
        EditPlan refusal;
        const std::optional<Declaration> decl = findDeclaration(target, declaredAt, refusal);
        const std::vector<std::size_t> calls = callsFor(L"target_sources", target);
        if (!decl && calls.empty())
        {
            return refusal;
        }
        std::vector<Group> groups;
        bool unresolved = false;
        if (decl)
        {
            groups.push_back(decl->sources);
            for (std::size_t index : decl->sources.items)
            {
                const Argument& arg = parsed_.commands[decl->command].args[index];
                const std::wstring name = variableName(arg);
                const std::vector<std::size_t> sets = name.empty() ? std::vector<std::size_t>() : callsFor(L"set", name);
                unresolved = unresolved || (arg.isDynamic() && sets.empty());
                for (std::size_t call : sets)
                {
                    const std::vector<Group> values = groupsOf(call, false);
                    groups.insert(groups.end(), values.begin(), values.end());
                }
            }
        }
        for (std::size_t call : calls)
        {
            const std::vector<Group> sections = groupsOf(call, true);
            groups.insert(groups.end(), sections.begin(), sections.end());
        }
        EditPlan plan = removeItems(groups, source, true);
        if (plan.status == EditStatus::Unchanged && unresolved)
        {
            return refused(quote(source) + L" isn't listed here literally; the sources of " + quote(target)
                               + L" also come from variables or generator expressions",
                           parsed_.commands[decl->command].line + 1);
        }
        return plan;
    }

    // ---- links ----

    EditPlan CMakeFileEditor::addLink(std::wstring_view target, std::wstring_view item, LinkScope scope, std::uint32_t declaredAt) const
    {
        EditPlan refusal;
        const std::optional<Declaration> decl = findDeclaration(target, declaredAt, refusal);
        const std::vector<std::size_t> calls = callsFor(L"target_link_libraries", target);
        if (!decl && calls.empty())
        {
            return refusal;
        }
        const int level = decl ? parsed_.commands[decl->command].parent : -1;

        bool plainSignature = false;
        std::optional<Group> into;
        for (std::size_t call : calls)
        {
            const bool sameLevel = parsed_.commands[call].parent == level;
            for (const Group& g : groupsOf(call, true))
            {
                plainSignature = plainSignature || !g.keywordArg;
                if (!sameLevel)
                {
                    continue;
                }
                for (std::size_t index : g.items)
                {
                    const Argument& arg = parsed_.commands[call].args[index];
                    if (arg.value == item)
                    {
                        return unchanged(quote(target) + L" already links " + quote(item), arg.line + 1);
                    }
                }
                if (g.keyword == scopeName(scope) || (!g.keywordArg && g.keyword.empty()))
                {
                    into = g;
                }
            }
        }
        // CMake rejects mixing the plain and keyword signatures for one target.
        if (into && (plainSignature == !into->keywordArg))
        {
            return changed(insertInto(*into, item));
        }

        const std::size_t after = lastCommandAbout(target, decl ? decl->command : calls.back(), level);
        std::wstring command = L"target_link_libraries(" + quoted(target);
        if (!plainSignature)
        {
            command += L" " + std::wstring(scopeName(scope));
        }
        command += L" " + quoted(item) + L")";
        return changed(insertCommandAfter(after, command));
    }

    std::size_t CMakeFileEditor::lastCommandAbout(std::wstring_view target, std::size_t from, int level) const
    {
        std::size_t last = from;
        for (std::size_t i = from + 1; i < parsed_.commands.size(); ++i)
        {
            const Command& c = parsed_.commands[i];
            const bool aboutTarget = !c.args.empty() && c.args[0].value == target
                                     && (lowered(c.name).rfind(L"target_", 0) == 0 || c.is(L"set_target_properties")
                                         || c.is(L"add_dependencies"));
            if (aboutTarget && c.parent == level)
            {
                last = i;
            }
        }
        return last;
    }

    EditPlan CMakeFileEditor::addCommandFor(std::wstring_view target, const std::wstring& command, std::uint32_t declaredAt) const
    {
        EditPlan refusal;
        const std::optional<Declaration> decl = findDeclaration(target, declaredAt, refusal);
        if (!decl)
        {
            return refusal;
        }
        return changed(insertCommandAfter(lastCommandAbout(target, decl->command, parsed_.commands[decl->command].parent), command));
    }

    std::vector<std::wstring> CMakeFileEditor::subdirectories() const
    {
        std::vector<std::wstring> out;
        for (const Command& c : parsed_.commands)
        {
            if (c.is(L"add_subdirectory") && !c.args.empty() && !c.args[0].isDynamic())
            {
                out.push_back(c.args[0].value);
            }
        }
        return out;
    }

    EditPlan CMakeFileEditor::addSubdirectory(std::wstring_view folder) const
    {
        if (!parsed_.ok())
        {
            return refused(L"the CMake file has an error: " + parsed_.errors.front().message, parsed_.errors.front().line + 1);
        }
        for (const Command& c : parsed_.commands)
        {
            if (c.is(L"add_subdirectory") && !c.args.empty() && comparablePath(c.args[0].value) == comparablePath(folder))
            {
                return unchanged(L"the CMake file adds the folder " + quote(folder) + L" already", c.line + 1);
            }
        }
        const std::wstring command = L"add_subdirectory(" + quoted(folder) + L")";
        std::optional<std::size_t> after;
        for (std::size_t i = 0; i < parsed_.commands.size(); ++i)
        {
            const Command& c = parsed_.commands[i];
            const bool about = c.is(L"add_subdirectory") || c.is(L"add_executable") || c.is(L"add_library") || c.is(L"add_custom_target")
                               || c.is(L"set_target_properties") || c.is(L"add_dependencies") || lowered(c.name).rfind(L"target_", 0) == 0;
            const std::vector<std::wstring> around = parsed_.enclosing(c);
            const bool definition = std::any_of(around.begin(), around.end(), [](const std::wstring& opener) {
                return opener == L"function" || opener == L"macro";
            });
            if (!about || definition)
            {
                continue;
            }
            // Out of every block it is in: past the end* of the outermost one.
            std::size_t at = i;
            int opener = c.parent;
            while (opener >= 0 && parsed_.commands[static_cast<std::size_t>(opener)].parent >= 0)
            {
                opener = parsed_.commands[static_cast<std::size_t>(opener)].parent;
            }
            if (opener >= 0)
            {
                for (at = i + 1; at < parsed_.commands.size(); ++at)
                {
                    const Command& end = parsed_.commands[at];
                    if (end.parent < 0 && end.closesBlock() && !end.is(L"else") && !end.is(L"elseif"))
                    {
                        break;
                    }
                }
                if (at == parsed_.commands.size())
                {
                    return refused(L"a block in the CMake file is never closed", c.line + 1);
                }
            }
            after = at;
        }
        if (after)
        {
            return changed(insertCommandAfter(*after, command));
        }
        const bool endsLine = text_.empty() || text_.back() == L'\n';
        return changed({text_.size(), 0, (endsLine ? std::wstring() : newline_) + command + newline_});
    }

    EditPlan CMakeFileEditor::removeLink(std::wstring_view target, std::wstring_view item, std::uint32_t declaredAt) const
    {
        EditPlan refusal;
        const std::optional<Declaration> decl = findDeclaration(target, declaredAt, refusal);
        const std::vector<std::size_t> calls = callsFor(L"target_link_libraries", target);
        if (!decl && calls.empty())
        {
            return refusal;
        }
        std::vector<Group> groups;
        for (std::size_t call : calls)
        {
            const std::vector<Group> sections = groupsOf(call, true);
            groups.insert(groups.end(), sections.begin(), sections.end());
        }
        return removeItems(groups, item, false);
    }

    // ---- project level ----

    namespace
    {
        std::wstring wide(const std::string& utf8)
        {
            return std::filesystem::u8path(utf8).wstring();
        }

        std::filesystem::path absoluteIn(const Model& model, const std::filesystem::path& p)
        {
            return (p.is_absolute() ? p : std::filesystem::u8path(model.sourceDir) / p).lexically_normal();
        }

        std::filesystem::path fileOf(const Model& model, const Location& at)
        {
            return absoluteIn(model, std::filesystem::u8path(at.file));
        }

        // For comparing paths: generic and case folded.
        std::wstring comparable(const std::filesystem::path& p)
        {
            return lowered(p.lexically_normal().generic_wstring());
        }

        // `source` as the file in `folder` should spell it.
        std::wstring relativeSpelling(const std::filesystem::path& source, const std::filesystem::path& folder)
        {
            const std::filesystem::path rel = std::filesystem::path(comparable(source)).lexically_relative(comparable(folder));
            if (rel.empty())
            {
                return source.generic_wstring();
            }
            // Keep the file's own case: take as many trailing parts of `source` as `rel` has after its "..".
            std::vector<std::filesystem::path> tail;
            std::size_t ups = 0;
            for (const std::filesystem::path& part : rel)
            {
                ups += part == ".." ? 1 : 0;
            }
            const std::size_t keep = static_cast<std::size_t>(std::distance(rel.begin(), rel.end())) - ups;
            std::filesystem::path out;
            for (std::size_t i = 0; i < ups; ++i)
            {
                out /= "..";
            }
            std::vector<std::filesystem::path> parts(source.begin(), source.end());
            for (std::size_t i = parts.size() - std::min(keep, parts.size()); i < parts.size(); ++i)
            {
                out /= parts[i];
            }
            return out.generic_wstring();
        }

        struct Located
        {
            const Target* target = nullptr;
            FileEditPlan failure;
        };

        Located locate(const Model& model, const std::string& name)
        {
            Located out;
            out.target = model.find(name);
            if (out.target == nullptr)
            {
                out.failure.plan = refused(L"the project has no target " + quote(wide(name)));
            }
            else if (!out.target->defined.valid())
            {
                out.failure.plan = refused(L"CMake didn't say where " + quote(wide(name)) + L" is declared");
                out.target = nullptr;
            }
            return out;
        }

        FileEditPlan inFile(const std::filesystem::path& file, const ReadText& read,
                            const std::function<EditPlan(const CMakeFileEditor&)>& plan)
        {
            FileEditPlan out;
            out.file = file;
            const std::optional<std::wstring> text = read(file);
            if (!text)
            {
                out.plan = refused(L"can't read " + file.wstring());
                return out;
            }
            out.plan = plan(CMakeFileEditor(*text));
            return out;
        }
    }

    std::optional<std::wstring> readCMakeFile(const std::filesystem::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
        {
            return std::nullopt;
        }
        std::ostringstream bytes;
        bytes << in.rdbuf();
        std::string s = bytes.str();
        if (s.size() >= 3 && s.compare(0, 3, "\xEF\xBB\xBF") == 0)
        {
            s.erase(0, 3);
        }
        try
        {
            return std::filesystem::u8path(s).wstring();
        }
        catch (const std::exception&)
        {
            return std::nullopt;
        }
    }

    FileEditPlan planAddSource(const Model& model, const std::string& target, const std::filesystem::path& source, const ReadText& read)
    {
        const Located t = locate(model, target);
        if (t.target == nullptr)
        {
            return t.failure;
        }
        const std::filesystem::path file = fileOf(model, t.target->defined);
        const std::wstring spelled = relativeSpelling(absoluteIn(model, source), file.parent_path());
        const std::uint32_t line = static_cast<std::uint32_t>(t.target->defined.line);
        return inFile(file, read, [&](const CMakeFileEditor& e) { return e.addSource(wide(target), spelled, line); });
    }

    FileEditPlan planRemoveSource(const Model& model, const std::string& target, const std::filesystem::path& source, const ReadText& read)
    {
        const Located t = locate(model, target);
        if (t.target == nullptr)
        {
            return t.failure;
        }
        const std::filesystem::path absolute = absoluteIn(model, source);
        Location at = t.target->defined;
        for (const SourceFile& s : t.target->sources)
        {
            if (s.via.empty() && s.defined.valid() && comparable(absoluteIn(model, std::filesystem::u8path(s.path))) == comparable(absolute))
            {
                at = s.defined;
                break;
            }
        }
        const std::filesystem::path file = fileOf(model, at);
        const bool declaringFile = comparable(file) == comparable(fileOf(model, t.target->defined));
        const std::uint32_t line = declaringFile ? static_cast<std::uint32_t>(t.target->defined.line) : 0;
        const std::wstring spelled = relativeSpelling(absolute, file.parent_path());
        return inFile(file, read, [&](const CMakeFileEditor& e) { return e.removeSource(wide(target), spelled, line); });
    }

    FileEditPlan planAddLink(const Model& model, const std::string& target, const std::string& item, LinkScope scope, const ReadText& read)
    {
        const Located t = locate(model, target);
        if (t.target == nullptr)
        {
            return t.failure;
        }
        const std::uint32_t line = static_cast<std::uint32_t>(t.target->defined.line);
        return inFile(fileOf(model, t.target->defined), read,
                      [&](const CMakeFileEditor& e) { return e.addLink(wide(target), wide(item), scope, line); });
    }

    FileEditPlan planRemoveLink(const Model& model, const std::string& target, const std::string& item, const ReadText& read)
    {
        const Located t = locate(model, target);
        if (t.target == nullptr)
        {
            return t.failure;
        }
        Location at = t.target->defined;
        for (const LinkItem& link : t.target->links)
        {
            if (link.name == item && link.defined.valid())
            {
                at = link.defined;
                break;
            }
        }
        const std::filesystem::path file = fileOf(model, at);
        const bool declaringFile = comparable(file) == comparable(fileOf(model, t.target->defined));
        const std::uint32_t line = declaringFile ? static_cast<std::uint32_t>(t.target->defined.line) : 0;
        return inFile(file, read, [&](const CMakeFileEditor& e) { return e.removeLink(wide(target), wide(item), line); });
    }
}
