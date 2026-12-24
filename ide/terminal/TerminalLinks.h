// Places in files that a terminal's output names: file(line), file(line,column), file:line and file:line:column, also in
// the middle of a line and over a wrap. (build/diagnostics.h reads whole compiler lines; here only the place matters.)
#pragma once

#include "TerminalGrid.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>

namespace codetools
{
    struct TerminalLink
    {
        TerminalPosition from;    // as TerminalGrid::line()
        TerminalPosition to;      // the column after its last character
        std::string file;         // as the finder answered
        std::size_t line = 0;     // from 1
        std::size_t column = 0;   // 0: not given
    };

    // The full path of the file that `path` names in the output; empty when there is none to open. `directory` is where the
    // shell was, if a prompt above says so.
    using TerminalFileFinder = std::function<std::string(const std::string& path, const std::string& directory)>;

    // The link at a cell. A path may have spaces in it, so the finder is asked about the longest one first.
    std::optional<TerminalLink> terminalLinkAt(const TerminalGrid& grid, TerminalPosition at, const TerminalFileFinder& find);

    // The directory in the last PowerShell or cmd prompt at or above a line ("PS C:\code> ", "C:\code>"); empty if none.
    std::string promptDirectory(const TerminalGrid& grid, std::size_t line);
}
