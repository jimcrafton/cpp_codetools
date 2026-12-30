#pragma once

#include <git/changes.h>

#include <lex/highlight.h>

#include <newui/text.h>

#include <cstddef>
#include <string>
#include <vector>

namespace codetools
{
    // Changed lines with a few unchanged ones around them, each block under a heading that says what it is in; and what to draw on
    // them. DiffTexts makes them.
    struct DiffText
    {
        static constexpr std::size_t kContext = 3;
        static constexpr std::size_t kNoChange = static_cast<std::size_t>(-1);
        static constexpr std::size_t kLongestWords = 2000;   // characters in a line whose words are compared

        enum class RowKind
        {
            Heading,   // "method Shape::area()"; "line 12" outside of any
            Same,
            Removed,
            Added,
            Reindented,
            Filler   // an empty line beside one that only the other version has
        };
        struct Row
        {
            RowKind kind = RowKind::Same;
            std::size_t offset = 0;            // in text
            std::size_t newLine = 0;           // 1-based: the line in the new text, or the one it was before
            std::size_t change = kNoChange;    // in changes
            std::size_t oldNumber = 0;         // 1-based: its line in each text; 0 where it isn't in that one
            std::size_t newNumber = 0;
        };
        // Said at the end of a row: the line of a heading's block; on the first of a run of re-indented lines, by how much.
        struct Badge
        {
            std::size_t row = 0;
            std::string text;
        };
        // What the text is written in.
        struct Syntax
        {
            const lex::Language* language = nullptr;   // null: not known
            bool indentMatters = false;                // re-indented lines are changed ones
        };

        std::wstring text;
        std::vector<Row> rows;                 // a line of text each
        std::vector<git::LineChange> changes;   // git::align()'s
        std::vector<Badge> badges;
        std::vector<newui::text::LineAnnotation> tints;
        std::vector<newui::text::TextDecoration> words;   // what changed inside a changed line; the first word of a heading
        struct Colored
        {
            std::size_t start = 0;   // in text
            std::size_t length = 0;
            lex::StyleId style = lex::StyleId::Default;
        };
        std::vector<Colored> colored;

        // Python and others that say with it what belongs together; by the file's name.
        static bool indentMattersIn(const std::string& path);
        bool twoSides = false;   // of a merge: neither is the old one, and they have the colors of those
        // The colors again, after the theme changed.
        void color();
        // The change at an offset, or the next one below; kNoChange when there is none.
        std::size_t changeAt(std::size_t offset) const;
        std::size_t changeFrom(std::size_t row) const;
        std::size_t rowAt(std::size_t offset) const;
        std::size_t rowOf(std::size_t change) const;   // its first
        std::size_t endOf(std::size_t row) const;   // without its line end
        // A part of the text, only the lines that are in the file.
        std::wstring codeIn(std::size_t start, std::size_t length) const;
    };

    // Two versions of a text: as one (re-indented lines once, as they are now), and as two that have a row for each of the other's.
    struct DiffTexts
    {
        DiffText unified;
        DiffText before;
        DiffText after;

        static DiffTexts of(const std::wstring& before, const std::wstring& after, const DiffText::Syntax& syntax, std::size_t context = DiffText::kContext);
    };
}
