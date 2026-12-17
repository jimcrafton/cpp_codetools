// A line diff of two texts (Myers), shaped for showing: changed lines with a few unchanged ones around them, the
// rest folded into gaps. Line ends are ignored ("\r\n" and "\n" lines compare equal).
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace claudepanel {

class TextDiff {
public:
    static constexpr std::size_t kContextLines = 3;
    // Past this many changed lines the middle is shown as all removed then all added (bounded time and memory).
    static constexpr std::size_t kMaxEditDistance = 2000;

    struct Line {
        enum class Kind { Same, Added, Removed, Gap };
        Kind kind = Kind::Same;
        std::wstring text;          // Gap: empty
        std::size_t oldLine = 0;    // 1-based; Added: the old line it comes before. Gap: the first line after it
        std::size_t newLine = 0;    // 1-based; Removed: the new line it comes before. Gap: as oldLine
        std::size_t skipped = 0;    // Gap: how many unchanged lines it stands for
    };

    // Every line, in order.
    static std::vector<Line> diff(const std::wstring& before, const std::wstring& after);
    // Only the changes, with `context` unchanged lines on each side; the other unchanged runs become one Gap each.
    static std::vector<Line> hunks(const std::wstring& before, const std::wstring& after, std::size_t context = kContextLines);

    static std::size_t count(const std::vector<Line>& lines, Line::Kind kind);
    // The first changed line, in the new text (1-based), or 0 when nothing changed.
    static std::size_t firstChange(const std::vector<Line>& lines);

    static std::vector<std::wstring> splitLines(const std::wstring& text);
};

}  // namespace claudepanel
