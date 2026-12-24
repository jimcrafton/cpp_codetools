#include "TextEdits.h"

#include <newui/utils.h>

#include <algorithm>

namespace codetools
{
    namespace
    {
        // 1-based line and column (UTF-16 units) to an offset; false when out of range. A column past the line's end is its end.
        bool offsetOf(const std::wstring& text, const std::vector<std::size_t>& starts, long long line, long long column, std::size_t& offset)
        {
            if (line < 1 || column < 1 || static_cast<std::size_t>(line) > starts.size())
            {
                return false;
            }
            const std::size_t begin = starts[static_cast<std::size_t>(line) - 1];
            std::size_t end = static_cast<std::size_t>(line) < starts.size() ? starts[static_cast<std::size_t>(line)] - 1 : text.size();
            if (end > begin && text[end - 1] == L'\r')
            {
                --end;
            }
            const std::size_t skip = static_cast<std::size_t>(column) - 1;
            offset = skip < end - begin ? begin + skip : end;
            return true;
        }

        // A CRLF document gets CRLF in what is written into it.
        std::wstring matchLineEnds(const std::wstring& text, bool crlf)
        {
            if (!crlf)
            {
                return text;
            }
            std::wstring out;
            out.reserve(text.size());
            for (std::size_t i = 0; i < text.size(); ++i)
            {
                if (text[i] == L'\n' && (i == 0 || text[i - 1] != L'\r'))
                {
                    out += L'\r';
                }
                out += text[i];
            }
            return out;
        }

        // The start of `text`'s first line, for a message.
        std::string excerpt(const std::string& text)
        {
            constexpr std::size_t kMaxChars = 60;
            const std::wstring wide = newui::utf8ToWide(text);
            std::size_t end = wide.find_first_of(L"\r\n");
            end = end == std::wstring::npos ? wide.size() : end;
            if (end > kMaxChars)
            {
                end = kMaxChars;
                if (wide[end - 1] >= 0xD800 && wide[end - 1] <= 0xDBFF)
                {
                    --end;   // not half a surrogate pair
                }
            }
            return newui::wideToUtf8(wide.substr(0, end)) + (end < wide.size() ? "..." : "");
        }

        std::wstring withoutCarriageReturns(const std::wstring& text)
        {
            std::wstring out;
            out.reserve(text.size());
            for (wchar_t c : text)
            {
                if (c != L'\r')
                {
                    out += c;
                }
            }
            return out;
        }
    }

    std::vector<std::size_t> lineStarts(const std::wstring& text)
    {
        std::vector<std::size_t> starts{0};
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == L'\n')
            {
                starts.push_back(i + 1);
            }
        }
        return starts;
    }

    std::size_t lineOf(const std::vector<std::size_t>& starts, std::size_t offset)
    {
        return static_cast<std::size_t>(std::upper_bound(starts.begin(), starts.end(), offset) - starts.begin());
    }

    TextLines readLines(const std::wstring& raw, long long startLine, std::optional<long long> endLine, bool numbered)
    {
        const std::wstring text = withoutCarriageReturns(raw);
        const std::vector<std::size_t> starts = lineStarts(text);
        TextLines result;
        result.lineCount = starts.size();
        result.startLine = startLine > 1 ? static_cast<std::size_t>(startLine) : 1;
        result.endLine = starts.size();
        if (endLine && *endLine < static_cast<long long>(starts.size()))
        {
            result.endLine = *endLine > 0 ? static_cast<std::size_t>(*endLine) : 0;
        }
        for (std::size_t line = result.startLine; line <= result.endLine; ++line)
        {
            const std::size_t begin = starts[line - 1];
            const std::size_t end = line < starts.size() ? starts[line] : text.size();
            if (numbered)
            {
                result.text += std::to_wstring(line) + L"\t";
            }
            result.text.append(text, begin, end - begin);
        }
        return result;
    }

    TextReplacement planEdit(const std::wstring& text, const scripting::DocumentEdit& edit)
    {
        const bool crlf = text.find(L"\r\n") != std::wstring::npos;
        TextReplacement result;
        result.newText = matchLineEnds(newui::utf8ToWide(edit.newText), crlf);
        if (edit.oldText)
        {
            const std::wstring oldText = matchLineEnds(newui::utf8ToWide(*edit.oldText), crlf);
            if (oldText.empty())
            {
                throw scripting::HostError("oldText is empty");
            }
            for (std::size_t at = text.find(oldText); at != std::wstring::npos; at = text.find(oldText, at + oldText.size()))
            {
                result.ranges.push_back({at, oldText.size()});
            }
            if (result.ranges.empty())
            {
                throw scripting::HostError("the text to replace was not found: \"" + excerpt(*edit.oldText) + "\"");
            }
            if (result.ranges.size() > 1 && !edit.replaceAll)
            {
                throw scripting::HostError("oldText occurs " + std::to_string(result.ranges.size()) + " times; give more context or replaceAll");
            }
            return result;
        }
        const std::vector<std::size_t> starts = lineStarts(text);
        std::size_t begin = 0;
        std::size_t end = 0;
        if (!offsetOf(text, starts, edit.line, edit.column, begin) ||
            !offsetOf(text, starts, edit.endLine.value_or(edit.line), edit.endColumn.value_or(edit.column), end) || end < begin)
        {
            throw scripting::HostError("give oldText, or a valid range line/column..endLine/endColumn");
        }
        result.ranges.push_back({begin, end - begin});
        return result;
    }
}
