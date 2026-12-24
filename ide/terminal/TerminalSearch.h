// Finds text in a terminal's scrollback and screen. No views.
#pragma once

#include "TerminalGrid.h"

#include <cstddef>
#include <string>
#include <vector>

namespace codetools
{
    struct TerminalMatch
    {
        TerminalPosition from;   // lines count the dropped ones, so a match keeps its place while output comes
        TerminalPosition to;     // the column after its last character
    };

    // Every place `query` is, the newest (lowest) first, at most `limit`; none for an empty query. A wrapped line is
    // searched as one. Without matchCase, letters of either case are the same.
    std::vector<TerminalMatch> findInTerminal(const TerminalGrid& grid, const std::wstring& query, bool matchCase, std::size_t limit);
}
