#include <lex/bob_outline.h>

#include <lex/bob_lexer.h>

namespace lex::bob {

const char* outlineKindName(OutlineKind kind) {
    switch (kind) {
    case OutlineKind::Unit: return "unit";
    case OutlineKind::Import: return "import";
    case OutlineKind::Use: return "use";
    case OutlineKind::Namespace: return "namespace";
    case OutlineKind::Section: return "section";
    case OutlineKind::Class: return "class";
    case OutlineKind::Protocol: return "protocol";
    case OutlineKind::Record: return "record";
    case OutlineKind::Enum: return "enum";
    case OutlineKind::TypeAlias: return "type";
    case OutlineKind::Extends: return "extends";
    case OutlineKind::Field: return "field";
    case OutlineKind::Message: return "msg";
    case OutlineKind::Global: return "global";
    case OutlineKind::Generic: return "generic";
    case OutlineKind::Requires: return "requires";
    case OutlineKind::Member: return "member";
    }
    return "";
}

namespace {

// What may stand in a { } body.
enum class Body {
    Unit,       // unit, namespace, interface / implementation: types, messages, globals
    Generic,    // requires blocks, classes and extends blocks
    Class,      // sections and messages (extends and requires blocks too)
    Fields,     // public / readable / private sections, records: fields and messages
};

class Parser {
public:
    explicit Parser(std::wstring_view text) : text_(text) {
        BobLexer lexer(text);
        for (const Token& t : lexer.tokenize()) {
            if (t.cls != TokenClass::Whitespace && t.cls != TokenClass::Newline && t.cls != TokenClass::Comment) {
                tokens_.push_back(t);
            }
        }
    }

    std::vector<OutlineItem> run() {
        std::vector<OutlineItem> out;
        attributes();
        if ((word(L"program") || word(L"lib") || word(L"module")) && kindAt(1) == Identifier) {
            out.push_back(unit());
        }
        while (i_ < tokens_.size()) {
            if (kindAt(0) == LBrace) {
                ++i_;   // a fragment: { items }
                items(Body::Unit, out);
                accept(RBrace);
            } else {
                items(Body::Unit, out);
                if (i_ < tokens_.size()) {
                    ++i_;   // a stray }
                }
            }
        }
        return out;
    }

private:
    TokenKind kindAt(std::size_t ahead) const {
        return i_ + ahead < tokens_.size() ? tokens_[i_ + ahead].kind : kind::Eof;
    }
    std::wstring_view textAt(std::size_t ahead) const {
        if (i_ + ahead >= tokens_.size()) {
            return {};
        }
        const Token& t = tokens_[i_ + ahead];
        return text_.substr(t.offset, t.length);
    }
    bool word(std::wstring_view w, std::size_t ahead = 0) const { return kindAt(ahead) == Identifier && textAt(ahead) == w; }
    bool accept(TokenKind k) {
        if (kindAt(0) != k) {
            return false;
        }
        ++i_;
        return true;
    }
    std::uint32_t line() const { return i_ < tokens_.size() ? tokens_[i_].line : lastLine(); }
    std::uint32_t lastLine() const { return tokens_.empty() ? 0 : tokens_.back().line; }
    std::uint32_t previousLine() const { return i_ > 0 ? tokens_[i_ - 1].endLine : 0; }

    // The source from token `from` up to (not including) token `to`, with runs of whitespace made one space.
    std::wstring slice(std::size_t from, std::size_t to) const {
        if (from >= to || from >= tokens_.size()) {
            return {};
        }
        const std::size_t begin = tokens_[from].offset;
        const std::size_t end = tokens_[to - 1].end();
        std::wstring out;
        bool space = false;
        for (wchar_t c : text_.substr(begin, end - begin)) {
            if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
                space = true;
                continue;
            }
            if (space && !out.empty()) {
                out += L' ';
            }
            space = false;
            out += c;
        }
        return out;
    }

    // At an opener ((, [, {, @[): past its closer.
    void skipGroup() {
        std::size_t depth = 0;
        do {
            const TokenKind k = kindAt(0);
            if (k == LParen || k == LBracket || k == LBrace || k == AttributeOpen) {
                ++depth;
            } else if (k == RParen || k == RBracket || k == RBrace) {
                --depth;
            }
            ++i_;
        } while (depth > 0 && i_ < tokens_.size());
    }

    // Past the next ';' at this level, stopping in front of a '}' that closes the enclosing body.
    void skipStatement() {
        const bool block = kindAt(0) == Reserved;   // if / while / for / loop / case: ends with its block
        while (i_ < tokens_.size()) {
            const TokenKind k = kindAt(0);
            if (k == Semicolon) {
                ++i_;
                return;
            }
            if (k == RBrace || k == RParen || k == RBracket) {
                return;
            }
            if (k == LBrace && block) {
                skipGroup();
                if (kindAt(0) == Reserved && textAt(0) == L"else") {
                    continue;
                }
                return;
            }
            if (k == LParen || k == LBracket || k == LBrace || k == AttributeOpen) {
                skipGroup();
            } else {
                ++i_;
            }
        }
    }

    // Skips attribute groups; true when one of them names protocol.
    bool attributes() {
        bool protocol = false;
        while (kindAt(0) == AttributeOpen) {
            const std::size_t start = i_;
            skipGroup();
            for (std::size_t k = start + 1; k < i_; ++k) {
                const Token& t = tokens_[k];
                const std::wstring_view name = text_.substr(t.offset, t.length);
                if ((t.kind == Identifier && name == L"protocol") || (t.kind == KeywordSelector && name == L"protocol:")) {
                    protocol = true;
                }
            }
        }
        return protocol;
    }

    std::wstring qualifiedName() {
        const std::size_t from = i_;
        if (!accept(Identifier)) {
            return {};
        }
        while (kindAt(0) == Dot && kindAt(1) == Identifier) {
            i_ += 2;
        }
        return slice(from, i_);
    }

    OutlineItem unit() {
        OutlineItem item;
        item.kind = OutlineKind::Unit;
        item.line = line();
        const std::wstring keyword(textAt(0));
        ++i_;
        item.name = qualifiedName();
        item.detail = keyword;
        if (accept(Comma)) {
            item.detail += L" " + std::wstring(textAt(0));
            ++i_;
        }
        while (word(L"import") || word(L"use")) {
            OutlineItem dependency;
            dependency.kind = word(L"import") ? OutlineKind::Import : OutlineKind::Use;
            dependency.line = line();
            ++i_;
            const std::size_t from = i_;
            if (dependency.kind == OutlineKind::Import) {
                dependency.name = qualifiedName();
                if (accept(Comma)) {
                    dependency.detail = std::wstring(textAt(0));
                }
            }
            // To the ';' (a use's { names } included); a missing ';' stops at the unit's {.
            while (i_ < tokens_.size() && kindAt(0) != Semicolon) {
                if (kindAt(0) == LBrace) {
                    if (dependency.kind == OutlineKind::Import) {
                        break;
                    }
                    skipGroup();
                } else {
                    ++i_;
                }
            }
            if (dependency.kind == OutlineKind::Use) {
                dependency.name = slice(from, i_);
            }
            dependency.endLine = line();
            accept(Semicolon);
            item.children.push_back(std::move(dependency));
        }
        if (accept(LBrace)) {
            items(Body::Unit, item.children);
        }
        item.endLine = line();
        accept(RBrace);
        return item;
    }

    // A { } body after a declaration: its children, and the line of its }.
    void body(OutlineItem& item, Body kind) {
        while (i_ < tokens_.size() && kindAt(0) != LBrace && kindAt(0) != Semicolon && kindAt(0) != RBrace) {
            ++i_;
        }
        if (accept(LBrace)) {
            items(kind, item.children);
            item.endLine = line();
            accept(RBrace);
        } else {
            item.endLine = line();
            accept(Semicolon);
        }
    }

    // The selector of a message pattern, from the token after `msg`.
    // A keyword part: `at:`, or `at :` (an identifier, then a colon).
    bool keywordPart() const { return kindAt(0) == KeywordSelector || (kindAt(0) == Identifier && kindAt(1) == Colon); }

    std::wstring selector() {
        if (kindAt(0) == Identifier && kindAt(1) != Colon) {
            std::wstring name(textAt(0));
            ++i_;
            if (accept(Assign)) {
                name += L":=";
                if (kindAt(0) == LParen) {
                    skipGroup();
                }
            }
            return name;
        }
        if (kindAt(0) == BinaryOperator) {
            std::wstring name(textAt(0));
            ++i_;
            if (kindAt(0) == LParen) {
                skipGroup();
            }
            return name;
        }
        std::wstring name;
        while (keywordPart()) {
            if (kindAt(0) == KeywordSelector) {
                name += textAt(0);
                ++i_;
            } else {
                name += std::wstring(textAt(0)) + L":";
                i_ += 2;
            }
            if (kindAt(0) == LParen) {
                skipGroup();
            } else {
                // The old spellings: `at: i:int64`, `isFat:bool`.
                if (kindAt(0) == KeywordSelector && kindAt(1) != LParen && kindAt(1) != KeywordSelector) {
                    ++i_;
                }
                if (kindAt(0) == Identifier) {
                    ++i_;
                    while (kindAt(0) == Dot && kindAt(1) == Identifier) {
                        i_ += 2;
                    }
                } else if (kindAt(0) == LBracket) {
                    skipGroup();
                }
                if (kindAt(0) == BinaryOperator && textAt(0) == L"?") {
                    ++i_;
                }
            }
        }
        return name;
    }

    OutlineItem message() {
        OutlineItem item;
        item.kind = OutlineKind::Message;
        item.line = line();
        if (word(L"unsafe")) {
            ++i_;
        }
        ++i_;   // msg
        item.name = selector();
        if (kindAt(0) == Arrow) {
            const std::size_t from = i_;
            while (i_ < tokens_.size() && kindAt(0) != LBrace && kindAt(0) != Semicolon && kindAt(0) != RBrace) {
                if (kindAt(0) == LBracket) {
                    skipGroup();
                } else {
                    ++i_;
                }
            }
            item.detail = slice(from, i_);
        }
        if (kindAt(0) == LBrace) {
            skipGroup();
            item.endLine = previousLine();
        } else {
            while (i_ < tokens_.size() && kindAt(0) != Semicolon && kindAt(0) != RBrace) {
                ++i_;
            }
            item.endLine = line();
            accept(Semicolon);
        }
        return item;
    }

    OutlineItem field() {
        OutlineItem item;
        item.kind = OutlineKind::Field;
        item.line = line();
        std::wstring_view name = textAt(0);
        if (kindAt(0) == KeywordSelector) {
            name.remove_suffix(1);
            ++i_;
        } else {
            i_ += 2;   // name :
        }
        item.name = std::wstring(name);
        const std::size_t from = i_;
        while (i_ < tokens_.size() && kindAt(0) != Semicolon && kindAt(0) != Assign && kindAt(0) != RBrace) {
            if (kindAt(0) == LParen || kindAt(0) == LBracket || kindAt(0) == LBrace || kindAt(0) == AttributeOpen) {
                skipGroup();
            } else {
                ++i_;
            }
        }
        item.detail = slice(from, i_);
        skipStatement();
        item.endLine = previousLine();
        return item;
    }

    OutlineItem declared(OutlineKind kind) {
        OutlineItem item;
        item.kind = kind;
        item.line = line();
        ++i_;   // the word
        if (kindAt(0) == KeywordSelector) {
            std::wstring_view name = textAt(0);
            name.remove_suffix(1);
            item.name = std::wstring(name);
            ++i_;
        } else {
            const std::size_t nameFrom = i_;
            item.name = qualifiedName();
            if (kind == OutlineKind::Extends) {
                // The whole target, as bob names it: `array of: T`.
                while (i_ < tokens_.size() && kindAt(0) != LBrace && kindAt(0) != Semicolon && kindAt(0) != RBrace &&
                       !word(L"implements")) {
                    if (kindAt(0) == LBracket || kindAt(0) == LParen) {
                        skipGroup();
                    } else {
                        ++i_;
                    }
                }
                item.name = slice(nameFrom, i_);
            }
        }
        const std::size_t from = i_;
        while (i_ < tokens_.size() && kindAt(0) != LBrace && kindAt(0) != Semicolon && kindAt(0) != RBrace && kindAt(0) != Assign) {
            ++i_;
        }
        if (kind == OutlineKind::Class || kind == OutlineKind::Protocol || kind == OutlineKind::Extends ||
            kind == OutlineKind::Record) {
            item.detail = slice(from, i_);
        }
        return item;
    }

    void items(Body kind, std::vector<OutlineItem>& out) {
        while (i_ < tokens_.size() && kindAt(0) != RBrace) {
            const std::size_t before = i_;
            const bool protocol = attributes();
            if (kindAt(0) == RBrace || i_ >= tokens_.size()) {
                break;
            }
            if (word(L"msg") || (word(L"unsafe") && word(L"msg", 1))) {
                out.push_back(message());
            } else if (kind != Body::Fields && word(L"class") && kindAt(1) == Identifier) {
                OutlineItem item = declared(protocol ? OutlineKind::Protocol : OutlineKind::Class);
                body(item, Body::Class);
                out.push_back(std::move(item));
            } else if (kind != Body::Fields && word(L"record") && kindAt(1) == Identifier) {
                OutlineItem item = declared(OutlineKind::Record);
                body(item, Body::Fields);
                out.push_back(std::move(item));
            } else if (kind != Body::Fields && word(L"extends") && kindAt(1) == Identifier) {
                OutlineItem item = declared(OutlineKind::Extends);
                body(item, Body::Class);
                out.push_back(std::move(item));
            } else if (kind != Body::Fields && word(L"enum") && (kindAt(1) == Identifier || kindAt(1) == KeywordSelector)) {
                OutlineItem item = declared(OutlineKind::Enum);
                if (kindAt(0) == LBrace) {
                    skipGroup();
                    item.endLine = previousLine();
                } else {
                    item.endLine = line();
                }
                out.push_back(std::move(item));
            } else if (kind == Body::Unit && word(L"type") && (kindAt(1) == Identifier || kindAt(1) == KeywordSelector)) {
                OutlineItem item = declared(OutlineKind::TypeAlias);
                skipStatement();
                item.endLine = previousLine();
                out.push_back(std::move(item));
            } else if (kind == Body::Unit && word(L"namespace") && kindAt(1) == Identifier) {
                OutlineItem item = declared(OutlineKind::Namespace);
                body(item, Body::Unit);
                out.push_back(std::move(item));
            } else if (kind == Body::Unit && word(L"generic") && kindAt(1) == LBracket) {
                OutlineItem item;
                item.kind = OutlineKind::Generic;
                item.line = line();
                ++i_;
                const std::size_t from = i_;
                skipGroup();
                item.name = slice(from, i_);
                body(item, Body::Generic);
                out.push_back(std::move(item));
            } else if (kind == Body::Generic && word(L"requires") && (kindAt(1) == Identifier || kindAt(1) == KeywordSelector)) {   // `T {`, `T: Base {`
                OutlineItem item = declared(OutlineKind::Requires);
                body(item, Body::Class);
                out.push_back(std::move(item));
            } else if ((word(L"public") || word(L"readable") || word(L"private") || word(L"interface") || word(L"implementation")) &&
                       kindAt(1) == LBrace) {
                OutlineItem item;
                item.kind = OutlineKind::Section;
                item.name = std::wstring(textAt(0));
                item.line = line();
                i_ += 2;
                items(kind == Body::Unit ? Body::Unit : Body::Fields, item.children);
                item.endLine = line();
                accept(RBrace);
                out.push_back(std::move(item));
            } else if (kind == Body::Fields && (kindAt(0) == KeywordSelector || (kindAt(0) == Identifier && kindAt(1) == Colon))) {
                out.push_back(field());
            } else if (kind == Body::Unit && kindAt(0) == Identifier && kindAt(1) == Assign) {
                OutlineItem item;
                item.kind = OutlineKind::Global;
                item.name = std::wstring(textAt(0));
                item.line = line();
                skipStatement();
                item.endLine = previousLine();
                out.push_back(std::move(item));
            } else if (kindAt(0) == LBrace || kindAt(0) == LParen || kindAt(0) == LBracket) {
                skipGroup();
            } else {
                skipStatement();
            }
            if (i_ == before) {
                ++i_;   // always progress
            }
        }
    }

    std::wstring_view text_;
    std::vector<Token> tokens_;
    std::size_t i_ = 0;
};

}  // namespace

std::vector<OutlineItem> outline(std::wstring_view text) { return Parser(text).run(); }

}  // namespace lex::bob
