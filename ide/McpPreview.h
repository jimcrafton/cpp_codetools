#pragma once

// What a planned edit changes, for a tool's answer.

#include <mcp/json.h>

#include <newui/utils.h>

#include <cstddef>
#include <string>
#include <vector>

namespace codetools
{
    inline std::vector<std::wstring> linesOf(const std::wstring& text)
    {
        std::vector<std::wstring> lines;
        std::wstring line;
        for (wchar_t c : text)
        {
            if (c == L'\n')
            {
                lines.push_back(line);
                line.clear();
            }
            else if (c != L'\r')
            {
                line += c;
            }
        }
        lines.push_back(line);
        return lines;
    }

    // The lines that differ between before and after: removed and added, from `startLine` (1-based) on.
    inline void addPreview(mcp::ResultBuilder& b, const std::wstring& before, const std::wstring& after, const char* key = "preview")
    {
        const std::vector<std::wstring> a = linesOf(before);
        const std::vector<std::wstring> z = linesOf(after);
        std::size_t head = 0;
        while (head < a.size() && head < z.size() && a[head] == z[head])
        {
            ++head;
        }
        std::size_t tail = 0;
        while (tail < a.size() - head && tail < z.size() - head && a[a.size() - 1 - tail] == z[z.size() - 1 - tail])
        {
            ++tail;
        }
        b.beginObject(key).num("startLine", static_cast<double>(head + 1));
        b.beginArray("removed");
        for (std::size_t i = head; i < a.size() - tail; ++i)
        {
            b.str("", newui::wideToUtf8(a[i]));
        }
        b.end().beginArray("added");
        for (std::size_t i = head; i < z.size() - tail; ++i)
        {
            b.str("", newui::wideToUtf8(z[i]));
        }
        b.end().end();
    }
}
