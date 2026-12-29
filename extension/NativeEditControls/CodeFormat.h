#pragma once

#include "DocumentEditService.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace CodeToolsVsix
{
    // What to format and how (CppEditor::formatNow(), formatLater()).
    struct FormatAsk
    {
        std::wstring path;                                        // the file the text is, or is about to be saved as
        std::vector<std::pair<std::size_t, std::size_t>> lines;   // 0-based, first and last; empty: all of them
        std::string fallbackStyle = "none";                       // without a .clang-format (Settings::kFormatFallbackStyle)
    };

    // What clang-format would change in a text (UTF-16 offsets, in order).
    struct FormatPlan
    {
        bool ok = false;       // false: not formatted, `message` says why
        bool noStyle = false;  // because there is no .clang-format
        std::vector<TextEdit> edits;
        std::string message;
    };
    // Any thread.
    FormatPlan planFormat(const std::wstring& text, const FormatAsk& ask);

    // Why the file can't be formatted ("bob files aren't formatted"); empty when it can.
    std::string formatUnavailable(const std::wstring& path);

    // Where the code at `offset` of `text` is once `edits` (in order) are made: among changed spaces, before the same code; in a
    // changed block of lines (sorted includes), in the same line.
    std::size_t mapThroughEdits(const std::wstring& text, const std::vector<TextEdit>& edits, std::size_t offset);

    // The same change in at most `most` edits: those nearest each other become one, with the text between them.
    std::vector<TextEdit> joinEdits(const std::wstring& text, const std::vector<TextEdit>& edits, std::size_t most);
}
