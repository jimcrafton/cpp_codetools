#include "HighlightDocument.h"

#include "HighlightController.h"

#include <lex/cpp_lexer.h>
#include <newui/utils.h>

#include <algorithm>
#include <cwctype>
#include <map>
#include <string_view>
#include <utility>

namespace CodeToolsVsix
{
    namespace
    {
        class TreeSource : public lex::LineSource
        {
        public:
            explicit TreeSource(const newui::text::PieceTree& text) : text_(text) {}
            std::size_t lineCount() const override { return text_.lineCount(); }
            std::size_t lineStart(std::size_t line) const override { return text_.lineStart(line); }
            std::size_t lineOf(std::size_t offset) const override { return text_.lineOfOffset(offset); }
            wchar_t at(std::size_t offset) const override { return static_cast<wchar_t>(text_.at(offset)); }
            void read(std::size_t start, std::size_t end, std::wstring& out) const override
            {
                out.clear();
                out.reserve(end - start);
                text_.forEachChunk(start, end - start, [&out](const char16_t* characters, std::size_t count) {
                    out.append(characters, characters + count);
                });
            }

        private:
            const newui::text::PieceTree& text_;
        };

        // The name after the '#' of a directive: "if" for "#if", "# if".
        std::wstring_view directiveName(std::wstring_view spelling)
        {
            std::size_t i = spelling.empty() ? 0 : 1;
            while (i < spelling.size() && std::iswspace(static_cast<std::wint_t>(spelling[i])) != 0) {
                ++i;
            }
            return spelling.substr(i);
        }
    }

    struct HighlightDocument::Lexed
    {
        Colors colors;
        std::size_t lastLine = 0;
        newui::text::TokenRuns marks;
        newui::text::TokenRuns problems;
    };

    void HighlightDocument::Colors::edit(const newui::text::TextEdit& edit)
    {
        from = from <= edit.start ? from : edit.moved(from);
        to = edit.movedEnd(to);
        tokens.edit(edit);
    }

    newui::text::TokenRuns HighlightDocument::Colors::part(const newui::text::TokenRuns& tokens, std::size_t from, std::size_t to)
    {
        newui::text::TokenRuns some;
        tokens.visit(from, to, [&](const newui::text::TextToken& token) {
            const std::size_t start = token.start > from ? token.start : from;
            const std::size_t end = token.start + token.length < to ? token.start + token.length : to;
            some.append({ start, end - start, token.kind });
        });
        return some;
    }

    HighlightDocument::Colors HighlightDocument::Colors::takeUntil(std::size_t end)
    {
        Colors taken = within(from, end);
        from = end;
        return taken;   // tokens keeps them: cutting them off costs more, and nobody looks before `from`
    }

    HighlightDocument::Colors HighlightDocument::Colors::within(std::size_t start, std::size_t end) const
    {
        Colors some;
        some.from = start > from ? start : from;
        some.to = end < to ? end : to;
        some.tokens = part(tokens, some.from, some.to);
        return some;
    }

    void HighlightDocument::Colors::renew(const Colors& newer)
    {
        const std::size_t start = newer.from > from ? newer.from : from;
        const std::size_t end = newer.to < to ? newer.to : to;
        if (start < end) {
            tokens.replace(start, end, part(newer.tokens, start, end));
        }
    }

    HighlightDocument::HighlightDocument(HighlightLexer lexer, const newui::text::PieceTree& text)
        : lexer_(std::move(lexer)), highlighter_(*lexer_.language), text_(text)
    {
        highlighter_.reset(text_.lineCount());
    }

    void HighlightDocument::edit(const newui::text::TextEdit& edit, const newui::text::PieceTree& after)
    {
        highlighter_.edited(TreeSource(text_), edit.start, edit.removed, TreeSource(after));
        marks_.edit(edit);
        problems_.edit(edit);
        text_ = after;
    }

    std::vector<HighlightDocument::Colors> HighlightDocument::advance(std::size_t maxLines)
    {
        std::vector<Lexed> stretches;
        highlighter_.advance(TreeSource(text_), maxLines, into(stretches));
        return take(std::move(stretches));
    }

    std::vector<HighlightDocument::Colors> HighlightDocument::lexAhead(std::size_t from, std::size_t to)
    {
        std::vector<Lexed> stretches;
        highlighter_.lexAhead(TreeSource(text_), text_.lineOfOffset(from), text_.lineOfOffset(to), into(stretches));
        return take(std::move(stretches));
    }

    lex::DocumentHighlighter::Sink HighlightDocument::into(std::vector<Lexed>& stretches) const
    {
        return [this, &stretches](const lex::DocumentHighlighter::LexedLine& line) {
            if (stretches.empty() || stretches.back().lastLine + 1 != line.line) {
                stretches.emplace_back();
                stretches.back().colors.from = line.start;
            }
            Lexed& stretch = stretches.back();
            stretch.lastLine = line.line;
            stretch.colors.to = line.next;
            for (const lex::HighlightSpan& span : line.spans) {
                const newui::text::TextToken token{ line.start + span.column, span.length, static_cast<std::uint16_t>(span.style) };
                if (span.isProblem()) {
                    stretch.problems.append(token);
                }
                if (highlightStyleName(span.style) != nullptr) {
                    stretch.colors.tokens.append(token);
                }
            }
            if (lexer_.cppFolds) {
                markFolds(line, stretch.marks);
            }
        };
    }

    std::vector<HighlightDocument::Colors> HighlightDocument::take(std::vector<Lexed> stretches)
    {
        std::vector<Colors> colors;
        for (Lexed& stretch : stretches) {
            marks_.replace(stretch.colors.from, stretch.colors.to, std::move(stretch.marks));
            problems_.replace(stretch.colors.from, stretch.colors.to, std::move(stretch.problems));
            colors.push_back(std::move(stretch.colors));
        }
        return colors;
    }

    void HighlightDocument::markFolds(const lex::DocumentHighlighter::LexedLine& line, newui::text::TokenRuns& marks)
    {
        std::map<std::size_t, std::uint16_t> found;   // by column; a line has few
        std::vector<std::size_t> braces;
        for (const lex::HighlightSpan& span : line.spans) {
            switch (span.kind) {
            case lex::cpp::LBrace:
                braces.push_back(span.column);
                break;
            case lex::cpp::RBrace:
                if (!braces.empty()) {
                    braces.pop_back();   // a pair on one line does not fold
                }
                else {
                    found[span.column] |= BraceCloses;
                }
                break;
            case lex::kind::BlockComment: {
                const bool resumed = (span.flags & lex::TokenFlag_Resumed) != 0;
                const bool goesOn = (span.flags & lex::TokenFlag_Continued) != 0;
                if (!resumed && goesOn) {
                    found[span.column] |= CommentOpens;
                }
                else if (resumed && !goesOn && (span.flags & lex::TokenFlag_Unterminated) == 0) {
                    found[span.column + span.length - 1] |= CommentCloses;
                }
                break;
            }
            case lex::cpp::Directive: {
                const std::wstring_view name = directiveName(line.text.substr(span.column, span.length));
                const bool splits = name == L"else" || name == L"elif" || name == L"elifdef" || name == L"elifndef";
                if (splits || name == L"endif") {
                    found[span.column] |= GroupCloses;
                }
                if (splits || name == L"if" || name == L"ifdef" || name == L"ifndef") {
                    found[line.text.size() - 1] |= GroupOpens;
                }
                break;
            }
            default:
                break;
            }
        }
        for (const std::size_t column : braces) {
            found[column] |= BraceOpens;
        }
        for (const auto& [column, mark] : found) {
            marks.append({ line.start + column, 1, mark });
        }
    }

    std::vector<newui::text::TextStyleRange> HighlightDocument::problems() const
    {
        std::vector<newui::text::TextStyleRange> ranges;
        for (const newui::text::TextToken& token : problems_.all()) {
            addProblemRange(ranges, text_.length(), token.start, token.length);
        }
        return ranges;
    }

    std::vector<newui::text::TextFold> HighlightDocument::folds() const
    {
        std::vector<newui::text::TextFold> folds;
        if (lexer_.cppFolds) {
            folds = cppFolds();
        }
        else if (lexer_.folds) {
            folds = lexer_.folds(newui::toWideString(text_.str()));
        }
        std::sort(folds.begin(), folds.end(), [](const newui::text::TextFold& a, const newui::text::TextFold& b) {
            return a.start != b.start ? a.start < b.start : a.length > b.length;
        });
        return folds;
    }

    std::vector<newui::text::TextFold> HighlightDocument::cppFolds() const
    {
        std::vector<newui::text::TextFold> folds;
        const auto add = [&folds](std::size_t start, std::size_t end, const char16_t* placeholder) {
            if (end > start) {
                newui::text::TextFold fold;
                fold.start = start;
                fold.length = end - start;
                fold.placeholder = placeholder;
                folds.push_back(std::move(fold));
            }
        };
        std::vector<std::size_t> braces;
        std::vector<std::size_t> groups;
        constexpr std::size_t kNone = static_cast<std::size_t>(-1);
        std::size_t comment = kNone;
        const auto mark = [&](std::size_t at, std::uint16_t kind) {
            if ((kind & BraceCloses) != 0 && !braces.empty()) {
                add(braces.back(), at, u"...");
                braces.pop_back();
            }
            if ((kind & BraceOpens) != 0) {
                braces.push_back(at + 1);
            }
            if ((kind & CommentCloses) != 0 && comment != kNone) {
                add(comment, at - 1, u"...");
                comment = kNone;
            }
            if ((kind & CommentOpens) != 0) {
                comment = at + 2;
            }
            if ((kind & GroupCloses) != 0 && !groups.empty()) {
                add(groups.back(), at, u" ... ");
                groups.pop_back();
            }
            if ((kind & GroupOpens) != 0) {
                groups.push_back(at + 1);
            }
        };
        marks_.visit(0, text_.length(), [&](const newui::text::TextToken& token) { mark(token.start, token.kind); });
        // An unterminated comment hides to the end, when that is on a later line.
        if (comment != kNone && text_.lineOfOffset(text_.length() - 1) > text_.lineOfOffset(comment - 2)) {
            add(comment, text_.length(), u"...");
        }
        return folds;
    }
}
