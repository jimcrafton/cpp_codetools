// What is selected in a terminal: by characters, words or whole lines, as the mouse was pressed once, twice or three times.
// Lines are remembered by their number since the shell started, so a selection stays on its text while more output comes.
// No views; the grid it is used with is always the same one until clear().
#pragma once

#include "TerminalGrid.h"

#include <cstddef>
#include <optional>
#include <string>

namespace codetools
{
    class TerminalSelection
    {
    public:
        enum class Unit { Character, Word, Line };
        struct Range
        {
            TerminalPosition from;   // as TerminalGrid::line()
            TerminalPosition to;     // the column after the last one selected
        };

        // Where the pointer is: a line as TerminalGrid::line(), and columns with a fraction (2.7: well into the third).
        void begin(const TerminalGrid& grid, std::size_t line, float column, Unit unit);
        void extend(const TerminalGrid& grid, std::size_t line, float column);
        void selectAll(const TerminalGrid& grid);
        void clear() { active_ = false; }
        bool started() const { return active_; }

        // nullopt when nothing is selected, or all of it has left the scrollback.
        std::optional<Range> range(const TerminalGrid& grid) const;
        // The selected text: a wrapped line is one line, and lines end with \n.
        std::string text(const TerminalGrid& grid) const;

    private:
        Range around(const TerminalGrid& grid, std::size_t line, float column) const;   // the character's place, word or line there

        bool active_ = false;
        Unit unit_ = Unit::Character;
        Range anchor_;   // where it began, and where it is now; lines count the dropped ones
        Range head_;
    };
}
