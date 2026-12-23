#include "TerminalLinks.h"

#include <string_view>
#include <vector>

namespace codetools
{
    namespace
    {
        constexpr std::size_t kMaxPath = 260;         // bytes looked at before a place
        constexpr std::size_t kMaxPlace = 40;         // "(line,column,line,column)"
        constexpr std::size_t kMaxTries = 24;         // files asked about for one place
        constexpr std::size_t kMaxDigits = 7;
        constexpr std::size_t kMaxRows = 10;          // of a wrapped line, each way
        constexpr std::size_t kMaxPromptRows = 2000;  // searched for a prompt

        bool isDigit(char c)
        {
            return c >= '0' && c <= '9';
        }

        bool isLetter(char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        }

        bool isSlash(char c)
        {
            return c == '\\' || c == '/';
        }

        bool notInNames(char c)
        {
            return static_cast<unsigned char>(c) < 0x20 || std::string_view("<>\"|?*").find(c) != std::string_view::npos;
        }

        // Reads a number at `at` and moves past it; 0 when there is none, or a longer one than any file has lines.
        std::size_t number(std::string_view text, std::size_t& at)
        {
            std::size_t value = 0;
            const std::size_t start = at;
            while (at < text.size() && isDigit(text[at]))
            {
                value = at - start < kMaxDigits ? value * 10 + static_cast<std::size_t>(text[at] - '0') : 0;
                ++at;
            }
            return at - start <= kMaxDigits ? value : 0;
        }

        struct Place
        {
            std::size_t end = 0;
            std::size_t line = 0;
            std::size_t column = 0;
        };

        // "(12)", "(12,3)", "(12,3,12,9)", "(12,3-9)", ":12" or ":12:3" at `at`.
        std::optional<Place> placeAt(std::string_view text, std::size_t at)
        {
            if (at >= text.size() || (text[at] != '(' && text[at] != ':'))
            {
                return std::nullopt;
            }
            const char separator = text[at] == '(' ? ',' : ':';
            Place out;
            out.end = at + 1;
            out.line = number(text, out.end);
            if (out.line == 0)
            {
                return std::nullopt;
            }
            if (out.end + 1 < text.size() && text[out.end] == separator && isDigit(text[out.end + 1]))
            {
                ++out.end;
                out.column = number(text, out.end);
            }
            if (separator == ':')
            {
                const bool runsOn = out.end < text.size() && (isLetter(text[out.end]) || text[out.end] == '_');
                return runsOn ? std::nullopt : std::optional<Place>(out);
            }
            while (out.end < text.size() && (isDigit(text[out.end]) || text[out.end] == ',' || text[out.end] == '-'))
            {
                ++out.end;
            }
            if (out.end >= text.size() || text[out.end] != ')')
            {
                return std::nullopt;
            }
            ++out.end;
            return out;
        }

        // How far back a path that ends at `end` can begin: to a character no name has, or its drive letter.
        std::size_t earliestStart(std::string_view text, std::size_t end)
        {
            std::size_t start = end;
            while (start > 0 && end - start < kMaxPath && !notInNames(text[start - 1]))
            {
                if (text[start - 1] == ':')
                {
                    const bool drive = start >= 2 && start < end && isSlash(text[start]) && isLetter(text[start - 2]) &&
                                       (start == 2 || !(isLetter(text[start - 3]) || isDigit(text[start - 3])));
                    return drive ? start - 2 : start;
                }
                --start;
            }
            return start;
        }

        // Where in it a path may begin: at its start, and after what often stands before one.
        std::vector<std::size_t> starts(std::string_view text, std::size_t from, std::size_t end)
        {
            std::vector<std::size_t> out;
            for (std::size_t i = from; i < end && out.size() < kMaxTries; ++i)
            {
                const bool after = i == from || std::string_view(" ([{'`=,").find(text[i - 1]) != std::string_view::npos;
                if (after && text[i] != ' ')
                {
                    out.push_back(i);
                }
            }
            return out;
        }

        // A line as it was before it was wrapped, and the cell each of its bytes is in.
        struct Joined
        {
            std::string text;
            std::vector<TerminalPosition> cells;
        };

        Joined join(const TerminalGrid& grid, std::size_t line)
        {
            std::size_t first = line;
            while (first > 0 && line - first < kMaxRows && grid.line(first - 1).wrapped)
            {
                --first;
            }
            Joined out;
            for (std::size_t i = first; i < grid.lineCount() && i <= line + kMaxRows; ++i)
            {
                const TerminalLine& row = grid.line(i);
                for (std::size_t c = 0; c < row.cells.size(); ++c)
                {
                    if (row.cells[c].width != TerminalCell::Width::Trail)
                    {
                        out.text += grid.cellText(row.cells[c]);
                        out.cells.resize(out.text.size(), TerminalPosition{i, c});
                    }
                }
                if (!row.wrapped)
                {
                    break;
                }
            }
            return out;
        }
    }

    std::string promptDirectory(const TerminalGrid& grid, std::size_t line)
    {
        for (std::size_t n = 0; n < kMaxPromptRows && n <= line; ++n)
        {
            const std::size_t i = line - n;
            if (i >= grid.lineCount() || (i > 0 && grid.line(i - 1).wrapped))
            {
                continue;
            }
            const TerminalLine& row = grid.line(i);
            const std::size_t drive = row.cells.size() > 3 && row.cells[0].character == U'P' && row.cells[1].character == U'S' &&
                                      row.cells[2].character == U' ' ? 3 : 0;
            if (row.cells.size() < drive + 3 || row.cells[drive + 1].character != U':' || row.cells[drive + 2].character != U'\\')
            {
                continue;   // most lines: no text is built for them
            }
            const std::string text = join(grid, i).text;
            const std::size_t end = text.find('>');
            if (end == std::string::npos || !isLetter(text[drive]))
            {
                continue;
            }
            const std::string directory = text.substr(drive, end - drive);
            if (directory.find_first_of("<\"|?*") == std::string::npos && directory.find(':', 2) == std::string::npos)
            {
                return directory;
            }
        }
        return {};
    }

    std::optional<TerminalLink> terminalLinkAt(const TerminalGrid& grid, TerminalPosition at, const TerminalFileFinder& find)
    {
        if (at.line >= grid.lineCount() || at.column >= grid.line(at.line).cells.size())
        {
            return std::nullopt;
        }
        if (grid.line(at.line).cells[at.column].width == TerminalCell::Width::Trail && at.column > 0)
        {
            --at.column;
        }
        const Joined joined = join(grid, at.line);
        const std::string_view text = joined.text;
        std::size_t offset = 0;
        while (offset < text.size() && (joined.cells[offset].line != at.line || joined.cells[offset].column != at.column))
        {
            ++offset;
        }
        if (offset == text.size() || text[offset] == '\0')
        {
            return std::nullopt;
        }
        std::optional<std::string> directory;   // looked for once, and only if something could be a link
        for (std::size_t p = offset > kMaxPlace ? offset - kMaxPlace : 1; p < text.size() && p <= offset + kMaxPath; ++p)
        {
            const std::optional<Place> place = placeAt(text, p);
            if (!place || offset >= place->end || p == 0 || text[p - 1] == ' ')
            {
                continue;
            }
            for (const std::size_t start : starts(text, earliestStart(text, p), p))
            {
                if (start > offset)
                {
                    break;
                }
                if (!directory)
                {
                    directory = promptDirectory(grid, at.line);
                }
                std::string file = find(std::string(text.substr(start, p - start)), *directory);
                if (file.empty())
                {
                    continue;
                }
                TerminalLink link;
                link.from = joined.cells[start];
                link.to = joined.cells[place->end - 1];
                ++link.to.column;
                link.file = std::move(file);
                link.line = place->line;
                link.column = place->column;
                return link;
            }
        }
        return std::nullopt;
    }
}
