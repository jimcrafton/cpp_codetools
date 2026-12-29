#pragma once

#include <git/changes.h>

#include <newui/text.h>

#include <cstddef>
#include <string>
#include <vector>

namespace codetools
{
    // Two versions of a text as one to show: "- " and "+ " lines with a few unchanged ones around them, and what to draw on them.
    struct DiffText
    {
        static constexpr std::size_t kContext = 3;
        static constexpr std::size_t kNoChange = static_cast<std::size_t>(-1);
        static constexpr std::size_t kLongestWords = 2000;   // characters in a line whose words are compared
        static constexpr std::size_t kPrefix = 2;

        enum class RowKind
        {
            Heading,   // "@@ line 12"
            Same,
            Removed,
            Added
        };
        struct Row
        {
            RowKind kind = RowKind::Same;
            std::size_t offset = 0;            // in text
            std::size_t newLine = 0;           // 1-based: the line in the new text, or the one it was before
            std::size_t change = kNoChange;    // in changes
        };

        std::wstring text;
        std::vector<Row> rows;                 // a line of text each
        std::vector<git::LineChange> changes;
        std::vector<newui::text::LineAnnotation> tints;
        std::vector<newui::text::TextDecoration> words;   // what changed inside a changed line

        static DiffText of(const std::wstring& before, const std::wstring& after, std::size_t context = kContext);
        // The colors again, after the theme changed.
        void color();
        // The change at an offset, or the next one below; kNoChange when there is none.
        std::size_t changeAt(std::size_t offset) const;
        std::size_t rowAt(std::size_t offset) const;
        std::size_t offsetOf(std::size_t change) const;
    };
}
