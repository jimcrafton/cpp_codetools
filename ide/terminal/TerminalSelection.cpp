#include "TerminalSelection.h"

#include <cmath>
#include <string_view>

namespace codetools
{
    namespace
    {
        bool before(const TerminalPosition& a, const TerminalPosition& b)
        {
            return a.line != b.line ? a.line < b.line : a.column < b.column;
        }

        // Blanks, what ends a word, and the rest. Paths, options and URLs are one word: / \ : . - are not in the list.
        int kindOf(const TerminalCell& cell)
        {
            constexpr std::u32string_view kSeparators = U"()[]{}<>'\"`,;|\u2502\u2500";
            if (cell.width == TerminalCell::Width::Single && cell.character == U' ')
            {
                return 0;
            }
            return kSeparators.find(cell.character) != std::u32string_view::npos ? 1 : 2;
        }

        bool isTrail(const TerminalLine& line, std::size_t column)
        {
            return column < line.cells.size() && line.cells[column].width == TerminalCell::Width::Trail;
        }

        // The first and the last row of the line that was wrapped over `line`.
        std::size_t firstRow(const TerminalGrid& grid, std::size_t line)
        {
            while (line > 0 && grid.line(line - 1).wrapped)
            {
                --line;
            }
            return line;
        }

        std::size_t lastRow(const TerminalGrid& grid, std::size_t line)
        {
            while (grid.line(line).wrapped && line + 1 < grid.lineCount())
            {
                ++line;
            }
            return line;
        }
    }

    TerminalSelection::Range TerminalSelection::around(const TerminalGrid& grid, std::size_t line, float column) const
    {
        line = line < grid.lineCount() ? line : grid.lineCount() - 1;
        const float at = column > 0.0f ? column : 0.0f;
        const TerminalLine& row = grid.line(line);
        Range out;
        if (unit_ == Unit::Character)
        {
            std::size_t boundary = static_cast<std::size_t>(std::lround(at));
            boundary = boundary < grid.size().columns ? boundary : grid.size().columns;
            out = {{line, boundary}, {line, boundary}};
        }
        else if (unit_ == Unit::Line)
        {
            const std::size_t last = lastRow(grid, line);
            const std::size_t length = grid.line(last).cells.size();
            out = {{firstRow(grid, line), 0}, {last, length > grid.size().columns ? length : grid.size().columns}};
        }
        else
        {
            std::size_t cell = static_cast<std::size_t>(at);
            if (cell >= row.cells.size())
            {
                out = {{line, row.cells.size()}, {line, row.cells.size()}};   // past what the line has
            }
            else
            {
                cell -= isTrail(row, cell) ? 1 : 0;
                const int kind = kindOf(row.cells[cell]);
                TerminalPosition from{line, cell};
                TerminalPosition to{line, cell};
                for (;;)
                {
                    TerminalPosition next = from;
                    if (next.column == 0)
                    {
                        if (next.line == 0 || !grid.line(next.line - 1).wrapped || grid.line(next.line - 1).cells.empty())
                        {
                            break;
                        }
                        --next.line;
                        next.column = grid.line(next.line).cells.size();
                    }
                    --next.column;
                    if (!isTrail(grid.line(next.line), next.column) && kindOf(grid.line(next.line).cells[next.column]) != kind)
                    {
                        break;
                    }
                    from = next;
                }
                for (;;)
                {
                    const TerminalLine& current = grid.line(to.line);
                    if (to.column >= current.cells.size())
                    {
                        if (!current.wrapped || to.line + 1 >= grid.lineCount() || grid.line(to.line + 1).cells.empty() ||
                            kindOf(grid.line(to.line + 1).cells[0]) != kind)
                        {
                            break;
                        }
                        to = {to.line + 1, 0};
                    }
                    else if (!isTrail(current, to.column) && kindOf(current.cells[to.column]) != kind)
                    {
                        break;
                    }
                    ++to.column;
                }
                out = {from, to};
            }
        }
        out.from.line += grid.droppedLines();
        out.to.line += grid.droppedLines();
        return out;
    }

    void TerminalSelection::begin(const TerminalGrid& grid, std::size_t line, float column, Unit unit)
    {
        active_ = true;
        unit_ = unit;
        anchor_ = around(grid, line, column);
        head_ = anchor_;
    }

    void TerminalSelection::extend(const TerminalGrid& grid, std::size_t line, float column)
    {
        if (active_)
        {
            head_ = around(grid, line, column);
        }
    }

    void TerminalSelection::selectAll(const TerminalGrid& grid)
    {
        std::size_t last = grid.lineCount() - 1;
        while (last > 0 && grid.lineText(last).empty())   // not the empty screen below the prompt
        {
            --last;
        }
        begin(grid, 0, 0.0f, Unit::Character);
        extend(grid, last, static_cast<float>(grid.size().columns));
    }

    std::optional<TerminalSelection::Range> TerminalSelection::range(const TerminalGrid& grid) const
    {
        if (!active_)
        {
            return std::nullopt;
        }
        Range out{before(head_.from, anchor_.from) ? head_.from : anchor_.from, before(anchor_.to, head_.to) ? head_.to : anchor_.to};
        const std::size_t dropped = grid.droppedLines();
        if (out.to.line < dropped)
        {
            return std::nullopt;
        }
        out.from = out.from.line < dropped ? TerminalPosition{0, 0} : TerminalPosition{out.from.line - dropped, out.from.column};
        out.to.line -= dropped;
        if (out.to.line >= grid.lineCount() || !before(out.from, out.to))
        {
            return std::nullopt;
        }
        // Never half a wide character.
        out.from.column -= isTrail(grid.line(out.from.line), out.from.column) ? 1 : 0;
        out.to.column += isTrail(grid.line(out.to.line), out.to.column) ? 1 : 0;
        return out;
    }

    std::string TerminalSelection::text(const TerminalGrid& grid) const
    {
        const std::optional<Range> selected = range(grid);
        return selected ? grid.text(selected->from, selected->to) : std::string();
    }
}
