#pragma once

#include <cstddef>
#include <string>

// What the editor's typing helpers do to the text, as plain functions over a string: Ctrl+/ comment toggling, Enter
// keeping the indent, a typed } outdenting. CppEditor applies the result; the language gives the comment prefix.
namespace lex { class Language; }
namespace newui::text { class PieceTree; }

namespace CodeToolsVsix
{
    // Replace `length` characters at `start` with `replacement`, then select anchor..caret.
    struct TypingEdit
    {
        std::size_t start = 0;
        std::size_t length = 0;
        std::wstring replacement;
        std::size_t anchor = 0;
        std::size_t caret = 0;
        bool changes = false;   // false: nothing to do
    };

    // The line break Enter inserts in this text: its first one ("\r\n", "\r" or "\n"), "\n" when it has none.
    std::wstring lineBreakFor(const std::wstring& text);

    // The indent one level adds in this text: a tab when its first indented line starts with one, else four spaces.
    std::wstring indentUnitFor(const std::wstring& text);

    // Ctrl+/ over the lines selStart..selEnd touch (a selection ending at a line start leaves that line out): when
    // every non-blank one starts with `prefix` after its indent, removes it (and one space after it); otherwise puts
    // `prefix` and a space at the smallest indent of the non-blank lines. The selection grows to the whole lines.
    TypingEdit toggleLineComment(const std::wstring& text, std::size_t selStart, std::size_t selEnd, const std::wstring& prefix);

    // Enter with selStart..selEnd selected: a line break (lineBreakFor) plus the current line's indent, one level more after an
    // opening { (before the caret, ignoring trailing spaces). Between { and } the } goes to a line of its own at
    // the outer indent, the caret on the indented line between.
    TypingEdit newlineWithIndent(const std::wstring& text, std::size_t selStart, std::size_t selEnd);
    // The same, reading only what it needs of a large text.
    TypingEdit newlineWithIndent(const newui::text::PieceTree& text, std::size_t selStart, std::size_t selEnd);

    // Whether only whitespace is before `offset` on its line.
    bool onlyIndentBefore(const newui::text::PieceTree& text, std::size_t offset);

    // A } just typed at `offset`: when only whitespace is before it on its line, that indent becomes the indent of
    // the line its { is on, or one level less when there is no {. With a language, braces are matched by its tokens
    // (one in a string or comment doesn't count, and a typed } that is in one changes nothing); without, by count.
    TypingEdit outdentClosingBrace(const std::wstring& text, std::size_t offset, const lex::Language* language = nullptr);
}
