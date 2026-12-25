#include "CallSite.h"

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
}
