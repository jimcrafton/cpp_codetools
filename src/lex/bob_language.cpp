#include <lex/bob_language.h>

#include <lex/bob_lexer.h>

#include <vector>

namespace lex {

namespace {

bool isWord(std::wstring_view text, const Token& t, std::wstring_view word) {
    return t.kind == bob::Identifier && text.substr(t.offset, t.length) == word;
}

class BobLanguage final : public Language {
public:
    const wchar_t* name() const noexcept override { return L"bob"; }

    std::unique_ptr<LexerBase> createLexer(std::wstring_view text, LexerOptions options) const override {
        return std::make_unique<BobLexer>(text, options);
    }

    void styleLine(std::wstring_view text, const Token* tokens, std::size_t count, StyleId* out) const override {
        std::vector<std::size_t> sig;   // the line's tokens that are not whitespace or comments
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = styleForClass(tokens[i].cls);
            if (tokens[i].cls != TokenClass::Whitespace && tokens[i].cls != TokenClass::Newline &&
                tokens[i].cls != TokenClass::Comment) {
                sig.push_back(i);
            }
            if (tokens[i].kind == bob::KeywordSelector) {
                out[i] = StyleId::Function;
            }
        }
        const auto tok = [&](std::size_t s) -> const Token& { return tokens[sig[s]]; };
        const auto kindAt = [&](std::size_t s) { return s < sig.size() ? tok(s).kind : kind::Eof; };
        const auto word = [&](std::size_t s, std::wstring_view w) { return s < sig.size() && isWord(text, tok(s), w); };
        const auto set = [&](std::size_t s, StyleId style) {
            if (s < sig.size()) {
                out[sig[s]] = style;
            }
        };

        // Attributes: @[, each attribute's name (after @[ or a comma at the group's top level) and the closing ].
        std::vector<bool> afterAttributes(sig.size() + 1, false);   // the token follows a closed attribute group
        for (std::size_t s = 0; s < sig.size(); ++s) {
            if (tok(s).kind != bob::AttributeOpen) {
                continue;
            }
            set(s, StyleId::Preprocessor);
            std::size_t depth = 1;
            bool nameNext = true;
            std::size_t k = s + 1;
            for (; k < sig.size() && depth > 0; ++k) {
                const TokenKind kk = tok(k).kind;
                if (kk == bob::LBracket || kk == bob::AttributeOpen || kk == bob::LParen) {
                    ++depth;
                } else if (kk == bob::RBracket || kk == bob::RParen) {
                    --depth;
                    if (depth == 0) {
                        set(k, StyleId::Preprocessor);
                        afterAttributes[k + 1] = true;
                    }
                } else if (depth == 1 && kk == bob::Comma) {
                    nameNext = true;
                    continue;
                } else if (depth == 1 && nameNext && (kk == bob::Identifier || kk == bob::KeywordSelector)) {
                    set(k, StyleId::Preprocessor);
                }
                nameNext = false;
            }
            s = k - 1;
        }

        // Where a declaration may start: the line's start, after { } ; or after an attribute group.
        const auto declStart = [&](std::size_t s) {
            if (s == 0 || afterAttributes[s]) {
                return true;
            }
            const TokenKind p = tok(s - 1).kind;
            return p == bob::LBrace || p == bob::RBrace || p == bob::Semicolon;
        };
        // Type names from s on: qualified names, comma-separated, up to anything else.
        const auto typeList = [&](std::size_t s) {
            while (s < sig.size() && tok(s).kind == bob::Identifier) {
                set(s, StyleId::Type);
                ++s;
                while (kindAt(s) == bob::Dot && kindAt(s + 1) == bob::Identifier) {
                    set(s + 1, StyleId::Type);
                    s += 2;
                }
                if (kindAt(s) != bob::Comma) {
                    break;
                }
                ++s;
            }
        };

        bool msgLine = false;
        for (std::size_t s = 0; s < sig.size(); ++s) {
            const TokenKind k = tok(s).kind;
            if (k == bob::Arrow) {
                typeList(s + 1);
                continue;
            }
            if (k != bob::Identifier) {
                continue;
            }
            const TokenKind next = kindAt(s + 1);
            if (declStart(s)) {
                if ((word(s, L"program") || word(s, L"lib") || word(s, L"module")) && next == bob::Identifier) {
                    set(s, StyleId::Keyword);
                    typeList(s + 1);
                } else if ((word(s, L"import") || word(s, L"use")) && next == bob::Identifier) {
                    set(s, StyleId::Keyword);
                } else if ((word(s, L"class") || word(s, L"record") || word(s, L"extends")) && next == bob::Identifier) {
                    set(s, StyleId::Keyword);
                    set(s + 1, StyleId::Type);
                } else if ((word(s, L"enum") || word(s, L"type")) && (next == bob::Identifier || next == bob::KeywordSelector)) {
                    set(s, StyleId::Keyword);
                    set(s + 1, StyleId::Type);
                } else if (word(s, L"generic") && next == bob::LBracket) {
                    // The blanks: `T: type`, or a value's `size: int32`.
                    set(s, StyleId::Keyword);
                    for (std::size_t k = s + 2; k < sig.size() && kindAt(k) != bob::RBracket; ++k) {
                        if (tok(k).kind == bob::KeywordSelector && kindAt(k + 1) == bob::Identifier) {
                            if (word(k + 1, L"type")) {
                                set(k + 1, StyleId::Keyword);
                            } else {
                                typeList(k + 1);
                            }
                        }
                    }
                } else if (word(s, L"requires") && next == bob::Identifier && kindAt(s + 2) == bob::LBrace) {
                    set(s, StyleId::Keyword);
                    set(s + 1, StyleId::Type);
                } else if (word(s, L"requires") && next == bob::KeywordSelector && kindAt(s + 2) == bob::Identifier) {
                    std::size_t end = s + 3;   // `requires T: ui.View {`; without the brace it can be a send to a `requires`
                    while (kindAt(end) == bob::Dot && kindAt(end + 1) == bob::Identifier) {
                        end += 2;
                    }
                    if (kindAt(end) == bob::LBrace) {
                        set(s, StyleId::Keyword);
                        typeList(s + 2);
                    }
                } else if (word(s, L"namespace") && next == bob::Identifier) {
                    set(s, StyleId::Keyword);
                } else if ((word(s, L"public") || word(s, L"readable") || word(s, L"private") || word(s, L"interface") || word(s, L"implementation") ||
                            word(s, L"error") || word(s, L"pre") || word(s, L"post")) &&
                           next == bob::LBrace) {
                    set(s, StyleId::Keyword);
                }
            }
            if (word(s, L"unsafe") && (word(s + 1, L"msg") || next == bob::LBrace || next == bob::LParen)) {
                set(s, StyleId::Keyword);
            } else if (word(s, L"msg") && (declStart(s) || (s > 0 && word(s - 1, L"unsafe"))) &&
                       (next == bob::Identifier || next == bob::KeywordSelector || next == bob::BinaryOperator)) {
                set(s, StyleId::Keyword);
                if (next != bob::KeywordSelector) {
                    set(s + 1, StyleId::Function);
                }
                msgLine = true;
            } else if ((word(s, L"inherits") || word(s, L"implements")) && next == bob::Identifier && s > 0 &&
                       tok(s - 1).kind == bob::Identifier) {
                set(s, StyleId::Keyword);
                typeList(s + 1);
            } else if (word(s, L"cFunction") && next == bob::LBrace) {
                set(s, StyleId::Keyword);
            }
        }
        for (std::size_t s = 0; s < sig.size(); ++s) {
            // A field or payload member: `name: Type` where a declaration starts.
            if (tok(s).kind == bob::KeywordSelector && declStart(s) && kindAt(s + 1) == bob::Identifier) {
                typeList(s + 1);
            }
            // A parameter's type in a msg line: (Type) or (name: Type).
            if (msgLine && tok(s).kind == bob::LParen) {
                const std::size_t t = kindAt(s + 1) == bob::KeywordSelector ? s + 2 : s + 1;
                if (kindAt(t) == bob::Identifier) {
                    typeList(t);
                }
            }
        }
    }
};

}  // namespace

const Language& bobLanguage() {
    static const BobLanguage language;
    return language;
}

}  // namespace lex
