#pragma once

// Lines, places and replacements in a document's text: what the document host works out before it touches the editor.

#include <scripting/idehosts.h>

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace codetools
{
    // Where each line starts in `text` (line 1 at index 0).
    std::vector<std::size_t> lineStarts(const std::wstring& text);
    // The 1-based line `offset` is on.
    std::size_t lineOf(const std::vector<std::size_t>& starts, std::size_t offset);

    struct TextLines
    {
        std::size_t lineCount = 0;
        std::size_t startLine = 1;
        std::size_t endLine = 0;
        std::wstring text;   // LF line ends
    };
    // Lines startLine..endLine (default: to the end), each after its number and a tab when `numbered`.
    TextLines readLines(const std::wstring& text, long long startLine, std::optional<long long> endLine, bool numbered);

    struct TextReplacement
    {
        std::wstring newText;   // with the document's line ends
        std::vector<std::pair<std::size_t, std::size_t>> ranges;   // offset, length: in order, never empty
    };
    // What `edit` changes in `text`. Throws scripting::HostError when it fits nowhere, or in more places than it may.
    TextReplacement planEdit(const std::wstring& text, const scripting::DocumentEdit& edit);
}
