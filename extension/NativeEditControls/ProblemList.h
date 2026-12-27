#pragma once

#include <newui/piecetree.h>
#include <newui/textstyle.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // One line of the C++ editor that has a problem (a squiggled error or warning) - what the status
    // bar's "1 of N problems" steps through and the minimap shows a tick for. Plain data and plain
    // functions, so it needs no UI to test.
    struct Problem
    {
        std::size_t start = 0;    // offset of the first problem range on its line
        std::size_t line = 0;     // 0-based
        std::size_t column = 0;   // 0-based, in UTF-16 units, of `start` within its line
        bool isError = true;      // false: a warning only
        std::string message;      // clang's, if the range carries one (a lexer-level problem has none)
    };

    // A problem a tool reported by line: what a build prints.
    struct BuildProblem
    {
        std::size_t line = 0;     // 1-based
        std::size_t column = 0;   // 1-based; 0 when the tool named none
        bool isError = true;
        std::string message;
    };
    // The styled ranges that mark them in text: the word at the column, or the line without its indentation. A problem on a
    // line the text does not have is left out.
    std::vector<newui::text::TextStyleRange> buildProblemRanges(const std::vector<BuildProblem>& problems, const newui::text::PieceTree& text);
    // The messages of the problem ranges at offset, errors first, one per line; "" when there are none.
    std::string problemMessagesAt(const std::vector<const std::vector<newui::text::TextStyleRange>*>& layers, std::size_t offset);

    // How long ago the user typed.
    enum class TypingPhase
    {
        Idle,      // not typing: the caret left the line, or the file was saved
        Typing,
        Settled,   // paused for the diagnostics delay
        Paused     // paused for long enough to want to know
    };
    // What to show of `found` (a layer's ranges for `text`, other styles included) while the user types at `caret`; `shown`
    // is what the layer shows now. A problem already shown stays and one that is gone goes at once. A new one waits: on the
    // caret's line until the pause (then quietly, see kQuietProblemStyleName), elsewhere until typing settles and the
    // caret's line has none waiting, since it may only follow from the unfinished line.
    std::vector<newui::text::TextStyleRange> problemsWhileTyping(const std::vector<newui::text::TextStyleRange>& found,
        const std::vector<newui::text::TextStyleRange>& shown, const newui::text::PieceTree& text, std::size_t caret, TypingPhase phase);

    // The problems among ranges (the styled ranges of a text control), one per line, in line order. A
    // line with both an error and a warning is an error. Ranges of any other style are ignored.
    std::vector<Problem> collectProblems(const std::vector<newui::text::TextStyleRange>& ranges,
                                         const newui::text::PieceTree& text);
    // The same over several lists, as if one after another (a control's style layers), without copying them.
    std::vector<Problem> collectLayerProblems(const std::vector<const std::vector<newui::text::TextStyleRange>*>& layers,
                                              const newui::text::PieceTree& text);

    // The problem whose line is caretLine (0-based), if the caret is on one.
    std::optional<std::size_t> problemOnLine(const std::vector<Problem>& problems, std::size_t caretLine);
    // The first problem on a line after caretLine, wrapping around to the first; none if there are none.
    std::optional<std::size_t> nextProblem(const std::vector<Problem>& problems, std::size_t caretLine);
    // The last problem on a line before caretLine, wrapping around to the last; none if there are none.
    std::optional<std::size_t> previousProblem(const std::vector<Problem>& problems, std::size_t caretLine);

    // "" (no problems), "1 problem" / "3 problems", or "2 of 3 problems" when the caret is on one.
    std::string problemSummary(std::size_t count, std::optional<std::size_t> current);
}
