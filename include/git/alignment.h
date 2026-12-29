// Two versions of a text side by side: which line became which, by what they say and not by where they are.
#pragma once

#include <git/changes.h>

#include <cstddef>
#include <string>
#include <vector>

namespace git {

struct AlignedLine {
    enum class Kind {
        Same,
        Reindented,   // only the spaces before it differ
        Modified,     // the old line became the new one
        Removed,
        Added
    };
    Kind kind = Kind::Same;
    std::size_t oldLine = 0;   // 0-based; Added: the line it is before
    std::size_t newLine = 0;   // Removed: the line it is before
    // Modified: one line can have become several, or several one, as when a { } is opened up. The others come next, as Added or
    // Removed.
    std::size_t oldCount = 1;
    std::size_t newCount = 1;
};

struct Alignment {
    std::vector<AlignedLine> lines;    // all, in order: each version's lines come once
    std::vector<LineChange> changes;   // the lines that aren't Same, for patchFor(). Blank lines among re-indented ones are in too
};

Alignment align(const std::wstring& before, const std::wstring& after);

// Characters before the first that isn't a space or a tab.
std::size_t indentOf(const std::wstring& line);

}  // namespace git
