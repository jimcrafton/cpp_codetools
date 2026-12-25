#include "EditorTyping.h"

#include <lex/highlight.h>

#include <newui/piecetree.h>
#include <newui/utils.h>

#include <vector>

namespace CodeToolsVsix
{
    namespace
    {
        bool isBreak(wchar_t c) { return c == L'\n' || c == L'\r'; }
        bool isBlank(wchar_t c) { return c == L' ' || c == L'\t'; }

        // A snapshot read like a std::wstring, a stretch at a time: for looking at a few places of a large text.
        class SnapshotText
        {
        public:
            explicit SnapshotText(const newui::text::PieceTree& text) : text_(text) {}

            std::size_t size() const { return text_.length(); }
            std::wstring substr(std::size_t start, std::size_t length) const { return newui::toWideString(text_.substring(start, length)); }
            wchar_t operator[](std::size_t at) const
            {
                if (at < start_ || at - start_ >= stretch_.size()) {
                    start_ = at - at % kStretch;
                    stretch_ = text_.substring(start_, kStretch);
                }
                return static_cast<wchar_t>(stretch_[at - start_]);
            }

        private:
            static constexpr std::size_t kStretch = 1024;
            const newui::text::PieceTree& text_;
            mutable std::size_t start_ = 0;
            mutable std::u16string stretch_;
        };

        template <typename Text>
        std::size_t lineStartOf(const Text& text, std::size_t pos)
        {
            while (pos > 0 && !isBreak(text[pos - 1])) {
                --pos;
            }
            return pos;
        }

        template <typename Text>
        std::size_t lineEndOf(const Text& text, std::size_t pos)
        {
            while (pos < text.size() && !isBreak(text[pos])) {
                ++pos;
            }
            return pos;
        }

        template <typename Text>
        std::size_t indentEnd(const Text& text, std::size_t from, std::size_t limit)
        {
            while (from < limit && isBlank(text[from])) {
                ++from;
            }
            return from;
        }

        struct Line
        {
            std::size_t start;
            std::size_t end;       // before its line break
            std::size_t indent;    // where its indent ends
        };

        template <typename Text>
        std::wstring lineBreakIn(const Text& text)
        {
            const std::size_t at = lineEndOf(text, 0);
            if (at == text.size() || text[at] == L'\n') {
                return L"\n";
            }
            return at + 1 < text.size() && text[at + 1] == L'\n' ? L"\r\n" : L"\r";
        }

        template <typename Text>
        std::wstring indentUnitIn(const Text& text)
        {
            for (std::size_t i = 0; i < text.size(); i = lineEndOf(text, i) + 1) {
                if (i < text.size() && isBlank(text[i])) {
                    return text[i] == L'\t' ? std::wstring(L"\t") : std::wstring(4, L' ');
                }
            }
            return std::wstring(4, L' ');
        }

        template <typename Text>
        TypingEdit newlineIn(const Text& text, std::size_t selStart, std::size_t selEnd)
        {
            TypingEdit edit;
            if (selStart > text.size() || selEnd > text.size() || selEnd < selStart) {
                return edit;
            }
            const std::size_t start = lineStartOf(text, selStart);
            const std::size_t indent = indentEnd(text, start, selStart);
            const std::wstring lead = text.substr(start, indent - start);
            std::size_t before = selStart;
            while (before > start && isBlank(text[before - 1])) {
                --before;
            }
            const bool opens = before > start && text[before - 1] == L'{';
            const std::size_t after = indentEnd(text, selEnd, lineEndOf(text, selEnd));   // spaces after the caret go
            const bool closes = after < text.size() && text[after] == L'}';
            const std::wstring unit = indentUnitIn(text);
            const std::wstring lineBreak = lineBreakIn(text);
            edit.start = selStart;
            edit.length = after - selStart;
            edit.changes = true;
            if (opens && closes) {
                edit.replacement = lineBreak + lead + unit + lineBreak + lead;
                edit.caret = selStart + lineBreak.size() + lead.size() + unit.size();
            } else {
                edit.replacement = lineBreak + lead + (opens ? unit : std::wstring());
                edit.caret = selStart + edit.replacement.size();
            }
            edit.anchor = edit.caret;
            return edit;
        }
    }

    TypingEdit toggleLineComment(const std::wstring& text, std::size_t selStart, std::size_t selEnd, const std::wstring& prefix)
    {
        TypingEdit edit;
        if (prefix.empty() || selStart > text.size() || selEnd > text.size() || selEnd < selStart) {
            return edit;
        }
        std::size_t last = selEnd;
        if (selEnd > selStart && lineStartOf(text, selEnd) == selEnd) {
            last = selEnd - 1;   // the selection ends at the start of a line: that line is not in it
        }
        std::vector<Line> lines;
        for (std::size_t at = lineStartOf(text, selStart);;) {
            const std::size_t end = lineEndOf(text, at);
            lines.push_back({ at, end, indentEnd(text, at, end) });
            if (end >= last || end >= text.size()) {
                break;
            }
            at = end + ((text[end] == L'\r' && end + 1 < text.size() && text[end + 1] == L'\n') ? 2 : 1);
        }
        bool any = false;
        bool allCommented = true;
        std::size_t minIndent = static_cast<std::size_t>(-1);
        for (const Line& line : lines) {
            if (line.indent == line.end) {
                continue;   // blank
            }
            any = true;
            allCommented = allCommented && text.compare(line.indent, prefix.size(), prefix) == 0;
            if (line.indent - line.start < minIndent) {
                minIndent = line.indent - line.start;
            }
        }
        if (!any) {
            return edit;
        }
        const std::size_t blockStart = lines.front().start;
        const std::size_t blockEnd = lines.back().end;
        std::wstring out;
        std::size_t caret = selStart;   // where a lone caret moves to
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const Line& line = lines[i];
            const std::size_t outLine = blockStart + out.size();
            if (line.indent == line.end) {
                out.append(text, line.start, line.end - line.start);
            } else if (allCommented) {
                std::size_t cut = prefix.size();
                if (line.indent + cut < line.end && text[line.indent + cut] == L' ') {
                    ++cut;
                }
                out.append(text, line.start, line.indent - line.start);
                out.append(text, line.indent + cut, line.end - line.indent - cut);
                if (selStart >= line.start && selStart <= line.end) {
                    caret = selStart <= line.indent ? outLine + (selStart - line.start)
                          : selStart <= line.indent + cut ? outLine + (line.indent - line.start)
                          : outLine + (selStart - line.start) - cut;
                }
            } else {
                const std::size_t at = line.start + minIndent;
                out.append(text, line.start, minIndent);
                out += prefix + L" ";
                out.append(text, at, line.end - at);
                if (selStart >= line.start && selStart <= line.end) {
                    caret = outLine + (selStart - line.start) + (selStart >= at ? prefix.size() + 1 : 0);
                }
            }
            if (i + 1 < lines.size()) {
                out.append(text, line.end, lines[i + 1].start - line.end);
            }
        }
        edit.start = blockStart;
        edit.length = blockEnd - blockStart;
        edit.replacement = out;
        edit.changes = true;
        if (selStart == selEnd) {
            edit.anchor = edit.caret = caret;
        } else {
            edit.anchor = blockStart;
            edit.caret = blockStart + out.size();
        }
        return edit;
    }

    std::wstring lineBreakFor(const std::wstring& text) { return lineBreakIn(text); }

    std::wstring indentUnitFor(const std::wstring& text) { return indentUnitIn(text); }

    TypingEdit newlineWithIndent(const std::wstring& text, std::size_t selStart, std::size_t selEnd)
    {
        return newlineIn(text, selStart, selEnd);
    }

    TypingEdit newlineWithIndent(const newui::text::PieceTree& text, std::size_t selStart, std::size_t selEnd)
    {
        return newlineIn(SnapshotText(text), selStart, selEnd);
    }

    bool onlyIndentBefore(const newui::text::PieceTree& text, std::size_t offset)
    {
        const SnapshotText from(text);
        return offset <= from.size() && indentEnd(from, lineStartOf(from, offset), offset) == offset;
    }

    TypingEdit outdentClosingBrace(const std::wstring& text, std::size_t offset, const lex::Language* language)
    {
        TypingEdit edit;
        if (offset >= text.size() || text[offset] != L'}') {
            return edit;
        }
        const std::size_t start = lineStartOf(text, offset);
        if (indentEnd(text, start, offset) != offset) {
            return edit;   // something else is before it on its line
        }
        // The braces before it that are code: by the language's tokens (not in strings or comments), else every one.
        std::vector<std::size_t> braces;
        bool typedIsCode = language == nullptr;
        if (language != nullptr) {
            const std::unique_ptr<lex::LexerBase> lexer = language->createLexer(text, lex::LexerOptions{});
            for (lex::Token t = lexer->next(); !t.isEof() && t.offset <= offset; t = lexer->next()) {
                const bool code = t.cls == lex::TokenClass::Punctuation || t.cls == lex::TokenClass::Operator;
                if (!code || t.length != 1 || (text[t.offset] != L'{' && text[t.offset] != L'}')) {
                    continue;
                }
                if (t.offset == offset) {
                    typedIsCode = true;
                } else {
                    braces.push_back(t.offset);
                }
            }
        } else {
            for (std::size_t i = 0; i < offset; ++i) {
                if (text[i] == L'{' || text[i] == L'}') {
                    braces.push_back(i);
                }
            }
        }
        if (!typedIsCode) {
            return edit;   // a } in a string or comment
        }
        std::wstring target;
        std::size_t depth = 0;
        std::size_t open = offset;
        bool found = false;
        for (std::size_t i = braces.size(); i > 0 && !found; --i) {
            open = braces[i - 1];
            if (text[open] == L'}') {
                ++depth;
            } else if (depth == 0) {
                found = true;
            } else {
                --depth;
            }
        }
        const std::wstring current = text.substr(start, offset - start);
        if (found) {
            const std::size_t openLine = lineStartOf(text, open);
            target = text.substr(openLine, indentEnd(text, openLine, open) - openLine);
        } else {
            const std::wstring unit = indentUnitFor(text);
            if (current.size() >= unit.size() && current.compare(current.size() - unit.size(), unit.size(), unit) == 0) {
                target = current.substr(0, current.size() - unit.size());
            } else {
                return edit;
            }
        }
        if (target == current) {
            return edit;
        }
        edit.start = start;
        edit.length = offset - start;
        edit.replacement = target;
        edit.anchor = edit.caret = start + target.size() + 1;   // after the }
        edit.changes = true;
        return edit;
    }
}
