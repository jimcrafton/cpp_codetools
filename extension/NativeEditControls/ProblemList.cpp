#include "ProblemList.h"
#include "HighlightController.h"

#include <algorithm>
#include <cwctype>
#include <map>

namespace CodeToolsVsix
{
    namespace
    {
        // Offsets at which each line starts (LF, CRLF and a lone CR all end a line, as FindEngine counts them).
        std::vector<std::size_t> lineStarts(const std::wstring& text)
        {
            std::vector<std::size_t> starts{ 0 };
            for (std::size_t i = 0; i < text.size(); ++i) {
                if (text[i] == L'\n') {
                    starts.push_back(i + 1);
                } else if (text[i] == L'\r') {
                    if (i + 1 < text.size() && text[i + 1] == L'\n') {
                        ++i;
                    }
                    starts.push_back(i + 1);
                }
            }
            return starts;
        }

        std::size_t lineOf(const std::vector<std::size_t>& starts, std::size_t offset)
        {
            return static_cast<std::size_t>(std::upper_bound(starts.begin(), starts.end(), offset) - starts.begin()) - 1;
        }

        bool isError(const newui::text::TextStyleRange& range)
        {
            return range.style == kProblemStyleName || range.style == kQuietProblemStyleName;
        }

        bool isWarning(const newui::text::TextStyleRange& range)
        {
            return range.style == kWarningStyleName || range.style == kQuietWarningStyleName;
        }
    }

    std::vector<newui::text::TextStyleRange> problemsWhileTyping(const std::vector<newui::text::TextStyleRange>& found,
        const std::vector<newui::text::TextStyleRange>& shown, const std::wstring& text, std::size_t caret, TypingPhase phase)
    {
        if (phase == TypingPhase::Idle) {
            return found;
        }
        const std::vector<std::size_t> starts = lineStarts(text);
        const std::size_t typed = lineOf(starts, caret);
        // The one like it on show, on the same line (the control moved it along with the edits).
        const auto before = [&](const newui::text::TextStyleRange& range) -> const newui::text::TextStyleRange* {
            for (const newui::text::TextStyleRange& other : shown) {
                if ((isError(other) || isWarning(other)) && isError(other) == isError(range) && other.annotation == range.annotation &&
                    lineOf(starts, other.start) == lineOf(starts, range.start)) {
                    return &other;
                }
            }
            return nullptr;
        };
        bool waiting = false;
        for (const newui::text::TextStyleRange& range : found) {
            waiting = waiting || ((isError(range) || isWarning(range)) && lineOf(starts, range.start) == typed && before(range) == nullptr);
        }
        std::vector<newui::text::TextStyleRange> out;
        out.reserve(found.size());
        for (const newui::text::TextStyleRange& range : found) {
            if (!isError(range) && !isWarning(range)) {
                out.push_back(range);
                continue;
            }
            const newui::text::TextStyleRange* was = before(range);
            if (lineOf(starts, range.start) != typed) {
                if (was != nullptr || phase == TypingPhase::Paused || (phase == TypingPhase::Settled && !waiting)) {
                    out.push_back(range);
                }
            } else if (was != nullptr) {
                out.push_back(range);
                out.back().style = was->style;
            } else if (phase == TypingPhase::Paused) {
                out.push_back(range);
                out.back().style = isError(range) ? kQuietProblemStyleName : kQuietWarningStyleName;
            }
        }
        return out;
    }

    std::vector<Problem> collectProblems(const std::vector<newui::text::TextStyleRange>& ranges,
                                         const std::wstring& text)
    {
        return collectLayerProblems({ &ranges }, text);
    }

    std::vector<Problem> collectLayerProblems(const std::vector<const std::vector<newui::text::TextStyleRange>*>& layers,
                                              const std::wstring& text)
    {
        const std::vector<std::size_t> starts = lineStarts(text);

        // One problem per line; the map keeps them in line order.
        std::map<std::size_t, Problem> byLine;
        for (const std::vector<newui::text::TextStyleRange>* layer : layers)
        for (const newui::text::TextStyleRange& range : *layer) {
            const bool error = isError(range);
            if (!error && !isWarning(range)) {
                continue;
            }
            const std::size_t start = range.start < text.size() ? range.start : text.size();
            const std::size_t line = lineOf(starts, start);

            auto found = byLine.find(line);
            if (found == byLine.end()) {
                Problem problem;
                problem.start = start;
                problem.line = line;
                problem.column = start - starts[line];
                problem.isError = error;
                problem.message = range.annotation;
                byLine.emplace(line, std::move(problem));
            } else if (error && !found->second.isError) {
                // A warning was there first; the error is what this line is now.
                found->second.isError = true;
                found->second.start = start;
                found->second.column = start - starts[line];
                found->second.message = range.annotation;
            } else if (found->second.message.empty() && !range.annotation.empty() && error == found->second.isError) {
                found->second.message = range.annotation;
            }
        }

        std::vector<Problem> problems;
        problems.reserve(byLine.size());
        for (auto& entry : byLine) {
            problems.push_back(std::move(entry.second));
        }
        return problems;
    }

    std::vector<newui::text::TextStyleRange> buildProblemRanges(const std::vector<BuildProblem>& problems, const std::wstring& text)
    {
        const std::vector<std::size_t> starts = lineStarts(text);
        const auto wordCharacter = [](wchar_t c) { return std::iswalnum(c) != 0 || c == L'_'; };
        std::vector<newui::text::TextStyleRange> ranges;
        for (const BuildProblem& problem : problems) {
            if (problem.line == 0 || problem.line > starts.size()) {
                continue;
            }
            std::size_t start = starts[problem.line - 1];
            std::size_t end = problem.line < starts.size() ? starts[problem.line] : text.size();
            while (end > start && std::iswspace(text[end - 1]) != 0) {
                --end;
            }
            while (start < end && std::iswspace(text[start]) != 0) {
                ++start;
            }
            const std::size_t at = problem.column > 0 ? starts[problem.line - 1] + problem.column - 1 : start;
            if (problem.column > 0 && at >= start && at < end) {
                start = at;
                std::size_t wordEnd = at;
                while (wordEnd < end && wordCharacter(text[wordEnd])) {
                    ++wordEnd;
                }
                end = wordEnd > at ? wordEnd : at + 1;
            }
            const std::size_t before = ranges.size();
            addProblemRange(ranges, text.size(), start, end - start, problem.isError ? kProblemStyleName : kWarningStyleName);
            if (ranges.size() > before) {
                ranges.back().annotation = problem.message;
            }
        }
        return ranges;
    }

    std::string problemMessagesAt(const std::vector<const std::vector<newui::text::TextStyleRange>*>& layers, std::size_t offset)
    {
        std::vector<std::string> messages;
        for (const bool errors : { true, false }) {
            for (const std::vector<newui::text::TextStyleRange>* layer : layers) {
                for (const newui::text::TextStyleRange& range : *layer) {
                    if ((errors ? isError(range) : isWarning(range)) && !range.annotation.empty() && offset >= range.start && offset < range.start + range.length &&
                        std::find(messages.begin(), messages.end(), range.annotation) == messages.end()) {
                        messages.push_back(range.annotation);
                    }
                }
            }
        }
        std::string text;
        for (const std::string& message : messages) {
            text += (text.empty() ? "" : "\n") + message;
        }
        return text;
    }

    std::optional<std::size_t> problemOnLine(const std::vector<Problem>& problems, std::size_t caretLine)
    {
        const auto found = std::lower_bound(problems.begin(), problems.end(), caretLine,
            [](const Problem& problem, std::size_t line) { return problem.line < line; });
        if (found != problems.end() && found->line == caretLine) {
            return static_cast<std::size_t>(found - problems.begin());
        }
        return std::nullopt;
    }

    std::optional<std::size_t> nextProblem(const std::vector<Problem>& problems, std::size_t caretLine)
    {
        if (problems.empty()) {
            return std::nullopt;
        }
        const auto after = std::upper_bound(problems.begin(), problems.end(), caretLine,
            [](std::size_t line, const Problem& problem) { return line < problem.line; });
        return after == problems.end() ? 0 : static_cast<std::size_t>(after - problems.begin());
    }

    std::optional<std::size_t> previousProblem(const std::vector<Problem>& problems, std::size_t caretLine)
    {
        if (problems.empty()) {
            return std::nullopt;
        }
        const auto atOrAfter = std::lower_bound(problems.begin(), problems.end(), caretLine,
            [](const Problem& problem, std::size_t line) { return problem.line < line; });
        return atOrAfter == problems.begin() ? problems.size() - 1
                                             : static_cast<std::size_t>(atOrAfter - problems.begin()) - 1;
    }

    std::string problemSummary(std::size_t count, std::optional<std::size_t> current)
    {
        if (count == 0) {
            return std::string();
        }
        if (current.has_value()) {
            return std::to_string(*current + 1) + " of " + std::to_string(count) + " problems";
        }
        return std::to_string(count) + (count == 1 ? " problem" : " problems");
    }
}
