#include <lex/cpp_loops.h>

#include <lex/cpp_lexer.h>

#include <cstdint>

namespace lex::cpp {

namespace {

constexpr std::size_t kNone = static_cast<std::size_t>(-1);

enum class Word : std::uint8_t { Other, For, While, Do, If, Else, Switch, Try, Catch };

Word wordOf(std::wstring_view text) {
    return text == L"for" ? Word::For : text == L"while" ? Word::While : text == L"do" ? Word::Do : text == L"if" ? Word::If : text == L"else" ? Word::Else
        : text == L"switch" ? Word::Switch : text == L"try" ? Word::Try : text == L"catch" ? Word::Catch : Word::Other;
}

class Finder {
public:
    explicit Finder(std::wstring_view text) {
        CppLexer lexer(text);
        bool directive = false;   // the rest of a # line isn't code
        bool spliced = false;
        for (Token token = lexer.next(); !token.isEof(); token = lexer.next()) {
            if (token.cls == TokenClass::Newline) {
                directive = directive && spliced;
            } else if (token.kind == Directive) {
                directive = true;
            } else if (!directive && token.cls != TokenClass::Whitespace && token.cls != TokenClass::Comment) {
                tokens_.push_back(token);
                words_.push_back(token.kind == Keyword ? wordOf(lexer.text(token)) : Word::Other);
                colon_.push_back(token.kind == Operator && lexer.text(token) == L":");
            }
            spliced = token.cls == TokenClass::Whitespace && lexer.text(token) == L"\\";
        }
        match();
    }

    std::vector<Loop> loops() {
        // From the back, so that where the statement after a keyword ends is known already: no recursion, however deep they are.
        ends_.assign(tokens_.size(), kNone);
        std::vector<bool> ofDo(tokens_.size(), false);   // the while after a do's body
        for (std::size_t i = tokens_.size(); i-- > 0;) {
            if (words_[i] != Word::Other) {
                ends_[i] = endOfKeyword(i, ofDo);
            }
        }
        std::vector<Loop> found;
        std::vector<std::size_t> open;   // the ends of the loops around
        for (std::size_t i = 0; i < tokens_.size(); ++i) {
            const Word word = words_[i];
            if ((word != Word::For && word != Word::While && word != Word::Do) || ofDo[i] || ends_[i] == kNone) {
                continue;
            }
            while (!open.empty() && open.back() < i) {
                open.pop_back();
            }
            open.push_back(ends_[i]);
            const Loop::Kind kind = word == Word::While ? Loop::Kind::While : word == Word::Do ? Loop::Kind::Do : isRange(i + 1) ? Loop::Kind::RangeFor : Loop::Kind::For;
            found.push_back({kind, tokens_[i].line + std::size_t{1}, tokens_[ends_[i]].endLine + std::size_t{1}, open.size()});
        }
        return found;
    }

private:
    bool is(std::size_t at, TokenKind kind) const { return at < tokens_.size() && tokens_[at].kind == kind; }
    bool isWord(std::size_t at, Word word) const { return at < tokens_.size() && words_[at] == word; }

    // Pairs of brackets. A closing one without its opening one is passed over.
    void match() {
        matches_.assign(tokens_.size(), kNone);
        std::vector<std::size_t> open;
        for (std::size_t i = 0; i < tokens_.size(); ++i) {
            const TokenKind kind = tokens_[i].kind;
            if (kind == LBrace || kind == LParen || kind == LBracket) {
                open.push_back(i);
                continue;
            }
            const TokenKind wanted = kind == RBrace ? LBrace : kind == RParen ? LParen : kind == RBracket ? LBracket : kind::Eof;
            if (wanted == kind::Eof) {
                continue;
            }
            std::size_t at = open.size();
            while (at > 0 && tokens_[open[at - 1]].kind != wanted) {
                // Only a brace ends what is still open in it: a ")" too many doesn't take a block with it.
                if (wanted != LBrace && tokens_[open[at - 1]].kind == LBrace) {
                    at = 0;
                    break;
                }
                --at;
            }
            if (at > 0) {
                matches_[open[at - 1]] = i;
                open.resize(at - 1);
            }
        }
    }

    // The last token of the statement that starts at `at`; kNone when it isn't there.
    std::size_t endOfStatement(std::size_t at) const {
        while (is(at, LBracket) && is(at + 1, LBracket) && matches_[at] != kNone) {
            at = matches_[at] + 1;   // [[likely]]
        }
        if (at >= tokens_.size()) {
            return kNone;
        }
        if (words_[at] != Word::Other) {
            return ends_[at];
        }
        if (tokens_[at].kind == LBrace) {
            return matches_[at];
        }
        for (std::size_t i = at; i < tokens_.size(); ++i) {
            const TokenKind kind = tokens_[i].kind;
            if (kind == Semicolon) {
                return i;
            }
            if (kind == RBrace) {
                return kNone;
            }
            if (kind == LBrace || kind == LParen || kind == LBracket) {
                if (matches_[i] == kNone) {
                    return kNone;
                }
                i = matches_[i];
            }
        }
        return kNone;
    }

    // The ")" of the parentheses at `at`.
    std::size_t endOfHead(std::size_t at) const { return is(at, LParen) ? matches_[at] : kNone; }

    std::size_t endOfKeyword(std::size_t at, std::vector<bool>& ofDo) const {
        switch (words_[at]) {
        case Word::For:
        case Word::While:
        case Word::Switch: {
            const std::size_t head = endOfHead(at + 1);
            return head == kNone ? kNone : endOfStatement(head + 1);
        }
        case Word::Do: {
            const std::size_t body = endOfStatement(at + 1);
            if (body == kNone || !isWord(body + 1, Word::While)) {
                return kNone;
            }
            ofDo[body + 1] = true;
            const std::size_t head = endOfHead(body + 2);
            return head == kNone ? kNone : is(head + 1, Semicolon) ? head + 1 : head;
        }
        case Word::If: {
            std::size_t head = at + 1;
            while (head < tokens_.size() && head < at + 3 && tokens_[head].kind != LParen && tokens_[head].kind != LBrace) {
                ++head;   // constexpr, ! consteval
            }
            const std::size_t body = is(head, LParen) ? endOfHead(head) : head - 1;
            const std::size_t end = body == kNone ? kNone : endOfStatement(body + 1);
            return end != kNone && isWord(end + 1, Word::Else) ? ends_[end + 1] : end;
        }
        case Word::Else:
            return endOfStatement(at + 1);
        case Word::Try: {
            const std::size_t body = endOfStatement(at + 1);
            return body != kNone && isWord(body + 1, Word::Catch) ? ends_[body + 1] : body;
        }
        case Word::Catch: {
            const std::size_t head = endOfHead(at + 1);
            const std::size_t body = head == kNone ? kNone : endOfStatement(head + 1);
            return body != kNone && isWord(body + 1, Word::Catch) ? ends_[body + 1] : body;
        }
        case Word::Other: break;
        }
        return kNone;
    }

    // The head at `at` is a range-for's.
    bool isRange(std::size_t at) const {
        bool colon = false;
        for (std::size_t i = at + 1; i < matches_[at]; ++i) {
            if (tokens_[i].kind == LBrace || tokens_[i].kind == LParen || tokens_[i].kind == LBracket) {
                i = matches_[i] != kNone ? matches_[i] : i;
            } else {
                colon = tokens_[i].kind == Semicolon ? false : colon || colon_[i];   // for (init; auto x : all) has both
            }
        }
        return colon;
    }

    std::vector<Token> tokens_;   // of code
    std::vector<Word> words_;
    std::vector<bool> colon_;
    std::vector<std::size_t> matches_;   // of an opening bracket: its closing one
    std::vector<std::size_t> ends_;      // of a keyword's statement: its last token
};

}  // namespace

std::vector<Loop> loopsIn(std::wstring_view text) {
    return Finder(text).loops();
}

}  // namespace lex::cpp
