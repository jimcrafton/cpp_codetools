#include "FuzzyMatcher.h"

#include <limits>

namespace codetools
{
    namespace
    {
        bool isUpper(char c) { return c >= 'A' && c <= 'Z'; }
        bool isLower(char c) { return c >= 'a' && c <= 'z'; }
        bool isDigit(char c) { return c >= '0' && c <= '9'; }
        char lower(char c) { return isUpper(c) ? static_cast<char>(c - 'A' + 'a') : c; }
        bool isLetter(char c) { return isUpper(c) || isLower(c) || (static_cast<unsigned char>(c) & 0x80) != 0; }
    }

    FuzzyMatcher::FuzzyMatcher(const std::string& typed)
    {
        for (const char c : typed)
        {
            if (c != ' ' && c != '\t')
            {
                typed_ += c;
                lowered_ += lower(c);
            }
        }
    }

    int FuzzyMatcher::bonusAt(const std::string& text, std::size_t at)
    {
        if (at == 0)
        {
            return kFirst;
        }
        const char before = text[at - 1];
        const char c = text[at];
        if (!isLetter(before) && !isDigit(before) && (isLetter(c) || isDigit(c)))
        {
            return kWordStart;
        }
        const bool hump = isUpper(c) && (!isUpper(before) || (at + 1 < text.size() && isLower(text[at + 1])));
        return hump || (isDigit(c) && !isDigit(before)) ? kHump : 0;
    }

    bool FuzzyMatcher::fits(const std::string& text, std::size_t from) const
    {
        std::size_t next = 0;
        for (std::size_t i = from; i < text.size() && next < lowered_.size(); ++i)
        {
            next += lower(text[i]) == lowered_[next] ? 1 : 0;
        }
        return next == lowered_.size();
    }

    // The best score of each (typed letter, place it matches), from the ones before; then back along the best.
    bool FuzzyMatcher::best(const std::string& text, std::size_t from, Match& out) const
    {
        constexpr int kNone = std::numeric_limits<int>::min() / 2;
        const std::size_t letters = lowered_.size();
        const std::size_t width = text.size() - from;
        std::vector<int> scores(letters * width, kNone);
        std::vector<std::size_t> previous(letters * width, 0);
        for (std::size_t i = 0; i < letters; ++i)
        {
            // The best place of the letter before, two or more back, with the gap's cost up to `at`.
            int carried = kNone;
            int carriedGap = 0;
            std::size_t carriedAt = 0;
            for (std::size_t at = i; at < width; ++at)
            {
                if (i > 0 && at >= 2)
                {
                    const int fresh = scores[(i - 1) * width + at - 2];
                    const int older = carried == kNone ? kNone : carried + (carriedGap > kMaxGap ? carriedGap + kGap : carriedGap);
                    if (fresh != kNone && fresh + kGapStart >= older)
                    {
                        carried = fresh;
                        carriedGap = kGapStart;
                        carriedAt = at - 2;
                    }
                    else if (carried != kNone && carriedGap > kMaxGap)
                    {
                        carriedGap += kGap;
                    }
                }
                const char c = text[from + at];
                if (lower(c) != lowered_[i])
                {
                    continue;
                }
                const int own = kLetter + bonusAt(text, from + at) + (c == typed_[i] ? kSameCase : 0);
                int& score = scores[i * width + at];
                if (i == 0)
                {
                    score = own;
                    continue;
                }
                const int beside = at > 0 ? scores[(i - 1) * width + at - 1] : kNone;
                const int together = beside == kNone ? kNone : beside + kTogether;
                const int apart = carried == kNone ? kNone : carried + carriedGap;
                if (together == kNone && apart == kNone)
                {
                    continue;
                }
                score = own + (together >= apart ? together : apart);
                previous[i * width + at] = together >= apart ? at - 1 : carriedAt;
            }
        }
        std::size_t end = width;
        for (std::size_t at = 0; at < width; ++at)
        {
            const int score = scores[(letters - 1) * width + at];
            if (score != kNone && (end == width || score > scores[(letters - 1) * width + end]))
            {
                end = at;
            }
        }
        if (end == width)
        {
            return false;
        }
        out.score = scores[(letters - 1) * width + end];
        out.marks.clear();
        std::vector<std::size_t> places(letters);
        for (std::size_t i = letters; i-- > 0;)
        {
            places[i] = end;
            end = previous[i * width + end];
        }
        for (const std::size_t at : places)
        {
            if (!out.marks.empty() && out.marks.back().first + out.marks.back().second == from + at)
            {
                ++out.marks.back().second;
            }
            else
            {
                out.marks.emplace_back(from + at, 1);
            }
        }
        return true;
    }

    bool FuzzyMatcher::match(const std::string& text, std::size_t nameAt, Match& out) const
    {
        out = Match();
        if (lowered_.empty())
        {
            return true;
        }
        const std::size_t from = text.size() > kMaxText ? text.size() - kMaxText : 0;
        const std::size_t name = nameAt < from ? from : nameAt;
        const int length = static_cast<int>((text.size() - from) / kLengthStep);
        if (name < text.size() && fits(text, name) && best(text, name, out))
        {
            out.score += kInName - length + (text.size() - name == lowered_.size() ? kWholeName : 0);
            return true;
        }
        if (name > from && fits(text, from) && best(text, from, out))
        {
            out.score -= length;
            return true;
        }
        return false;
    }
}
