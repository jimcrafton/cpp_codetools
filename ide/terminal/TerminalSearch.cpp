#include "TerminalSearch.h"

#include <newui/utils.h>

#include <windows.h>

#include <algorithm>

namespace codetools
{
    namespace
    {
        // A line as it was before it was wrapped, and the cell each of its UTF-16 units is in.
        struct Joined
        {
            std::wstring text;
            std::vector<TerminalPosition> cells;
        };

        void append(Joined& out, const TerminalGrid& grid, std::size_t line)
        {
            const TerminalLine& row = grid.line(line);
            for (std::size_t c = 0; c < row.cells.size(); ++c)
            {
                const TerminalCell& cell = row.cells[c];
                if (cell.width == TerminalCell::Width::Trail)
                {
                    continue;
                }
                if (cell.character < 0xD800)
                {
                    out.text += static_cast<wchar_t>(cell.character);   // nearly all of them
                }
                else
                {
                    out.text += newui::utf8ToWide(grid.cellText(cell));
                }
                out.cells.resize(out.text.size(), TerminalPosition{line, c});
            }
        }

        void fold(std::wstring& text)
        {
            ::CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));   // every alphabet's; towlower only knows ASCII here
        }
    }

    std::vector<TerminalMatch> findInTerminal(const TerminalGrid& grid, const std::wstring& query, bool matchCase, std::size_t limit)
    {
        std::vector<TerminalMatch> out;
        if (query.empty())
        {
            return out;
        }
        std::wstring wanted = query;
        if (!matchCase)
        {
            fold(wanted);
        }
        const std::size_t dropped = grid.droppedLines();
        Joined joined;
        for (std::size_t end = grid.lineCount(); end > 0 && out.size() < limit;)
        {
            std::size_t first = end - 1;
            while (first > 0 && grid.line(first - 1).wrapped)
            {
                --first;
            }
            joined.text.clear();
            joined.cells.clear();
            for (std::size_t line = first; line < end; ++line)
            {
                append(joined, grid, line);
            }
            end = first;
            if (!matchCase)
            {
                fold(joined.text);
            }
            const std::size_t before = out.size();
            for (std::size_t at = joined.text.find(wanted); at != std::wstring::npos; at = joined.text.find(wanted, at + wanted.size()))
            {
                TerminalMatch match{joined.cells[at], joined.cells[at + wanted.size() - 1]};
                const std::vector<TerminalCell>& cells = grid.line(match.to.line).cells;
                ++match.to.column;
                if (match.to.column < cells.size() && cells[match.to.column].width == TerminalCell::Width::Trail)
                {
                    ++match.to.column;
                }
                match.from.line += dropped;
                match.to.line += dropped;
                out.push_back(match);
            }
            std::reverse(out.begin() + static_cast<std::ptrdiff_t>(before), out.end());
        }
        if (out.size() > limit)
        {
            out.resize(limit);
        }
        return out;
    }
}
