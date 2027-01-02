#pragma once

#include <cstddef>
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace codetools
{
    // Which lines of a program's output get a mark in the Performance panel: std::regex's ECMAScript, anywhere in a line.
    class LinePattern
    {
    public:
        static constexpr std::size_t kMostChars = 1000;   // of a line that are looked at

        // Nothing for an empty pattern, and for one that isn't valid: `error` says why then.
        static std::optional<LinePattern> of(const std::wstring& pattern, std::string& error);
        // False too for a line the pattern is too hard for.
        bool matches(const std::wstring& line) const;

    private:
        std::wregex regex_;
    };

    // The lines that are added to a text which is only ever had whole, and whose start goes when it gets long: the Debug panel's console.
    class AddedLines
    {
    public:
        // What is there already doesn't count.
        explicit AddedLines(std::string before = {}) : seen_(std::move(before)) {}
        // The whole lines added since the last call. None when nothing of the last text is left in it.
        std::vector<std::string> take(const std::string& text);

    private:
        static constexpr std::size_t kTail = 4096;   // enough to find the place again

        std::string seen_;
        std::string rest_;   // a line without its end yet
    };
}
