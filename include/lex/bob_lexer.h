#pragma once
// bob lexer on top of lex::LexerBase, following bob's own lexer (bob repo, src/syntax/lexer, and docs/grammar.md
// "Lexical structure") token for token, so its kinds map one to one onto bobc --dump-tokens.
//
//  * Lossless and never fails. Whitespace is spaces and tabs only (as bob's); anything bob calls an unexpected
//    character (other whitespace, '~', a lone '@', non-ASCII outside strings and comments) is an Error token.
//  * Reserved words (return fail defer self super nil true false and or shl shr if else while for in loop break
//    continue case xor) are Reserved; nil / true / false are Constant class. Contextual words (class, msg, record,
//    module, ...) are plain Identifiers: they mean something only by position, which BobLanguage's styling and the
//    outline decide.
//  * An identifier immediately followed by ':' (not ":=") is one KeywordSelector token, "at:". A reserved word never
//    is: "fail:" is Reserved then Colon.
//  * Numbers as bob's: 123, 1_000, 0x7F, 0b1010, 3.25, 1e-9, suffixes i8..i128 / u8..u128 / r32 / r64 inside the token
//    (an integer with an r suffix is Real); three or more dotted integers are a Version (1.4.11). Bad suffixes,
//    out-of-range integers and hex/binary reals are flagged TokenFlag_Invalid.
//  * "..." strings and '...' characters, one line each, escapes \n \t \r \0 \\ \" \' \u{X..}; a bad escape is
//    TokenFlag_Invalid, a missing close quote TokenFlag_Unterminated. Interpolation "a \(x) b" splits as bob does:
//    StringHead '"a \(', the expression's tokens, StringMiddle ') b \(' or StringTail ') b"'. Parentheses inside each
//    \( ) are counted. An interpolation never crosses a line end.
//  * Comments: '#' to the end of the line, and '#{ ... }#' (not nested), which may span lines.
//  * splitAtNewlines: a block comment comes out one segment per line; LexState::mode says it is open. LexState::aux
//    holds the open interpolations of the current line (up to kMaxInterpolations deep, each counting up to 15
//    parentheses): it is empty at every line start.

#include "lexer_base.h"

#include <string>
#include <string_view>

namespace lex {

namespace bob {

enum Kind : TokenKind {
    Identifier = kind::FirstLanguage,
    KeywordSelector,   // "at:" (the colon included)
    Reserved,          // return, self, nil, and, ...
    Integer,
    Real,
    Version,
    String,
    StringHead,        // '"a \(' : a string up to its first interpolation
    StringMiddle,      // ') b \(' : between two interpolations
    StringTail,        // ') c"'   : after the last one
    Char,
    BinaryOperator,    // <= >= <> and + - * / % & | ^ < > = ?
    Assign,            // :=
    Arrow,             // ->
    Colon,
    Semicolon,
    Comma,
    Dot,
    LParen,
    RParen,
    LBrace,
    RBrace,
    LBracket,
    RBracket,
    AttributeOpen,     // @[
};

enum Mode : std::uint32_t {
    ModeCode = 0,
    InBlockComment = 1,
};

inline constexpr std::uint32_t kMaxInterpolations = 7;

bool isReservedWord(std::wstring_view word) noexcept;

// The name bobc --dump-tokens prints for a token ("identifier", "keywordSelector", "kwReturn", ...); "invalid" for an
// Error token or an unterminated literal (bob's lexer makes those invalid). Empty for trivia.
std::string dumpName(const Token& token, std::wstring_view text);

}  // namespace bob

class BobLexer : public LexerBase {
public:
    explicit BobLexer(std::wstring_view source, LexerOptions options = {}) noexcept;

protected:
    Scan scanToken() override;

private:
    Scan scanBlockComment(bool resumed);
    Scan scanNumber();
    Scan scanIdentifier();
    // At the opening '"', or at the ')' that closes an interpolation (continuation).
    Scan scanStringPart(bool continuation);
    Scan scanChar();
    Scan scanOperator();

    std::uint32_t interpolations() const noexcept { return state_.aux & 7u; }
    std::uint32_t topParens() const noexcept;
    void setTopParens(std::uint32_t count) noexcept;
    void pushInterpolation() noexcept;
    void popInterpolation() noexcept;
};

}  // namespace lex
