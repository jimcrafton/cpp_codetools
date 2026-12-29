#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace codetools
{
    // How well what was typed fits a name: its letters in order, not necessarily together ("cmpUnit" fits CompletionUnit).
    // Word starts, camelCase humps, letters next to each other, the same case and short names score higher. Blanks in what
    // was typed don't count. Plain bytes: letters outside ASCII match only themselves.
    class FuzzyMatcher
    {
    public:
        static constexpr std::size_t kMaxText = 512;   // of a longer text, only its end (a path's name) is looked at

        struct Match
        {
            int score = 0;
            std::vector<std::pair<std::size_t, std::size_t>> marks;   // the letters matched: byte offset and length, in order
        };

        explicit FuzzyMatcher(const std::string& typed);

        bool empty() const { return typed_.empty(); }
        // The best way to fit `text`, whose own name starts at `nameAt` ("Shape::area": 7): all in the name beats any of it
        // before. False when it doesn't fit. Nothing typed fits everything, with score 0.
        bool match(const std::string& text, std::size_t nameAt, Match& out) const;
        bool match(const std::string& text, Match& out) const { return match(text, 0, out); }

    private:
        static constexpr int kLetter = 16;
        static constexpr int kFirst = 14;         // the text's first letter
        static constexpr int kWordStart = 12;     // after _ : / . and such
        static constexpr int kHump = 11;          // the U of CompletionUnit
        static constexpr int kTogether = 9;       // right after the letter before it
        static constexpr int kSameCase = 1;
        static constexpr int kGapStart = -3;
        static constexpr int kGap = -1;           // each further letter skipped, kMaxGap at most
        static constexpr int kMaxGap = -12;
        static constexpr int kInName = 24;        // all in the name
        static constexpr int kWholeName = 40;     // and it is the name
        static constexpr std::size_t kLengthStep = 4;   // a point off for each so many letters of the text

        static int bonusAt(const std::string& text, std::size_t at);
        bool fits(const std::string& text, std::size_t from) const;
        bool best(const std::string& text, std::size_t from, Match& out) const;

        std::string typed_;     // without blanks
        std::string lowered_;
    };
}
