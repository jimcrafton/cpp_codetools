#include "CodeFormat.h"

#include "CppDiagnostics.h"
#include "CppEditor.h"
#include "TextEncoding.h"

#include <cpptools_codegen/formatting.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>

namespace CodeToolsVsix
{
    namespace
    {
        bool blank(const std::wstring& text, std::size_t begin, std::size_t end)
        {
            return std::all_of(text.begin() + std::ptrdiff_t(begin), text.begin() + std::ptrdiff_t(end), [](wchar_t c) { return std::iswspace(c) != 0; });
        }

        // The line around `offset` of `text`, without its break: where it starts and its text.
        std::pair<std::size_t, std::wstring> lineAround(const std::wstring& text, std::size_t offset)
        {
            const std::size_t before = offset == 0 ? std::wstring::npos : text.rfind(L'\n', offset - 1);
            const std::size_t start = before == std::wstring::npos ? 0 : before + 1;
            std::size_t end = text.find_first_of(L"\r\n", start);
            end = end == std::wstring::npos ? text.size() : end;
            return { start, text.substr(start, end - start) };
        }
    }

    FormatPlan planFormat(const std::wstring& text, const FormatAsk& ask)
    {
        using Status = cpptools_codegen::FormatResult::Status;
        const std::string utf8 = wideToUtf8(text);
        std::vector<std::pair<std::size_t, std::size_t>> ranges;
        if (!ask.lines.empty())
        {
            std::vector<std::size_t> starts{ 0 };
            for (std::size_t at = utf8.find('\n'); at != std::string::npos; at = utf8.find('\n', at + 1))
            {
                starts.push_back(at + 1);
            }
            for (const auto& [first, last] : ask.lines)
            {
                if (first < starts.size() && last >= first)
                {
                    const std::size_t end = last + 1 < starts.size() ? starts[last + 1] - 1 : utf8.size();
                    ranges.push_back({ starts[first], end - starts[first] });
                }
            }
        }
        FormatPlan plan;
        if (!ask.lines.empty() && ranges.empty())
        {
            plan.message = "there are no such lines";
            return plan;
        }
        const cpptools_codegen::FormatResult result = cpptools_codegen::formatText(wideToUtf8(ask.path), utf8, ranges, ask.fallbackStyle);
        plan.ok = result.status == Status::Formatted;
        plan.noStyle = result.status == Status::NoStyle;
        plan.message = result.message;
        std::vector<std::size_t> bytes;
        for (const cpptools_codegen::FormatEdit& edit : result.edits)
        {
            bytes.push_back(edit.offset);
            bytes.push_back(edit.offset + edit.length);
        }
        const std::vector<std::size_t> offsets = utf8ToWideOffsets(utf8, text, bytes);
        for (std::size_t i = 0; i < result.edits.size(); ++i)
        {
            plan.edits.push_back(TextEdit{ offsets[2 * i], offsets[2 * i + 1] - offsets[2 * i], utf8ToWide(result.edits[i].text) });
        }
        return plan;
    }

    std::string formatUnavailable(const std::wstring& path)
    {
        switch (CppEditor::fileKindFor(path))
        {
            case CppEditor::FileKind::Bob: return "bob files aren't formatted";
            case CppEditor::FileKind::CMake: return "CMake files aren't formatted";
            case CppEditor::FileKind::Python: return "Python files aren't formatted";
            default: break;
        }
        return cpptools_codegen::canFormat(wideToUtf8(path)) ? std::string() : "clang-format doesn't format this kind of file";
    }

    std::size_t mapThroughEdits(const std::wstring& text, const std::vector<TextEdit>& edits, std::size_t offset)
    {
        std::size_t added = 0;
        std::size_t removed = 0;
        for (const TextEdit& edit : edits)
        {
            const std::size_t end = edit.offset + edit.length;
            if (end <= offset)
            {
                added += edit.text.size();
                removed += edit.length;
                continue;
            }
            if (edit.offset >= offset)
            {
                break;
            }
            const std::size_t start = edit.offset + added - removed;
            if (!blank(text, edit.offset, end))
            {
                const auto [lineStart, line] = lineAround(text, offset);
                for (std::size_t at = 0; at <= edit.text.size();)
                {
                    const std::size_t next = edit.text.find(L'\n', at);
                    if (lineAround(edit.text, at).second == line)
                    {
                        return start + at + (offset - lineStart);
                    }
                    if (next == std::wstring::npos)
                    {
                        break;
                    }
                    at = next + 1;
                }
                return start + (offset - edit.offset < edit.text.size() ? offset - edit.offset : edit.text.size());
            }
            const std::size_t fromEnd = end - offset;
            return start + (fromEnd < edit.text.size() ? edit.text.size() - fromEnd : 0);
        }
        return offset + added - removed;
    }

    std::vector<TextEdit> joinEdits(const std::wstring& text, const std::vector<TextEdit>& edits, std::size_t most)
    {
        if (most == 0 || edits.size() <= most)
        {
            return edits;
        }
        // The widest gaps stay gaps.
        std::vector<std::size_t> gaps;
        for (std::size_t i = 1; i < edits.size(); ++i)
        {
            gaps.push_back(i);
        }
        const auto width = [&edits](std::size_t i) { return edits[i].offset - (edits[i - 1].offset + edits[i - 1].length); };
        std::nth_element(gaps.begin(), gaps.begin() + std::ptrdiff_t(most - 1), gaps.end(), [&width](std::size_t a, std::size_t b) { return width(a) > width(b); });
        gaps.resize(most - 1);
        std::sort(gaps.begin(), gaps.end());

        std::vector<TextEdit> joined;
        std::size_t gap = 0;
        for (std::size_t i = 0; i < edits.size(); ++i)
        {
            const bool starts = i == 0 || (gap < gaps.size() && gaps[gap] == i);
            if (starts)
            {
                gap += i == 0 ? 0 : 1;
                joined.push_back(edits[i]);
                continue;
            }
            TextEdit& last = joined.back();
            const std::size_t end = last.offset + last.length;
            last.text.append(text, end, edits[i].offset - end);
            last.text += edits[i].text;
            last.length = edits[i].offset + edits[i].length - last.offset;
        }
        return joined;
    }
}
