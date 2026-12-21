#include <lex/bob_lexer.h>

#include <cstdint>

namespace lex {

namespace bob {

namespace {

struct ReservedWord {
    std::wstring_view text;
    const char* dumpName;
};

constexpr ReservedWord kReserved[] = {
    {L"return", "kwReturn"}, {L"fail", "kwFail"},   {L"defer", "kwDefer"},     {L"self", "kwSelf"},
    {L"super", "kwSuper"},   {L"nil", "kwNil"},     {L"true", "kwTrue"},       {L"false", "kwFalse"},
    {L"and", "kwAnd"},       {L"or", "kwOr"},       {L"if", "kwIf"},           {L"else", "kwElse"},
    {L"while", "kwWhile"},   {L"for", "kwFor"},     {L"in", "kwIn"},           {L"loop", "kwLoop"},
    {L"break", "kwBreak"},   {L"continue", "kwContinue"}, {L"case", "kwCase"}, {L"shl", "kwShl"},
    {L"shr", "kwShr"},       {L"xor", "kwXor"},
};

const ReservedWord* findReserved(std::wstring_view word) noexcept {
    for (const ReservedWord& r : kReserved) {
        if (r.text == word) {
            return &r;
        }
    }
    return nullptr;
}

constexpr bool isDigit(wchar_t c) noexcept { return c >= L'0' && c <= L'9'; }
constexpr bool isIdentStart(wchar_t c) noexcept { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'_'; }
constexpr bool isIdentChar(wchar_t c) noexcept { return isIdentStart(c) || isDigit(c); }
constexpr bool isSpace(wchar_t c) noexcept { return c == L' ' || c == L'\t'; }

int hexValue(wchar_t c) noexcept {
    if (c >= L'0' && c <= L'9') {
        return c - L'0';
    }
    if (c >= L'a' && c <= L'f') {
        return c - L'a' + 10;
    }
    if (c >= L'A' && c <= L'F') {
        return c - L'A' + 10;
    }
    return -1;
}

bool isIntegerSuffix(std::wstring_view s) noexcept {
    return s == L"i8" || s == L"i16" || s == L"i32" || s == L"i64" || s == L"i128" || s == L"u8" || s == L"u16" ||
           s == L"u32" || s == L"u64" || s == L"u128";
}

bool isRealSuffix(std::wstring_view s) noexcept { return s == L"r32" || s == L"r64"; }

// bob's decodeNumber: false when bob reports the number. `isReal` as bob decides it (a point, an exponent or an r suffix).
bool numberIsValid(std::wstring_view text, bool& isReal) noexcept {
    unsigned base = 10;
    std::size_t i = 0;
    if (text.size() > 2 && text[0] == L'0' && (text[1] == L'x' || text[1] == L'X')) {
        base = 16;
        i = 2;
    } else if (text.size() > 2 && text[0] == L'0' && (text[1] == L'b' || text[1] == L'B')) {
        base = 2;
        i = 2;
    }
    bool sawPoint = false;
    bool sawExponent = false;
    bool anyDigit = false;
    bool overflow = false;
    std::uint64_t value = 0;
    const auto addDigit = [&](unsigned d) {
        anyDigit = true;
        if (sawPoint || sawExponent) {
            return;
        }
        if (value > (UINT64_MAX - d) / base) {
            overflow = true;
        }
        value = value * base + d;
    };
    for (; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c == L'_') {
            continue;
        }
        if (base == 16 && hexValue(c) >= 0) {
            addDigit(static_cast<unsigned>(hexValue(c)));
            continue;
        }
        if (base == 2 && (c == L'0' || c == L'1')) {
            addDigit(static_cast<unsigned>(c - L'0'));
            continue;
        }
        if (base == 10 && isDigit(c)) {
            addDigit(static_cast<unsigned>(c - L'0'));
            continue;
        }
        if (base == 10 && c == L'.' && !sawPoint && !sawExponent) {
            sawPoint = true;
            continue;
        }
        if (base == 10 && (c == L'e' || c == L'E') && !sawExponent && i + 1 < text.size() &&
            (isDigit(text[i + 1]) || text[i + 1] == L'+' || text[i + 1] == L'-')) {
            sawExponent = true;
            if (text[i + 1] == L'+' || text[i + 1] == L'-') {
                ++i;
            }
            continue;
        }
        break;
    }
    const std::wstring_view suffix = text.substr(i);
    isReal = sawPoint || sawExponent || isRealSuffix(suffix);
    if (!anyDigit) {
        return false;
    }
    if (!suffix.empty() && !isIntegerSuffix(suffix) && !isRealSuffix(suffix)) {
        return false;
    }
    if (isReal) {
        return base == 10 && !isIntegerSuffix(suffix);
    }
    return !overflow;
}

constexpr bool isHighSurrogate(wchar_t c) noexcept { return c >= 0xD800 && c <= 0xDBFF; }
constexpr bool isLowSurrogate(wchar_t c) noexcept { return c >= 0xDC00 && c <= 0xDFFF; }

// bob's decodeQuotedBody: false for a bad escape or a lone surrogate. `scalars` counts the decoded scalar values.
bool quotedBodyIsValid(std::wstring_view body, std::size_t& scalars) noexcept {
    scalars = 0;
    std::size_t i = 0;
    while (i < body.size()) {
        const wchar_t c = body[i];
        if (c != L'\\') {
            if (isHighSurrogate(c)) {
                if (i + 1 >= body.size() || !isLowSurrogate(body[i + 1])) {
                    return false;
                }
                i += 2;
            } else if (isLowSurrogate(c)) {
                return false;
            } else {
                ++i;
            }
            ++scalars;
            continue;
        }
        if (i + 1 >= body.size()) {
            return false;
        }
        const wchar_t e = body[i + 1];
        i += 2;
        switch (e) {
        case L'n':
        case L't':
        case L'r':
        case L'0':
        case L'\\':
        case L'"':
        case L'\'':
            break;
        case L'u': {
            if (i >= body.size() || body[i] != L'{') {
                return false;
            }
            ++i;
            std::uint32_t value = 0;
            std::size_t digits = 0;
            while (i < body.size() && body[i] != L'}') {
                const int h = hexValue(body[i]);
                if (h < 0 || digits >= 6) {
                    return false;
                }
                value = value * 16 + static_cast<std::uint32_t>(h);
                ++digits;
                ++i;
            }
            if (i >= body.size() || digits == 0) {
                return false;
            }
            ++i;
            if (value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
                return false;
            }
            break;
        }
        default:
            return false;
        }
        ++scalars;
    }
    return true;
}

}  // namespace

bool isReservedWord(std::wstring_view word) noexcept { return findReserved(word) != nullptr; }

std::string dumpName(const Token& token, std::wstring_view text) {
    if (token.cls == TokenClass::Whitespace || token.cls == TokenClass::Newline || token.cls == TokenClass::Comment) {
        return {};
    }
    if (token.kind == kind::Error || token.has(TokenFlag_Unterminated)) {
        return "invalid";
    }
    switch (token.kind) {
    case Identifier: return "identifier";
    case KeywordSelector: return "keywordSelector";
    case Reserved: {
        const ReservedWord* r = findReserved(text.substr(token.offset, token.length));
        return r != nullptr ? r->dumpName : "invalid";
    }
    case Integer: return "integerLiteral";
    case Real: return "realLiteral";
    case Version: return "versionLiteral";
    case String: return "stringLiteral";
    case StringHead: return "stringHead";
    case StringMiddle: return "stringMiddle";
    case StringTail: return "stringTail";
    case Char: return "charLiteral";
    case BinaryOperator: return "binaryOperator";
    case Assign: return "assign";
    case Arrow: return "arrow";
    case Colon: return "colon";
    case Semicolon: return "semicolon";
    case Comma: return "comma";
    case Dot: return "dot";
    case LParen: return "leftParen";
    case RParen: return "rightParen";
    case LBrace: return "leftBrace";
    case RBrace: return "rightBrace";
    case LBracket: return "leftBracket";
    case RBracket: return "rightBracket";
    case AttributeOpen: return "attributeOpen";
    default: return "invalid";
    }
}

}  // namespace bob

using namespace bob;   // the character helpers above

BobLexer::BobLexer(std::wstring_view source, LexerOptions options) noexcept : LexerBase(source, options) {}

std::uint32_t BobLexer::topParens() const noexcept {
    const std::uint32_t depth = interpolations();
    return depth == 0 ? 0 : (state_.aux >> (3 + 4 * (depth - 1))) & 15u;
}

void BobLexer::setTopParens(std::uint32_t count) noexcept {
    const std::uint32_t depth = interpolations();
    if (depth == 0) {
        return;
    }
    const std::uint32_t shift = 3 + 4 * (depth - 1);
    state_.aux = (state_.aux & ~(15u << shift)) | ((count > 15 ? 15u : count) << shift);
}

void BobLexer::pushInterpolation() noexcept {
    const std::uint32_t depth = interpolations();
    if (depth < bob::kMaxInterpolations) {
        state_.aux = (state_.aux & ~7u) | (depth + 1);
        setTopParens(0);
    }
}

void BobLexer::popInterpolation() noexcept {
    const std::uint32_t depth = interpolations();
    if (depth > 0) {
        setTopParens(0);
        state_.aux = (state_.aux & ~7u) | (depth - 1);
    }
}

LexerBase::Scan BobLexer::scanToken() {
    if (pos() == checkpoint().lineStart) {
        state_.aux = 0;   // bob ends every interpolation at a line end
    }
    if (state_.mode == bob::InBlockComment) {
        return scanBlockComment(true);
    }
    const wchar_t c = cur();
    if (isSpace(c)) {
        acceptWhile(isSpace);
        return {kind::Whitespace, TokenClass::Whitespace};
    }
    if (c == 0xFEFF && pos() == 0) {
        advance();   // a byte order mark: whitespace to bob
        return {kind::Whitespace, TokenClass::Whitespace};
    }
    if (c == L'#') {
        if (peekAt(1) == L'{') {
            return scanBlockComment(false);
        }
        while (!atEnd() && !atNewline()) {
            advance();
        }
        return {kind::LineComment, TokenClass::Comment};
    }
    if (isDigit(c)) {
        return scanNumber();
    }
    if (isIdentStart(c)) {
        return scanIdentifier();
    }
    switch (c) {
    case L'"':
        return scanStringPart(false);
    case L'\'':
        return scanChar();
    case L':':
        advance();
        if (accept(L'=')) {
            return {bob::Assign, TokenClass::Operator};
        }
        return {bob::Colon, TokenClass::Punctuation};
    case L';':
        advance();
        return {bob::Semicolon, TokenClass::Punctuation};
    case L',':
        advance();
        return {bob::Comma, TokenClass::Punctuation};
    case L'.':
        advance();
        return {bob::Dot, TokenClass::Punctuation};
    case L'(':
        advance();
        if (interpolations() > 0) {
            setTopParens(topParens() + 1);
        }
        return {bob::LParen, TokenClass::Punctuation};
    case L')':
        if (interpolations() > 0) {
            if (topParens() == 0) {
                popInterpolation();
                return scanStringPart(true);
            }
            setTopParens(topParens() - 1);
        }
        advance();
        return {bob::RParen, TokenClass::Punctuation};
    case L'{':
        advance();
        return {bob::LBrace, TokenClass::Punctuation};
    case L'}':
        advance();
        return {bob::RBrace, TokenClass::Punctuation};
    case L'[':
        advance();
        return {bob::LBracket, TokenClass::Punctuation};
    case L']':
        advance();
        return {bob::RBracket, TokenClass::Punctuation};
    case L'@':
        advance();
        if (accept(L'[')) {
            return {bob::AttributeOpen, TokenClass::Punctuation};
        }
        return {kind::Error, TokenClass::Error};
    default:
        break;
    }
    if (std::wstring_view(L"+-*/%&|^<>=~?").find(c) != std::wstring_view::npos) {
        return scanOperator();
    }
    // Unexpected: one character (a surrogate pair is one).
    advance();
    if (isHighSurrogate(c) && isLowSurrogate(cur())) {
        advance();
    }
    return {kind::Error, TokenClass::Error};
}

LexerBase::Scan BobLexer::scanBlockComment(bool resumed) {
    std::uint8_t flags = resumed ? TokenFlag_Resumed : TokenFlag_None;
    if (!resumed) {
        advanceBy(2);   // "#{"
    }
    if (consumeThrough(L"}#")) {
        state_.mode = bob::ModeCode;
        return {kind::BlockComment, TokenClass::Comment, flags};
    }
    state_.mode = bob::InBlockComment;
    flags |= atEnd() ? TokenFlag_Unterminated : TokenFlag_Continued;
    return {kind::BlockComment, TokenClass::Comment, flags};
}

LexerBase::Scan BobLexer::scanNumber() {
    const std::size_t begin = pos();
    TokenKind k = bob::Integer;
    if (cur() == L'0' && (peekAt(1) == L'x' || peekAt(1) == L'X')) {
        advanceBy(2);
        acceptWhile([](wchar_t c) { return hexValue(c) >= 0 || c == L'_'; });
    } else if (cur() == L'0' && (peekAt(1) == L'b' || peekAt(1) == L'B')) {
        advanceBy(2);
        acceptWhile([](wchar_t c) { return c == L'0' || c == L'1' || c == L'_'; });
    } else {
        acceptWhile([](wchar_t c) { return isDigit(c) || c == L'_'; });
        if (cur() == L'.' && isDigit(peekAt(1))) {
            k = bob::Real;
            advance();
            acceptWhile([](wchar_t c) { return isDigit(c) || c == L'_'; });
            if (cur() == L'.' && isDigit(peekAt(1))) {
                k = bob::Version;
                while (cur() == L'.' && isDigit(peekAt(1))) {
                    advance();
                    acceptWhile(isDigit);
                }
            }
        }
        if (k != bob::Version && (cur() == L'e' || cur() == L'E') &&
            (isDigit(peekAt(1)) || ((peekAt(1) == L'+' || peekAt(1) == L'-') && isDigit(peekAt(2))))) {
            k = bob::Real;
            advanceBy(2);
            acceptWhile(isDigit);
        }
    }
    if (k == bob::Version) {
        return {k, TokenClass::Number};
    }
    acceptWhile(isIdentChar);
    bool isReal = false;
    if (!numberIsValid(source().substr(begin, pos() - begin), isReal)) {
        return {k, TokenClass::Number, TokenFlag_Invalid};
    }
    return {isReal ? static_cast<TokenKind>(bob::Real) : k, TokenClass::Number};
}

LexerBase::Scan BobLexer::scanIdentifier() {
    const std::size_t begin = pos();
    acceptWhile(isIdentChar);
    const std::wstring_view word = source().substr(begin, pos() - begin);
    if (word == L"nil" || word == L"true" || word == L"false") {
        return {bob::Reserved, TokenClass::Constant};
    }
    if (bob::isReservedWord(word)) {
        return {bob::Reserved, TokenClass::Keyword};
    }
    if (cur() == L':' && peekAt(1) != L'=') {
        advance();
        return {bob::KeywordSelector, TokenClass::Identifier};
    }
    return {bob::Identifier, TokenClass::Identifier};
}

LexerBase::Scan BobLexer::scanStringPart(bool continuation) {
    const std::size_t begin = pos();
    advance();   // '"' or ')'
    bool terminated = false;
    bool opens = false;
    while (!atEnd() && !atNewline()) {
        const wchar_t c = cur();
        if (c == L'\\' && peekAt(1) == L'(') {
            advanceBy(2);
            opens = true;
            break;
        }
        if (c == L'\\') {
            advance();
            if (!atEnd() && !atNewline()) {
                advance();
            }
            continue;
        }
        advance();
        if (c == L'"') {
            terminated = true;
            break;
        }
    }
    TokenKind k = bob::String;
    if (opens) {
        k = continuation ? bob::StringMiddle : bob::StringHead;
        pushInterpolation();
    } else if (continuation) {
        k = bob::StringTail;
    }
    if (!terminated && !opens) {
        return {k, TokenClass::String, TokenFlag_Unterminated};
    }
    const std::size_t bodyBegin = begin + 1;
    const std::size_t bodyEnd = pos() - (opens ? 2 : 1);
    std::size_t scalars = 0;
    if (!quotedBodyIsValid(source().substr(bodyBegin, bodyEnd - bodyBegin), scalars)) {
        return {k, TokenClass::String, TokenFlag_Invalid};
    }
    return {k, TokenClass::String};
}

LexerBase::Scan BobLexer::scanChar() {
    const std::size_t begin = pos();
    advance();   // '\''
    bool terminated = false;
    while (!atEnd() && !atNewline()) {
        const wchar_t c = cur();
        if (c == L'\\') {
            advance();
            if (!atEnd() && !atNewline()) {
                advance();
            }
            continue;
        }
        advance();
        if (c == L'\'') {
            terminated = true;
            break;
        }
    }
    if (!terminated) {
        return {bob::Char, TokenClass::String, TokenFlag_Unterminated};
    }
    std::size_t scalars = 0;
    if (!quotedBodyIsValid(source().substr(begin + 1, pos() - begin - 2), scalars) || scalars != 1) {
        return {bob::Char, TokenClass::String, TokenFlag_Invalid};
    }
    return {bob::Char, TokenClass::String};
}

LexerBase::Scan BobLexer::scanOperator() {
    if (accept(L"->")) {
        return {bob::Arrow, TokenClass::Operator};
    }
    if (accept(L"<=") || accept(L">=") || accept(L"<>")) {
        return {bob::BinaryOperator, TokenClass::Operator};
    }
    const wchar_t c = advance();
    if (c == L'~') {
        return {kind::Error, TokenClass::Error};
    }
    return {bob::BinaryOperator, TokenClass::Operator};
}

}  // namespace lex
