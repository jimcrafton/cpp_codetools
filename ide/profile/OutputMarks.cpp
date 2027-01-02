#include "OutputMarks.h"

namespace codetools
{
    std::optional<LinePattern> LinePattern::of(const std::wstring& pattern, std::string& error)
    {
        error.clear();
        if (pattern.empty())
        {
            return std::nullopt;
        }
        try
        {
            LinePattern made;
            made.regex_.assign(pattern, std::regex_constants::ECMAScript | std::regex_constants::optimize);
            return made;
        }
        catch (const std::regex_error& e)
        {
            error = e.what();
            return std::nullopt;
        }
    }

    bool LinePattern::matches(const std::wstring& line) const
    {
        try
        {
            const auto end = line.size() > kMostChars ? line.begin() + static_cast<std::ptrdiff_t>(kMostChars) : line.end();
            return std::regex_search(line.begin(), end, regex_);
        }
        catch (const std::regex_error&)
        {
            return false;
        }
    }

    std::vector<std::string> AddedLines::take(const std::string& text)
    {
        std::size_t from = std::string::npos;
        if (text.size() >= seen_.size() && text.compare(0, seen_.size(), seen_) == 0)
        {
            from = seen_.size();
        }
        else
        {
            const std::string tail = seen_.size() > kTail ? seen_.substr(seen_.size() - kTail) : seen_;
            const std::size_t at = text.rfind(tail);
            from = at == std::string::npos ? text.size() : at + tail.size();
            rest_ = at == std::string::npos ? std::string() : std::move(rest_);
        }
        std::vector<std::string> lines;
        rest_.append(text, from, std::string::npos);
        std::size_t start = 0;
        for (std::size_t end = rest_.find('\n'); end != std::string::npos; end = rest_.find('\n', start))
        {
            lines.push_back(rest_.substr(start, end - start - (end > start && rest_[end - 1] == '\r' ? 1 : 0)));
            start = end + 1;
        }
        rest_.erase(0, start);
        seen_ = text;
        return lines;
    }
}
