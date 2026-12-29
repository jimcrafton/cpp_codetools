#include "CallSite.h"

#include <cctype>
#include <lex/cpp_lexer.h>

#include <newui/piecetree.h>
#include <newui/utils.h>

#include <vector>

namespace CodeToolsVsix
{
    CallSite enclosingCall(const std::wstring& text, std::size_t caret)
    {
        const std::size_t end = caret < text.size() ? caret : text.size();
        std::size_t start = end;
        for (std::size_t line = 0; line < kCallSiteLines && start > 0; ++line) {
            const std::size_t newline = text.rfind(L'\n', start - 1);
            start = newline == std::wstring::npos ? 0 : newline;
        }
        const std::wstring part = text.substr(start, end - start);

        struct Open
        {
            CallSite call;   // found: a call's (
        };
        std::vector<Open> open;
        lex::TokenKind before = lex::kind::Eof;   // the last token that isn't space or a comment
        std::wstring beforeText;
        lex::CppLexer lexer(part);
        for (const lex::Token& token : lexer.tokenize()) {
            if (token.isEof() || lex::isTrivia(token.cls) || token.cls == lex::TokenClass::Comment) {
                continue;
            }
            switch (token.kind) {
                case lex::cpp::LParen: {
                    const bool callable = before == lex::cpp::Identifier || before == lex::cpp::RParen || before == lex::cpp::RBracket ||
                        (before == lex::cpp::Operator && beforeText == L">");
                    const std::size_t at = start + token.offset;
                    open.push_back(Open{ CallSite{ callable, at, at + token.length } });
                    break;
                }
                case lex::cpp::LBrace:
                case lex::cpp::LBracket:
                    open.push_back(Open{});
                    break;
                case lex::cpp::RParen:
                case lex::cpp::RBrace:
                case lex::cpp::RBracket:
                    if (!open.empty()) {
                        open.pop_back();
                    }
                    break;
                case lex::cpp::Comma:
                    if (!open.empty()) {
                        open.back().call.argument = start + token.end();
                    }
                    break;
                default:
                    break;
            }
            before = token.kind;
            beforeText = part.substr(token.offset, token.length);
        }
        return open.empty() ? CallSite{} : open.back().call;
    }

    CallSite enclosingCall(const newui::text::PieceTree& text, std::size_t caret)
    {
        const std::size_t end = caret < text.length() ? caret : text.length();
        const std::size_t line = text.lineOfOffset(end);
        const std::size_t start = line + 1 > kCallSiteLines ? text.lineStart(line + 1 - kCallSiteLines) : 0;
        CallSite call = enclosingCall(newui::toWideString(text.substring(start, end - start)), end - start);
        if (call.found) {
            call.open += start;
            call.argument += start;
        }
        return call;
    }

    LinkText linkTextAt(const newui::text::PieceTree& text, std::size_t offset, bool includes)
    {
        const std::size_t length = text.length();
        if (offset >= length) {
            return {};
        }
        std::size_t from = offset;
        while (from > 0 && offset - from < kMaxLinkText && text.at(from - 1) != u'\n') {
            --from;
        }
        std::size_t to = offset;
        while (to < length && to - offset < kMaxLinkText && text.at(to) != u'\n') {
            ++to;
        }
        const std::u16string line = text.substring(from, to - from);
        const std::size_t at = offset - from;
        if (at >= line.size()) {
            return {};
        }
        const std::size_t hash = includes ? line.find_first_not_of(u" \t") : std::u16string::npos;
        if (hash != std::u16string::npos && line[hash] == u'#') {
            const std::size_t word = line.find_first_not_of(u" \t", hash + 1);
            if (word != std::u16string::npos && line.compare(word, 7, u"include") == 0) {
                const std::size_t open = line.find_first_of(u"\"<", word);
                const std::size_t close = open == std::u16string::npos ? open : line.find(line[open] == u'<' ? u'>' : u'"', open + 1);
                return close == std::u16string::npos || at < open || at > close ? LinkText{} : LinkText{ from + open, close + 1 - open };
            }
        }
        const auto isWord = [](char16_t c) { return c == u'_' || c >= 0x80 || (c < 0x80 && std::isalnum(static_cast<unsigned char>(c)) != 0); };
        if (!isWord(line[at])) {
            return {};
        }
        std::size_t start = at;
        while (start > 0 && isWord(line[start - 1])) {
            --start;
        }
        std::size_t end = at;
        while (end < line.size() && isWord(line[end])) {
            ++end;
        }
        if (line[start] >= u'0' && line[start] <= u'9') {
            return {};
        }
        return { from + start, end - start };
    }
}
