#include "TerminalGrid.h"

#include "Unicode.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace codetools
{
    namespace
    {
        // DEC special graphics, 0x5F to 0x7E.
        constexpr char32_t kLineDrawing[] = {
            0x00A0, 0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C,
            0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C, 0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7};

        std::size_t lesser(std::size_t a, std::size_t b)
        {
            return a < b ? a : b;
        }

        // How many cells are left without the plain blanks at the end.
        std::size_t usedCells(const TerminalLine& line)
        {
            std::size_t used = line.cells.size();
            while (used > 0 && line.cells[used - 1] == TerminalCell())
            {
                --used;
            }
            return used;
        }

        void setFlag(TerminalStyle& style, unsigned flags, bool on)
        {
            style.flags = static_cast<std::uint16_t>(on ? style.flags | flags : style.flags & ~flags);
        }

        // SGR 38 and 48 at parameter i, as 38;5;n, 38;2;r;g;b, 38:5:n or 38:2:[space]:r:g:b. Leaves i on its last parameter.
        void readColor(const VtSequence& sequence, std::size_t& i, TerminalColor* color)
        {
            const std::vector<VtParameter>& p = sequence.parameters;
            std::size_t first = i + 1;
            std::size_t end = p.size();
            const bool colons = first < p.size() && p[first].sub;
            if (colons)
            {
                end = first;
                while (end < p.size() && p[end].sub)
                {
                    ++end;
                }
            }
            const std::size_t kind = sequence.value(first);
            std::size_t values = kind == 5 ? 1 : kind == 2 ? 3 : 0;
            std::size_t at = first + 1;
            if (colons && kind == 2 && end - at > 3)
            {
                ++at;   // the colour space
            }
            const bool complete = values > 0 && at + values <= end;
            i = colons ? end - 1 : lesser(first + values, p.size() - 1);
            if (!complete || color == nullptr)
            {
                return;
            }
            for (std::size_t k = at; k < at + values; ++k)
            {
                if (p[k].value > 255)
                {
                    return;
                }
            }
            const auto byte = [&](std::size_t k) { return static_cast<std::uint8_t>(p[k].value); };
            *color = kind == 5 ? TerminalColor::indexed(byte(at)) : TerminalColor{TerminalColor::Kind::Rgb, byte(at), byte(at + 1), byte(at + 2)};
        }
    }

    TerminalGrid::TerminalGrid(TerminalSize size, std::size_t maxScrollback) : size_(size), maxScrollback_(maxScrollback)
    {
        if (size.columns == 0 || size.rows == 0)
        {
            throw std::runtime_error("TerminalGrid::TerminalGrid: a size without columns or rows");
        }
        reset();
    }

    void TerminalGrid::write(std::string_view bytes)
    {
        parser_.feed(bytes);
    }

    std::string TerminalGrid::takeReplies()
    {
        return std::exchange(replies_, std::string());
    }

    // ---- reading ----

    const TerminalLine& TerminalGrid::line(std::size_t i) const
    {
        if (i >= lineCount())
        {
            throw std::runtime_error("TerminalGrid::line: no such line");
        }
        return i < scrollback_.size() ? scrollback_[i] : screen().rows[i - scrollback_.size()];
    }

    std::string TerminalGrid::cellText(const TerminalCell& cell) const
    {
        std::string out;
        if (cell.width == TerminalCell::Width::Trail)
        {
            return out;
        }
        if (cell.character < kFirstCluster)
        {
            appendUtf8(out, cell.character);
            return out;
        }
        for (char32_t c : clusters_[cell.character - kFirstCluster])
        {
            appendUtf8(out, c);
        }
        return out;
    }

    std::string TerminalGrid::text(TerminalPosition from, TerminalPosition to) const
    {
        std::string out;
        for (std::size_t i = from.line; i <= to.line && i < lineCount(); ++i)
        {
            const TerminalLine& source = line(i);
            const std::size_t end = i == to.line ? lesser(to.column, source.cells.size()) : source.cells.size();
            std::string part;
            for (std::size_t c = i == from.line ? from.column : 0; c < end; ++c)
            {
                part += cellText(source.cells[c]);
            }
            const bool ends = i == to.line || !source.wrapped;
            if (ends)
            {
                part.erase(part.find_last_not_of(' ') + 1);
            }
            out += part;
            if (ends && i != to.line)
            {
                out += '\n';
            }
        }
        return out;
    }

    std::string TerminalGrid::lineText(std::size_t i) const
    {
        return text({i, 0}, {i, line(i).cells.size()});
    }

    // ---- writing characters ----

    TerminalCell TerminalGrid::blank() const
    {
        TerminalCell cell;
        cell.style.background = cursor_.style.background;
        return cell;
    }

    TerminalLine TerminalGrid::blankLine() const
    {
        TerminalLine line;
        line.cells.assign(size_.columns, blank());
        return line;
    }

    void TerminalGrid::print(char32_t character)
    {
        if (cursor_.lineDrawing[cursor_.charset] && character >= 0x5F && character <= 0x7E)
        {
            character = kLineDrawing[character - 0x5F];
        }
        std::size_t width = characterWidth(character);
        if (width == 0)
        {
            join(character);
            return;
        }
        width = lesser(width, size_.columns);
        if (autoWrap_ && (cursor_.wrapPending || cursor_.column + width > size_.columns))
        {
            row().wrapped = true;
            cursor_.column = 0;
            lineFeed();
        }
        cursor_.column = lesser(cursor_.column, size_.columns - width);
        if (insert_)
        {
            insertCells(width);
        }
        eraseCells(row(), cursor_.column, cursor_.column + width);
        TerminalCell& cell = row().cells[cursor_.column];
        cell.character = character;
        cell.style = cursor_.style;
        if (width == 2)
        {
            cell.width = TerminalCell::Width::Wide;
            TerminalCell& trail = row().cells[cursor_.column + 1];
            trail.style = cursor_.style;
            trail.width = TerminalCell::Width::Trail;
        }
        cursor_.column += width;
        cursor_.wrapPending = cursor_.column == size_.columns && autoWrap_;
        cursor_.column = lesser(cursor_.column, size_.columns - 1);
        lastPrinted_ = character;
    }

    void TerminalGrid::join(char32_t character)
    {
        std::size_t column = cursor_.column;
        if (!cursor_.wrapPending)
        {
            if (column == 0)
            {
                return;   // nothing before it
            }
            --column;
        }
        std::vector<TerminalCell>& cells = row().cells;
        if (cells[column].width == TerminalCell::Width::Trail)
        {
            --column;
        }
        TerminalCell& cell = cells[column];
        std::u32string joined = cell.character < kFirstCluster ? std::u32string(1, cell.character) : clusters_[cell.character - kFirstCluster];
        if (joined.size() == kMaxJoined)
        {
            return;
        }
        joined += character;
        auto found = clusterIndex_.find(joined);
        if (found == clusterIndex_.end())
        {
            if (clusters_.size() == kMaxClusters)
            {
                return;
            }
            found = clusterIndex_.emplace(joined, clusters_.size()).first;
            clusters_.push_back(joined);
        }
        cell.character = kFirstCluster + static_cast<char32_t>(found->second);
    }

    // Blanks [from, to), and the other half of a wide character cut at either end.
    void TerminalGrid::eraseCells(TerminalLine& line, std::size_t from, std::size_t to)
    {
        std::vector<TerminalCell>& cells = line.cells;
        to = lesser(to, cells.size());
        if (from >= to)
        {
            return;
        }
        if (cells[from].width == TerminalCell::Width::Trail)
        {
            cells[from - 1].character = U' ';
            cells[from - 1].width = TerminalCell::Width::Single;
        }
        if (to < cells.size() && cells[to].width == TerminalCell::Width::Trail)
        {
            cells[to].width = TerminalCell::Width::Single;
        }
        std::fill(cells.begin() + from, cells.begin() + to, blank());
        if (to == cells.size())
        {
            line.wrapped = false;
        }
    }

    void TerminalGrid::insertCells(std::size_t count)
    {
        std::vector<TerminalCell>& cells = row().cells;
        const std::size_t at = cursor_.column;
        count = lesser(count, cells.size() - at);
        eraseCells(row(), cells.size() - count, cells.size());
        if (cells[at].width == TerminalCell::Width::Trail)   // the cursor is inside a wide character
        {
            eraseCells(row(), at, at + 1);
        }
        std::rotate(cells.begin() + at, cells.end() - count, cells.end());
    }

    void TerminalGrid::deleteCells(std::size_t count)
    {
        std::vector<TerminalCell>& cells = row().cells;
        const std::size_t at = cursor_.column;
        count = lesser(count, cells.size() - at);
        eraseCells(row(), at, at + count);
        std::rotate(cells.begin() + at, cells.begin() + at + count, cells.end());
        row().wrapped = false;
    }

    void TerminalGrid::eraseInLine(std::size_t what)
    {
        const std::size_t from = what == 0 ? cursor_.column : 0;
        const std::size_t to = what == 1 ? cursor_.column + 1 : size_.columns;
        if (what <= 2)
        {
            eraseCells(row(), from, to);
        }
    }

    void TerminalGrid::eraseInDisplay(std::size_t what)
    {
        if (what == 3)
        {
            dropped_ += scrollback_.size();
            scrollback_.clear();
            return;
        }
        if (what > 3)
        {
            return;
        }
        const std::size_t from = what == 0 ? cursor_.row + 1 : 0;
        const std::size_t to = what == 1 ? cursor_.row : size_.rows;
        for (std::size_t r = from; r < to; ++r)
        {
            screen().rows[r] = blankLine();
        }
        if (what != 2)
        {
            eraseInLine(what);
        }
    }

    // ---- moving lines ----

    void TerminalGrid::keepLine(TerminalLine line)
    {
        if (!line.wrapped)
        {
            line.cells.resize(usedCells(line));
        }
        line.cells.shrink_to_fit();
        scrollback_.push_back(std::move(line));
        while (scrollback_.size() > maxScrollback_)
        {
            scrollback_.pop_front();
            ++dropped_;
        }
    }

    void TerminalGrid::scrollUp(std::size_t top, std::size_t count, bool keep)
    {
        std::vector<TerminalLine>& rows = screen().rows;
        count = lesser(count, bottom_ + 1 - top);
        for (std::size_t r = top; r < top + count; ++r)
        {
            if (keep && top == 0 && !onAlternate_)
            {
                keepLine(std::move(rows[r]));
            }
            rows[r] = blankLine();
        }
        std::rotate(rows.begin() + top, rows.begin() + top + count, rows.begin() + bottom_ + 1);
    }

    void TerminalGrid::scrollDown(std::size_t top, std::size_t count)
    {
        std::vector<TerminalLine>& rows = screen().rows;
        count = lesser(count, bottom_ + 1 - top);
        for (std::size_t r = bottom_ + 1 - count; r <= bottom_; ++r)
        {
            rows[r] = blankLine();
        }
        std::rotate(rows.begin() + top, rows.begin() + bottom_ + 1 - count, rows.begin() + bottom_ + 1);
    }

    void TerminalGrid::lineFeed()
    {
        cursor_.wrapPending = false;
        if (cursor_.row == bottom_)
        {
            scrollUp(top_, 1, true);
        }
        else if (cursor_.row + 1 < size_.rows)
        {
            ++cursor_.row;
        }
    }

    void TerminalGrid::reverseLineFeed()
    {
        cursor_.wrapPending = false;
        if (cursor_.row == top_)
        {
            scrollDown(top_, 1);
        }
        else if (cursor_.row > 0)
        {
            --cursor_.row;
        }
    }

    // ---- the cursor ----

    void TerminalGrid::moveTo(std::size_t row, std::size_t column)
    {
        cursor_.row = lesser(row, size_.rows - 1);
        cursor_.column = lesser(column, size_.columns - 1);
        cursor_.wrapPending = false;
    }

    void TerminalGrid::moveToAddressed(std::size_t row, std::size_t column)
    {
        moveTo(cursor_.origin ? lesser(top_ + row, bottom_) : row, column);
    }

    // Up and down stop at a margin when they start inside it.
    void TerminalGrid::moveRows(bool down, std::size_t count)
    {
        if (down)
        {
            const std::size_t limit = cursor_.row <= bottom_ ? bottom_ : size_.rows - 1;
            moveTo(lesser(cursor_.row + count, limit), cursor_.column);
            return;
        }
        const std::size_t limit = cursor_.row >= top_ ? top_ : 0;
        moveTo(cursor_.row - limit > count ? cursor_.row - count : limit, cursor_.column);
    }

    void TerminalGrid::tab(bool forward, std::size_t count)
    {
        std::size_t column = cursor_.column;
        for (count = lesser(count, size_.columns); count > 0; --count)
        {
            if (forward)
            {
                do
                {
                    ++column;
                } while (column < size_.columns && !tabs_[column]);
                column = lesser(column, size_.columns - 1);
                continue;
            }
            while (column > 0)
            {
                --column;
                if (tabs_[column])
                {
                    break;
                }
            }
        }
        moveTo(cursor_.row, column);
    }

    void TerminalGrid::resetTabs(std::size_t from)
    {
        tabs_.resize(size_.columns);
        for (std::size_t c = from; c < tabs_.size(); ++c)
        {
            tabs_[c] = c % kTabWidth == 0;
        }
    }

    void TerminalGrid::control(char code)
    {
        switch (code)
        {
        case '\b':
            moveTo(cursor_.row, cursor_.column > 0 ? cursor_.column - 1 : 0);
            break;
        case '\t':
            tab(true, 1);
            break;
        case '\n':
        case '\v':
        case '\f':
            lineFeed();
            break;
        case '\r':
            moveTo(cursor_.row, 0);
            break;
        case 0x0E:
            cursor_.charset = 1;
            break;
        case 0x0F:
            cursor_.charset = 0;
            break;
        default:
            break;
        }
    }

    // ---- sequences ----

    void TerminalGrid::csi(const VtSequence& s)
    {
        if (!s.intermediates.empty())
        {
            if (s.intermediates == "!" && s.final == 'p')
            {
                softReset();
            }
            else if (s.intermediates == " " && s.final == 'q' && s.value(0) <= 6)
            {
                using Shape = TerminalModes::CursorShape;
                const std::size_t shape = s.count();   // 1 and 2 block, 3 and 4 underline, 5 and 6 bar: odd ones blink
                modes_.cursorShape = shape <= 2 ? Shape::Block : shape <= 4 ? Shape::Underline : Shape::Bar;
                modes_.cursorBlinks = shape % 2 == 1;
            }
            return;
        }
        if (s.prefix != 0)
        {
            if (s.prefix == '?' && (s.final == 'h' || s.final == 'l'))
            {
                setMode(s, s.final == 'h');
            }
            return;
        }
        switch (s.final)
        {
        case '@':
            cursor_.wrapPending = false;
            insertCells(s.count());
            break;
        case 'A':
            moveRows(false, s.count());
            break;
        case 'B':
        case 'e':
            moveRows(true, s.count());
            break;
        case 'C':
        case 'a':
            moveTo(cursor_.row, cursor_.column + s.count());
            break;
        case 'D':
            moveTo(cursor_.row, cursor_.column - lesser(s.count(), cursor_.column));
            break;
        case 'E':
            moveRows(true, s.count());
            moveTo(cursor_.row, 0);
            break;
        case 'F':
            moveRows(false, s.count());
            moveTo(cursor_.row, 0);
            break;
        case 'G':
        case '`':
            moveTo(cursor_.row, s.count() - 1);
            break;
        case 'H':
        case 'f':
            moveToAddressed(s.count(0) - 1, s.count(1) - 1);
            break;
        case 'I':
            tab(true, s.count());
            break;
        case 'J':
            eraseInDisplay(s.value(0));
            break;
        case 'K':
            eraseInLine(s.value(0));
            break;
        case 'L':
        case 'M':
            if (cursor_.row >= top_ && cursor_.row <= bottom_)
            {
                if (s.final == 'L')
                {
                    scrollDown(cursor_.row, s.count());
                }
                else
                {
                    scrollUp(cursor_.row, s.count(), false);
                }
                moveTo(cursor_.row, 0);
            }
            break;
        case 'P':
            cursor_.wrapPending = false;
            deleteCells(s.count());
            break;
        case 'S':
            scrollUp(top_, s.count(), true);
            break;
        case 'T':
            scrollDown(top_, s.count());
            break;
        case 'X':
            cursor_.wrapPending = false;
            eraseCells(row(), cursor_.column, cursor_.column + s.count());
            break;
        case 'Z':
            tab(false, s.count());
            break;
        case 'b':
            if (lastPrinted_ != 0)
            {
                for (std::size_t n = lesser(s.count(), size_.columns * size_.rows); n > 0; --n)
                {
                    print(lastPrinted_);
                }
            }
            break;
        case 'c':
            if (s.value(0) == 0)
            {
                replies_ += "\x1b[?1;2c";   // a VT100 with advanced video, as xterm says it
            }
            break;
        case 'd':
            moveToAddressed(s.count() - 1, cursor_.column);
            break;
        case 'g':
            if (s.value(0) == 0)
            {
                tabs_[cursor_.column] = false;
            }
            else if (s.value(0) == 3)
            {
                tabs_.assign(size_.columns, false);
            }
            break;
        case 'h':
        case 'l':
            for (const VtParameter& p : s.parameters)
            {
                if (p.value == 4)
                {
                    insert_ = s.final == 'h';
                }
            }
            break;
        case 'm':
            setStyle(s);
            break;
        case 'n':
            if (s.value(0) == 5)
            {
                replies_ += "\x1b[0n";
            }
            else if (s.value(0) == 6)
            {
                const std::size_t from = cursor_.origin ? top_ : 0;
                replies_ += "\x1b[" + std::to_string(cursor_.row - from + 1) + ";" + std::to_string(cursor_.column + 1) + "R";
            }
            break;
        case 'r':
            setMargins(s);
            break;
        case 's':
            screen().saved = cursor_;
            break;
        case 'u':
            cursor_ = screen().saved;
            break;
        default:
            break;
        }
    }

    void TerminalGrid::escape(const std::string& intermediates, char final)
    {
        if (intermediates == "(" || intermediates == ")")
        {
            cursor_.lineDrawing[intermediates == ")" ? 1 : 0] = final == '0';
            return;
        }
        if (intermediates == "#" && final == '8')   // DECALN
        {
            TerminalCell cell;
            cell.character = U'E';
            for (TerminalLine& line : screen().rows)
            {
                line.cells.assign(size_.columns, cell);
                line.wrapped = false;
            }
            top_ = 0;
            bottom_ = size_.rows - 1;
            moveTo(0, 0);
            return;
        }
        if (!intermediates.empty())
        {
            return;
        }
        switch (final)
        {
        case '7':
            screen().saved = cursor_;
            break;
        case '8':
            cursor_ = screen().saved;
            break;
        case 'D':
            lineFeed();
            break;
        case 'E':
            moveTo(cursor_.row, 0);
            lineFeed();
            break;
        case 'H':
            tabs_[cursor_.column] = true;
            break;
        case 'M':
            reverseLineFeed();
            break;
        case 'c':
            reset();
            break;
        default:
            break;
        }
    }

    void TerminalGrid::osc(const std::string& text)
    {
        if (text.rfind("0;", 0) == 0 || text.rfind("2;", 0) == 0)
        {
            title_ = text.substr(2);
        }
    }

    void TerminalGrid::setMargins(const VtSequence& sequence)
    {
        const std::size_t top = sequence.count(0) - 1;
        const std::size_t last = sequence.value(1);
        const std::size_t bottom = (last == 0 ? size_.rows : lesser(last, size_.rows)) - 1;
        if (top < bottom)
        {
            top_ = top;
            bottom_ = bottom;
            moveToAddressed(0, 0);
        }
    }

    void TerminalGrid::setMode(const VtSequence& sequence, bool on)
    {
        for (const VtParameter& p : sequence.parameters)
        {
            switch (p.value)
            {
            case 1:
                modes_.applicationCursorKeys = on;
                break;
            case 6:
                cursor_.origin = on;
                moveToAddressed(0, 0);
                break;
            case 7:
                autoWrap_ = on;
                cursor_.wrapPending = false;
                break;
            case 12:
                modes_.cursorBlinks = on;
                break;
            case 25:
                modes_.cursorVisible = on;
                break;
            case 47:
            case 1047:
                switchScreen(on);
                break;
            case 1048:
                if (on)
                {
                    screen().saved = cursor_;
                }
                else
                {
                    cursor_ = screen().saved;
                }
                break;
            case 1049:
                if (on && !onAlternate_)
                {
                    main_.saved = cursor_;
                }
                if (on != onAlternate_)
                {
                    switchScreen(on);
                    if (!on)
                    {
                        cursor_ = main_.saved;
                    }
                }
                break;
            case 1004:
                modes_.focusEvents = on;
                break;
            case 2004:
                modes_.bracketedPaste = on;
                break;
            default:
                break;
            }
        }
    }

    void TerminalGrid::switchScreen(bool alternate)
    {
        if (alternate == onAlternate_)
        {
            return;
        }
        onAlternate_ = alternate;
        if (alternate)
        {
            alternate_.rows.assign(size_.rows, blankLine());
            alternate_.saved = Cursor();
        }
    }

    void TerminalGrid::setStyle(const VtSequence& sequence)
    {
        using Style = TerminalStyle;
        TerminalStyle& style = cursor_.style;
        if (sequence.parameters.empty())
        {
            style = TerminalStyle();
            return;
        }
        for (std::size_t i = 0; i < sequence.parameters.size(); ++i)
        {
            const std::size_t n = sequence.parameters[i].value;
            const bool hasSub = i + 1 < sequence.parameters.size() && sequence.parameters[i + 1].sub;
            switch (n)
            {
            case 0:
                style = TerminalStyle();
                break;
            case 1:
                setFlag(style, Style::Bold, true);
                break;
            case 2:
                setFlag(style, Style::Faint, true);
                break;
            case 3:
                setFlag(style, Style::Italic, true);
                break;
            case 4:
            {
                const std::size_t kind = hasSub ? sequence.parameters[i + 1].value : 1;   // 4:3 and on (curly, dotted) are plain here
                setFlag(style, Style::Underline | Style::DoubleUnderline, false);
                setFlag(style, kind == 2 ? Style::DoubleUnderline : Style::Underline, kind != 0);
                break;
            }
            case 5:
            case 6:
                setFlag(style, Style::Blink, true);
                break;
            case 7:
                setFlag(style, Style::Inverse, true);
                break;
            case 8:
                setFlag(style, Style::Hidden, true);
                break;
            case 9:
                setFlag(style, Style::Strike, true);
                break;
            case 21:
                setFlag(style, Style::Underline, false);
                setFlag(style, Style::DoubleUnderline, true);
                break;
            case 22:
                setFlag(style, Style::Bold | Style::Faint, false);
                break;
            case 23:
                setFlag(style, Style::Italic, false);
                break;
            case 24:
                setFlag(style, Style::Underline | Style::DoubleUnderline, false);
                break;
            case 25:
                setFlag(style, Style::Blink, false);
                break;
            case 27:
                setFlag(style, Style::Inverse, false);
                break;
            case 28:
                setFlag(style, Style::Hidden, false);
                break;
            case 29:
                setFlag(style, Style::Strike, false);
                break;
            case 38:
                readColor(sequence, i, &style.foreground);
                break;
            case 39:
                style.foreground = TerminalColor();
                break;
            case 48:
                readColor(sequence, i, &style.background);
                break;
            case 49:
                style.background = TerminalColor();
                break;
            case 53:
                setFlag(style, Style::Overline, true);
                break;
            case 55:
                setFlag(style, Style::Overline, false);
                break;
            case 58:   // the underline's own colour: read past, not kept
                readColor(sequence, i, nullptr);
                break;
            default:
                if (n >= 30 && n <= 37)
                {
                    style.foreground = TerminalColor::indexed(static_cast<std::uint8_t>(n - 30));
                }
                else if (n >= 40 && n <= 47)
                {
                    style.background = TerminalColor::indexed(static_cast<std::uint8_t>(n - 40));
                }
                else if (n >= 90 && n <= 97)
                {
                    style.foreground = TerminalColor::indexed(static_cast<std::uint8_t>(n - 90 + 8));
                }
                else if (n >= 100 && n <= 107)
                {
                    style.background = TerminalColor::indexed(static_cast<std::uint8_t>(n - 100 + 8));
                }
                break;
            }
            while (i + 1 < sequence.parameters.size() && sequence.parameters[i + 1].sub)
            {
                ++i;   // what belongs to this one has been read, or means nothing here
            }
        }
    }

    // ---- reset and resize ----

    void TerminalGrid::softReset()
    {
        cursor_.origin = false;
        cursor_.wrapPending = false;
        cursor_.lineDrawing[0] = cursor_.lineDrawing[1] = false;
        cursor_.charset = 0;
        cursor_.style = TerminalStyle();
        screen().saved = Cursor();
        top_ = 0;
        bottom_ = size_.rows - 1;
        insert_ = false;
        autoWrap_ = true;
        modes_ = TerminalModes();
    }

    // ESC c. The scrollback stays, as in xterm.
    void TerminalGrid::reset()
    {
        onAlternate_ = false;
        cursor_ = Cursor();
        softReset();
        main_.rows.assign(size_.rows, blankLine());
        alternate_.rows.assign(size_.rows, blankLine());
        alternate_.saved = Cursor();
        title_.clear();
        lastPrinted_ = 0;
        resetTabs(0);
    }

    void TerminalGrid::resize(TerminalSize size)
    {
        if (size.columns == 0 || size.rows == 0)
        {
            throw std::runtime_error("TerminalGrid::resize: a size without columns or rows");
        }
        if (size.columns == size_.columns && size.rows == size_.rows)
        {
            return;
        }
        Cursor& onMain = onAlternate_ ? main_.saved : cursor_;
        rewrap(size, onMain.row, onMain.column);

        // The alternate screen is its program's to draw again: cut or filled.
        const std::size_t oldColumns = size_.columns;
        size_ = size;
        for (TerminalLine& line : alternate_.rows)
        {
            if (size.columns < line.cells.size() && line.cells[size.columns].width == TerminalCell::Width::Trail)
            {
                line.cells[size.columns - 1] = TerminalCell();
            }
            line.cells.resize(size.columns);
            line.wrapped = false;
        }
        TerminalLine empty;
        empty.cells.resize(size.columns);
        alternate_.rows.resize(size.rows, empty);

        top_ = 0;
        bottom_ = size.rows - 1;
        resetTabs(lesser(oldColumns, size.columns));
        for (Cursor* cursor : {&cursor_, &main_.saved, &alternate_.saved})
        {
            cursor->row = lesser(cursor->row, size.rows - 1);
            cursor->column = lesser(cursor->column, size.columns - 1);
            cursor->wrapPending = false;
        }
    }

    // The main screen's lines, each put together from the rows it was wrapped over and cut again at the new width. What
    // no longer fits leaves at the top, to the scrollback.
    void TerminalGrid::rewrap(TerminalSize size, std::size_t& cursorRow, std::size_t& cursorColumn)
    {
        std::vector<TerminalLine>& rows = main_.rows;
        std::size_t used = rows.size();
        while (used > cursorRow + 1 && usedCells(rows[used - 1]) == 0)
        {
            --used;
        }
        std::vector<TerminalLine> out;
        std::size_t newRow = 0;
        std::size_t newColumn = 0;
        for (std::size_t r = 0; r < used;)
        {
            std::vector<TerminalCell> whole;
            std::size_t cursorAt = 0;
            bool hasCursor = false;
            bool more = true;
            while (more && r < used)
            {
                const TerminalLine& part = rows[r];
                more = part.wrapped;
                const std::size_t length = more ? part.cells.size() : usedCells(part);
                if (r == cursorRow)
                {
                    hasCursor = true;
                    cursorAt = whole.size() + cursorColumn;
                }
                whole.insert(whole.end(), part.cells.begin(), part.cells.begin() + length);
                ++r;
            }
            if (hasCursor && whole.size() < cursorAt)
            {
                whole.resize(cursorAt);
            }
            std::size_t at = 0;
            do
            {
                std::size_t end = lesser(at + size.columns, whole.size());
                if (end < whole.size() && end > at + 1 && whole[end].width == TerminalCell::Width::Trail)
                {
                    --end;   // a wide character does not fit in the last column
                }
                if (hasCursor && cursorAt >= at && (cursorAt < end || end == whole.size()))
                {
                    newRow = out.size();
                    newColumn = cursorAt - at;
                }
                TerminalLine line;
                line.cells.assign(whole.begin() + at, whole.begin() + end);
                line.cells.resize(size.columns);
                line.wrapped = end < whole.size();
                out.push_back(std::move(line));
                at = end;
            } while (at < whole.size());
        }
        std::size_t excess = out.size() > size.rows ? out.size() - size.rows : 0;
        excess = lesser(excess, newRow);   // the cursor's row stays, whatever is below it
        for (std::size_t r = 0; r < excess; ++r)
        {
            keepLine(std::move(out[r]));
        }
        out.erase(out.begin(), out.begin() + excess);
        TerminalLine empty;
        empty.cells.resize(size.columns);
        out.resize(size.rows, empty);
        rows = std::move(out);
        cursorRow = newRow - excess;
        cursorColumn = newColumn;
    }
}
