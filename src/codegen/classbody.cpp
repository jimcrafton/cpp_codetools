#include "cpptools_codegen/classbody.h"

#include <algorithm>

#include <cstdlib>

namespace cpptools_codegen {

namespace {

bool isIdentStart(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || u == '_' || u >= 0x80;
}

bool isIdentChar(char c) {
    return isIdentStart(c) || (c >= '0' && c <= '9');
}

bool isBlank(char c) {
    return c == ' ' || c == '\t' || c == '\f' || c == '\v';
}

const char* const kTwoCharPuncts[] = { "::", "->", "==", "!=", "<=", ">=", "&&", "||", "++", "--", "+=", "-=",
                                       "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "##" };

// Text of a token.
std::string textOf(const std::string& text, const SourceToken& token) {
    return text.substr(token.begin, token.end - token.begin);
}

bool is(const std::string& text, const SourceToken& token, const char* value) {
    const std::size_t length = token.end - token.begin;
    return text.compare(token.begin, length, value) == 0 && value[length] == '\0';
}

bool isAllCaps(const std::string& word) {
    bool letter = false;
    for (char c : word) {
        if (c >= 'A' && c <= 'Z') {
            letter = true;
        } else if (!(c == '_' || (c >= '0' && c <= '9'))) {
            return false;
        }
    }
    return letter && word.size() > 1;
}

bool isTypeWord(const std::string& word) {
    static const char* const words[] = { "void", "int", "char", "bool", "short", "long", "float", "double", "unsigned",
                                         "signed", "auto", "const", "volatile", "decltype", "alignas", "noexcept",
                                         "sizeof", "__declspec", "__attribute__", "return", "static_assert", "wchar_t",
                                         "char8_t", "char16_t", "char32_t", "throw" };
    for (const char* w : words) {
        if (word == w) {
            return true;
        }
    }
    return false;
}

// Index of the token that closes the group opened at `open` (`(`, `[`, `{`), or tokens.size().
std::size_t matching(const std::string& text, const std::vector<SourceToken>& tokens, std::size_t open) {
    int depth = 0;
    for (std::size_t i = open; i < tokens.size(); ++i) {
        const SourceToken& t = tokens[i];
        if (t.kind != SourceToken::Kind::Punct) {
            continue;
        }
        const char c = text[t.begin];
        if (t.end - t.begin == 1 && (c == '(' || c == '[' || c == '{')) {
            ++depth;
        } else if (t.end - t.begin == 1 && (c == ')' || c == ']' || c == '}')) {
            --depth;
            if (depth == 0) {
                return i;
            }
        }
    }
    return tokens.size();
}

// The matching '>' of a '<' at `open`, counting '>>' as two; tokens.size() if none before a ';', '{' or '}'.
std::size_t matchingAngle(const std::string& text, const std::vector<SourceToken>& tokens, std::size_t open) {
    int depth = 0;
    for (std::size_t i = open; i < tokens.size(); ++i) {
        const SourceToken& t = tokens[i];
        if (t.kind != SourceToken::Kind::Punct) {
            continue;
        }
        if (is(text, t, "<")) {
            ++depth;
        } else if (is(text, t, ">")) {
            --depth;
        } else if (is(text, t, ">>")) {
            depth -= 2;
        } else if (is(text, t, "(") || is(text, t, "[")) {
            i = matching(text, tokens, i);
            continue;
        } else if (is(text, t, ";") || is(text, t, "{") || is(text, t, "}")) {
            return tokens.size();
        }
        if (depth <= 0) {
            return i;
        }
    }
    return tokens.size();
}

std::size_t lineStartOf(const std::string& text, std::size_t offset) {
    while (offset > 0 && text[offset - 1] != '\n') {
        --offset;
    }
    return offset;
}

bool onlyBlanksBefore(const std::string& text, std::size_t offset) {
    const std::size_t start = lineStartOf(text, offset);
    for (std::size_t i = start; i < offset; ++i) {
        if (!isBlank(text[i])) {
            return false;
        }
    }
    return true;
}

// Past the newline ending the line `offset` is on, if only blanks come before it; else `offset`.
std::size_t pastLineEnd(const std::string& text, std::size_t offset) {
    std::size_t i = offset;
    while (i < text.size() && isBlank(text[i])) {
        ++i;
    }
    if (i < text.size() && text[i] == '\r') {
        ++i;
    }
    if (i < text.size() && text[i] == '\n') {
        return i + 1;
    }
    if (i >= text.size()) {
        return text.size();
    }
    return offset;
}

std::string leadingBlanks(const std::string& text, std::size_t offset) {
    const std::size_t start = lineStartOf(text, offset);
    std::size_t i = start;
    while (i < offset && isBlank(text[i])) {
        ++i;
    }
    return text.substr(start, i - start);
}

// Whether a blank line lies between two offsets (a line holding nothing but blanks).
bool blankLineBetween(const std::string& text, std::size_t from, std::size_t to) {
    std::size_t newlines = 0;
    for (std::size_t i = from; i < to && i < text.size(); ++i) {
        if (text[i] == '\n') {
            ++newlines;
        }
    }
    return newlines > 1;
}

std::size_t nextCode(const std::vector<SourceToken>& tokens, std::size_t i, std::size_t limit) {
    while (i < limit && tokens[i].kind == SourceToken::Kind::Comment) {
        ++i;
    }
    return i;
}

// Fills a declaration item's kind and names from its tokens [s, e] (code tokens only).
void classify(const std::string& text, const std::vector<SourceToken>& tokens, std::size_t s, std::size_t e,
              ClassItem& item) {
    std::vector<std::size_t> code;
    for (std::size_t i = s; i <= e && i < tokens.size(); ++i) {
        if (tokens[i].kind != SourceToken::Kind::Comment) {
            code.push_back(i);
        }
    }
    std::size_t k = 0;
    // Leading attributes, template<...>, alignas(...).
    while (k < code.size()) {
        const SourceToken& t = tokens[code[k]];
        if (is(text, t, "[") && k + 1 < code.size() && is(text, tokens[code[k + 1]], "[")) {
            const std::size_t close = matching(text, tokens, code[k]);
            while (k < code.size() && code[k] <= close) {
                ++k;
            }
        } else if (is(text, t, "template") && k + 1 < code.size() && is(text, tokens[code[k + 1]], "<")) {
            const std::size_t close = matchingAngle(text, tokens, code[k + 1]);
            while (k < code.size() && code[k] <= close) {
                ++k;
            }
        } else {
            break;
        }
    }
    if (k >= code.size()) {
        item.kind = ClassItem::Kind::Other;
        return;
    }
    const std::string first = textOf(text, tokens[code[k]]);
    item.line = tokens[code[k]].line;
    if (first == "friend") {
        item.kind = ClassItem::Kind::Other;
        item.isFriend = true;
        for (std::size_t j = k + 1; j < code.size(); ++j) {
            if (is(text, tokens[code[j]], "(") && tokens[code[j - 1]].kind == SourceToken::Kind::Identifier) {
                item.name = textOf(text, tokens[code[j - 1]]);   // a friend function
                return;
            }
        }
        for (std::size_t j = code.size(); j > k; --j) {
            const SourceToken& t = tokens[code[j - 1]];
            if (t.kind == SourceToken::Kind::Identifier) {
                item.name = textOf(text, t);
                break;
            }
        }
        return;
    }
    if (first == "using" || first == "typedef" || first == "static_assert" || first == "enum" || first == "namespace") {
        item.kind = ClassItem::Kind::Other;
        return;
    }
    bool hasBrace = false;
    for (std::size_t j = k; j < code.size(); ++j) {
        if (is(text, tokens[code[j]], "{")) {
            hasBrace = true;
        }
    }
    if ((first == "class" || first == "struct" || first == "union") && hasBrace) {
        item.kind = ClassItem::Kind::Other;
        return;
    }

    // A function: the first top-level '(' (outside <...>) before any top-level '=' or '{', after a name.
    int angle = 0;
    for (std::size_t j = k; j < code.size(); ++j) {
        const SourceToken& t = tokens[code[j]];
        if (t.kind != SourceToken::Kind::Punct) {
            continue;
        }
        if (is(text, t, "<") && j > k && (tokens[code[j - 1]].kind == SourceToken::Kind::Identifier)) {
            ++angle;
            continue;
        }
        if (angle > 0 && is(text, t, ">")) {
            --angle;
            continue;
        }
        if (angle > 0 && is(text, t, ">>")) {
            angle -= 2;
            if (angle < 0) {
                angle = 0;
            }
            continue;
        }
        if (angle > 0) {
            if (is(text, t, "(") || is(text, t, "[")) {
                const std::size_t close = matching(text, tokens, code[j]);
                while (j + 1 < code.size() && code[j + 1] <= close) {
                    ++j;
                }
            }
            continue;
        }
        if (is(text, t, "=") || is(text, t, "{") || is(text, t, ";") || is(text, t, ",")) {
            break;
        }
        if (is(text, t, "[")) {
            const std::size_t close = matching(text, tokens, code[j]);
            while (j + 1 < code.size() && code[j + 1] <= close) {
                ++j;
            }
            continue;
        }
        if (!is(text, t, "(")) {
            continue;
        }
        if (j == k) {
            break;
        }
        // operator...: the name runs from `operator` to this '(' (or past "()" for operator()).
        std::size_t op = code.size();
        for (std::size_t m = k; m < j; ++m) {
            if (is(text, tokens[code[m]], "operator")) {
                op = m;
            }
        }
        std::size_t paren = j;
        if (op < code.size()) {
            if (op + 1 == j && j + 2 < code.size() && is(text, tokens[code[j + 1]], ")") &&
                is(text, tokens[code[j + 2]], "(")) {
                paren = j + 2;
            }
            std::string name;
            for (std::size_t m = op; m < paren; ++m) {
                name += textOf(text, tokens[code[m]]);
                if (m == op && paren > op + 1 && tokens[code[op + 1]].kind == SourceToken::Kind::Identifier) {
                    name += ' ';   // operator bool
                }
            }
            item.name = name;
            item.nameBegin = tokens[code[op]].begin;
            item.nameEnd = tokens[code[paren - 1]].end;
            item.line = tokens[code[op]].line;
        } else {
            const SourceToken& before = tokens[code[j - 1]];
            if (before.kind != SourceToken::Kind::Identifier || isTypeWord(textOf(text, before))) {
                break;   // a function pointer, or a type's own parentheses: a field
            }
            item.name = textOf(text, before);
            item.nameBegin = before.begin;
            item.nameEnd = before.end;
            item.line = before.line;
            if (j >= 2 && is(text, tokens[code[j - 2]], "~")) {
                item.name = "~" + item.name;
                item.nameBegin = tokens[code[j - 2]].begin;
            }
        }
        item.kind = ClassItem::Kind::Method;
        item.parenOpen = tokens[code[paren]].begin;
        const std::size_t close = matching(text, tokens, code[paren]);
        item.parenClose = close < tokens.size() ? tokens[close].begin : item.parenOpen;
        // A body: a top-level '{' after the parameters (a constructor's initializer list skipped).
        bool inInit = false;
        for (std::size_t m = paren; m < code.size(); ++m) {
            if (code[m] <= close) {
                continue;
            }
            const SourceToken& u = tokens[code[m]];
            if (is(text, u, "=")) {
                break;
            }
            if (is(text, u, ":")) {
                inInit = true;
                continue;
            }
            if (is(text, u, "(") || is(text, u, "[")) {
                const std::size_t c = matching(text, tokens, code[m]);
                while (m + 1 < code.size() && code[m + 1] <= c) {
                    ++m;
                }
                continue;
            }
            if (is(text, u, "{")) {
                const SourceToken& prev = tokens[code[m - 1]];
                if (inInit && (prev.kind == SourceToken::Kind::Identifier || is(text, prev, ">"))) {
                    const std::size_t c = matching(text, tokens, code[m]);
                    while (m + 1 < code.size() && code[m + 1] <= c) {
                        ++m;
                    }
                    continue;
                }
                item.hasBody = true;
                item.bodyOpen = u.begin;
                break;
            }
        }
        return;
    }

    // A field: the identifier before the first top-level '=', '{', '[', ':', ';' or ',' of each declarator.
    item.kind = ClassItem::Kind::Field;
    angle = 0;
    bool wantName = true;
    for (std::size_t j = k; j < code.size(); ++j) {
        const SourceToken& t = tokens[code[j]];
        if (t.kind != SourceToken::Kind::Punct) {
            continue;
        }
        if (is(text, t, "<") && j > k && tokens[code[j - 1]].kind == SourceToken::Kind::Identifier && wantName) {
            ++angle;
            continue;
        }
        if (angle > 0) {
            if (is(text, t, ">")) {
                --angle;
            } else if (is(text, t, ">>")) {
                angle = angle >= 2 ? angle - 2 : 0;
            } else if (is(text, t, "(") || is(text, t, "[")) {
                const std::size_t close = matching(text, tokens, code[j]);
                while (j + 1 < code.size() && code[j + 1] <= close) {
                    ++j;
                }
            }
            continue;
        }
        const bool stop = is(text, t, "=") || is(text, t, "{") || is(text, t, "[") || is(text, t, ":") ||
                          is(text, t, ";") || is(text, t, ",");
        if (is(text, t, "(") && j + 1 < code.size() && (is(text, tokens[code[j + 1]], "*") || is(text, tokens[code[j + 1]], "&"))) {
            // void (*fp)(int): the name is inside.
            for (std::size_t m = j + 1; m < code.size(); ++m) {
                if (tokens[code[m]].kind == SourceToken::Kind::Identifier) {
                    if (wantName) {
                        item.names.push_back(textOf(text, tokens[code[m]]));
                        item.nameBegin = item.names.size() == 1 ? tokens[code[m]].begin : item.nameBegin;
                        item.nameEnd = item.names.size() == 1 ? tokens[code[m]].end : item.nameEnd;
                        item.line = item.names.size() == 1 ? tokens[code[m]].line : item.line;
                        wantName = false;
                    }
                    break;
                }
            }
            const std::size_t close = matching(text, tokens, code[j]);
            while (j + 1 < code.size() && code[j + 1] <= close) {
                ++j;
            }
            continue;
        }
        if (stop && wantName && j > k && tokens[code[j - 1]].kind == SourceToken::Kind::Identifier) {
            const SourceToken& name = tokens[code[j - 1]];
            item.names.push_back(textOf(text, name));
            if (item.names.size() == 1) {
                item.nameBegin = name.begin;
                item.nameEnd = name.end;
                item.line = name.line;
            }
            wantName = false;
        }
        if (is(text, t, "{") || is(text, t, "(") || is(text, t, "[")) {
            const std::size_t close = matching(text, tokens, code[j]);
            while (j + 1 < code.size() && code[j + 1] <= close) {
                ++j;
            }
            continue;
        }
        if (is(text, t, ",")) {
            wantName = true;
        }
    }
    if (!item.names.empty()) {
        item.name = item.names.front();
    } else {
        item.kind = ClassItem::Kind::Other;
    }
}

} // namespace

std::vector<SourceToken> tokenizeCpp(const std::string& text, std::size_t begin, std::size_t end) {
    if (end > text.size()) {
        end = text.size();
    }
    std::vector<SourceToken> tokens;
    std::size_t line = 1;
    for (std::size_t i = 0; i < begin && i < text.size(); ++i) {
        if (text[i] == '\n') {
            ++line;
        }
    }
    bool lineStart = onlyBlanksBefore(text, begin);
    std::size_t i = begin;
    auto push = [&](SourceToken::Kind kind, std::size_t from, std::size_t to, std::size_t atLine) {
        SourceToken t;
        t.kind = kind;
        t.begin = from;
        t.end = to;
        t.line = atLine;
        tokens.push_back(t);
    };
    auto countLines = [&](std::size_t from, std::size_t to) {
        for (std::size_t j = from; j < to; ++j) {
            if (text[j] == '\n') {
                ++line;
            }
        }
    };
    while (i < end) {
        const char c = text[i];
        if (c == '\n') {
            ++line;
            ++i;
            lineStart = true;
            continue;
        }
        if (isBlank(c) || c == '\r') {
            ++i;
            continue;
        }
        if (c == '\\' && i + 1 < end && (text[i + 1] == '\n' || text[i + 1] == '\r')) {
            ++i;   // a splice
            continue;
        }
        const std::size_t from = i;
        const std::size_t atLine = line;
        if (c == '/' && i + 1 < end && text[i + 1] == '/') {
            while (i < end && text[i] != '\n') {
                if (text[i] == '\\' && i + 1 < end && text[i + 1] == '\n') {
                    ++line;
                    i += 2;
                    continue;
                }
                ++i;
            }
            std::size_t to = i;
            if (to > from && text[to - 1] == '\r') {
                --to;
            }
            push(SourceToken::Kind::Comment, from, to, atLine);
            continue;
        }
        if (c == '/' && i + 1 < end && text[i + 1] == '*') {
            const std::size_t close = text.find("*/", i + 2);
            const std::size_t to = close == std::string::npos || close + 2 > end ? end : close + 2;
            countLines(i, to);
            i = to;
            push(SourceToken::Kind::Comment, from, to, atLine);
            lineStart = false;
            continue;
        }
        if (c == '#' && lineStart) {
            while (i < end && text[i] != '\n') {
                if (text[i] == '\\' && i + 1 < end && (text[i + 1] == '\n' || (text[i + 1] == '\r' && i + 2 < end && text[i + 2] == '\n'))) {
                    i += text[i + 1] == '\r' ? 3 : 2;
                    ++line;
                    continue;
                }
                ++i;
            }
            std::size_t to = i;
            if (to > from && text[to - 1] == '\r') {
                --to;
            }
            push(SourceToken::Kind::Directive, from, to, atLine);
            continue;
        }
        lineStart = false;
        if (isIdentStart(c)) {
            while (i < end && isIdentChar(text[i])) {
                ++i;
            }
            const std::string word = text.substr(from, i - from);
            const bool rawPrefix = word == "R" || word == "u8R" || word == "uR" || word == "UR" || word == "LR";
            const bool strPrefix = word == "u8" || word == "u" || word == "U" || word == "L";
            if (rawPrefix && i < end && text[i] == '"') {
                const std::size_t paren = text.find('(', i);
                if (paren != std::string::npos && paren < end) {
                    const std::string delim = ")" + text.substr(i + 1, paren - i - 1) + "\"";
                    const std::size_t close = text.find(delim, paren);
                    const std::size_t to = close == std::string::npos || close + delim.size() > end ? end : close + delim.size();
                    countLines(i, to);
                    i = to;
                    push(SourceToken::Kind::String, from, to, atLine);
                    continue;
                }
            }
            if (strPrefix && i < end && (text[i] == '"' || text[i] == '\'')) {
                // falls through to the literal below, starting at the quote
            } else {
                push(SourceToken::Kind::Identifier, from, i, atLine);
                continue;
            }
        }
        if (text[i] == '"' || text[i] == '\'') {
            const char quote = text[i];
            ++i;
            while (i < end && text[i] != quote && text[i] != '\n') {
                if (text[i] == '\\' && i + 1 < end) {
                    ++i;
                }
                ++i;
            }
            if (i < end && text[i] == quote) {
                ++i;
            }
            while (i < end && isIdentChar(text[i])) {
                ++i;   // a user-defined suffix
            }
            push(quote == '"' ? SourceToken::Kind::String : SourceToken::Kind::Char, from, i, atLine);
            continue;
        }
        if ((c >= '0' && c <= '9') || (c == '.' && i + 1 < end && text[i + 1] >= '0' && text[i + 1] <= '9')) {
            while (i < end) {
                const char d = text[i];
                if ((d == '+' || d == '-') && (text[i - 1] == 'e' || text[i - 1] == 'E' || text[i - 1] == 'p' || text[i - 1] == 'P')) {
                    ++i;
                } else if (isIdentChar(d) || d == '.' || d == '\'') {
                    ++i;
                } else {
                    break;
                }
            }
            push(SourceToken::Kind::Number, from, i, atLine);
            continue;
        }
        std::size_t length = 1;
        if (c == '.' && i + 2 < end && text[i + 1] == '.' && text[i + 2] == '.') {
            length = 3;
        } else if (i + 1 < end) {
            for (const char* two : kTwoCharPuncts) {
                if (text[i] == two[0] && text[i + 1] == two[1]) {
                    length = 2;
                    break;
                }
            }
        }
        i += length;
        push(SourceToken::Kind::Punct, from, i, atLine);
    }
    return tokens;
}

int ClassBody::find(const std::string& name, std::size_t line, bool methods) const {
    int best = -1;
    std::size_t bestDistance = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const ClassItem& item = items[i];
        const bool kindOk = methods ? item.kind == ClassItem::Kind::Method : item.kind == ClassItem::Kind::Field;
        if (!kindOk) {
            continue;
        }
        bool named = item.name == name;
        for (const std::string& other : item.names) {
            named = named || other == name;
        }
        if (!named) {
            continue;
        }
        const std::size_t distance = line == 0 ? 0 : (item.line > line ? item.line - line : line - item.line);
        if (best < 0 || distance < bestDistance) {
            best = static_cast<int>(i);
            bestDistance = distance;
        }
    }
    return best;
}

ClassBody scanClass(const std::string& text, const std::string& className, std::size_t lineHint) {
    ClassBody body;
    body.newline = newlineOf(text);
    const std::vector<SourceToken> tokens = tokenizeCpp(text);
    std::size_t bestOpen = tokens.size();
    std::size_t bestKeyword = 0;
    std::size_t bestDistance = 0;
    for (std::size_t k = 0; k < tokens.size(); ++k) {
        const SourceToken& t = tokens[k];
        if (t.kind != SourceToken::Kind::Identifier || !(is(text, t, "class") || is(text, t, "struct") || is(text, t, "union"))) {
            continue;
        }
        if (k > 0 && (is(text, tokens[k - 1], "friend") || is(text, tokens[k - 1], "enum"))) {
            continue;
        }
        // class [[attr]] EXPORT Name [final] [: bases] {
        std::size_t j = k + 1;
        std::size_t open = tokens.size();
        while (j < tokens.size()) {
            const SourceToken& u = tokens[j];
            if (u.kind == SourceToken::Kind::Comment) {
                ++j;
                continue;
            }
            if (is(text, u, "[") || (u.kind == SourceToken::Kind::Identifier && j + 1 < tokens.size() &&
                                     is(text, tokens[j + 1], "(") && !is(text, u, className.c_str()))) {
                j = matching(text, tokens, is(text, u, "[") ? j : j + 1) + 1;
                continue;
            }
            if (u.kind == SourceToken::Kind::Identifier && is(text, u, className.c_str())) {
                std::size_t m = j + 1;
                while (m < tokens.size() && tokens[m].kind == SourceToken::Kind::Comment) {
                    ++m;
                }
                if (m < tokens.size() && is(text, tokens[m], "final")) {
                    ++m;
                }
                if (m < tokens.size() && is(text, tokens[m], "{")) {
                    open = m;
                } else if (m < tokens.size() && is(text, tokens[m], ":")) {
                    for (std::size_t n = m + 1; n < tokens.size(); ++n) {
                        if (is(text, tokens[n], ";") || is(text, tokens[n], "}")) {
                            break;
                        }
                        if (is(text, tokens[n], "(")) {
                            n = matching(text, tokens, n);
                            continue;
                        }
                        if (is(text, tokens[n], "{")) {
                            open = n;
                            break;
                        }
                    }
                }
                break;
            }
            if (u.kind == SourceToken::Kind::Identifier) {
                ++j;   // an export macro
                continue;
            }
            break;
        }
        if (open >= tokens.size()) {
            continue;
        }
        const std::size_t distance = lineHint == 0 ? 0 : (t.line > lineHint ? t.line - lineHint : lineHint - t.line);
        if (bestOpen >= tokens.size() || distance < bestDistance) {
            bestOpen = open;
            bestKeyword = k;
            bestDistance = distance;
        }
    }
    if (bestOpen >= tokens.size()) {
        return body;
    }
    const std::size_t closeIndex = matching(text, tokens, bestOpen);
    if (closeIndex >= tokens.size()) {
        return body;
    }
    body.found = true;
    body.isStruct = !is(text, tokens[bestKeyword], "class");
    body.keyword = tokens[bestKeyword].begin;
    body.open = tokens[bestOpen].begin;
    body.close = tokens[closeIndex].begin;
    body.closeLineStart = onlyBlanksBefore(text, body.close) ? lineStartOf(text, body.close) : body.close;
    body.classIndent = leadingBlanks(text, body.keyword);
    body.templateStart = body.keyword;
    {
        std::size_t k = bestKeyword;
        while (k > 0 && tokens[k - 1].kind == SourceToken::Kind::Comment) {
            --k;
        }
        if (k > 0 && (is(text, tokens[k - 1], ">") || is(text, tokens[k - 1], ">>"))) {
            int depth = 0;
            std::size_t m = k - 1;
            while (true) {
                if (is(text, tokens[m], ">")) {
                    ++depth;
                } else if (is(text, tokens[m], ">>")) {
                    depth += 2;
                } else if (is(text, tokens[m], "<")) {
                    --depth;
                }
                if (depth <= 0 || m == 0) {
                    break;
                }
                --m;
            }
            if (depth <= 0 && m > 0 && is(text, tokens[m - 1], "template")) {
                body.templateStart = tokens[m - 1].begin;
                std::string head;
                bool blank = false;
                for (std::size_t i = body.templateStart; i < tokens[k - 1].end; ++i) {
                    const char c = text[i];
                    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                        blank = true;
                        continue;
                    }
                    if (blank && !head.empty()) {
                        head += ' ';
                    }
                    blank = false;
                    head += c;
                }
                body.templateHead = head;
                body.templateArguments = templateArgumentsOf(head);
            }
        }
    }

    MemberAccess access = body.implicitAccess();
    std::size_t t = bestOpen + 1;
    while (t < closeIndex) {
        const SourceToken& tok = tokens[t];
        if (tok.kind == SourceToken::Kind::Comment) {
            ++t;
            continue;
        }
        ClassItem item;
        item.line = tok.line;
        item.start = tok.begin;
        if (tok.kind == SourceToken::Kind::Directive) {
            item.kind = ClassItem::Kind::Directive;
            item.end = tok.end;
            item.access = access;
            body.items.push_back(item);
            ++t;
            continue;
        }
        const std::size_t next = nextCode(tokens, t + 1, closeIndex);
        if ((is(text, tok, "public") || is(text, tok, "protected") || is(text, tok, "private")) && next < closeIndex &&
            is(text, tokens[next], ":")) {
            item.kind = ClassItem::Kind::Access;
            item.access = is(text, tok, "public") ? MemberAccess::Public
                        : is(text, tok, "protected") ? MemberAccess::Protected
                                                     : MemberAccess::Private;
            access = item.access;
            item.end = tokens[next].end;
            body.items.push_back(item);
            t = next + 1;
            continue;
        }
        // A macro use alone on its line(s): NAME or NAME(...), with the next code on a later line and no ';'.
        if (tok.kind == SourceToken::Kind::Identifier && isAllCaps(textOf(text, tok))) {
            std::size_t last = t;
            std::size_t after = next;
            if (after < closeIndex && is(text, tokens[after], "(")) {
                last = matching(text, tokens, after);
                after = nextCode(tokens, last + 1, closeIndex);
            }
            const bool alone = after >= closeIndex || (tokens[after].line > tokens[last].line && !is(text, tokens[after], ";") &&
                                                       !is(text, tokens[after], "{"));
            if (last < closeIndex && alone) {
                item.kind = ClassItem::Kind::Other;
                item.isMacro = true;
                item.name = textOf(text, tok);
                item.end = tokens[last].end;
                item.access = access;
                body.items.push_back(item);
                t = last + 1;
                continue;
            }
        }
        // A declaration: to its top-level ';', or the '}' of a function body.
        std::size_t u = t;
        std::size_t endIndex = closeIndex - 1;
        bool sawParen = false;
        bool sawAssign = false;
        bool inInit = false;   // a constructor's initializer list
        while (u < closeIndex) {
            const SourceToken& v = tokens[u];
            if (v.kind == SourceToken::Kind::Punct) {
                if (is(text, v, ";")) {
                    endIndex = u;
                    break;
                }
                if (is(text, v, "=")) {
                    sawAssign = true;
                }
                if (is(text, v, ":") && sawParen && !sawAssign) {
                    inInit = true;
                }
                if (is(text, v, "{") && inInit && u > t &&
                    (tokens[u - 1].kind == SourceToken::Kind::Identifier || is(text, tokens[u - 1], ">"))) {
                    u = matching(text, tokens, u) + 1;   // b_{2}
                    continue;
                }
                if (is(text, v, "(") || is(text, v, "[")) {
                    if (is(text, v, "(") && !sawAssign) {
                        sawParen = true;
                    }
                    u = matching(text, tokens, u) + 1;
                    continue;
                }
                if (is(text, v, "{")) {
                    const std::size_t close = matching(text, tokens, u);
                    const std::size_t after = nextCode(tokens, close + 1, closeIndex);
                    if (after < closeIndex && is(text, tokens[after], ";")) {
                        endIndex = after;
                        break;
                    }
                    if (sawParen && !sawAssign) {
                        endIndex = close;
                        break;
                    }
                    u = close + 1;
                    continue;
                }
            }
            ++u;
        }
        if (endIndex >= closeIndex) {
            endIndex = closeIndex - 1;
        }
        item.end = tokens[endIndex].end;
        item.access = access;
        classify(text, tokens, t, endIndex, item);
        body.items.push_back(item);
        t = endIndex + 1;
    }

    // What is attached: comments directly above (no blank line), a macro line directly above, a trailing comment.
    std::vector<ClassItem> kept;
    for (std::size_t i = 0; i < body.items.size(); ++i) {
        ClassItem item = body.items[i];
        item.commentStart = item.start;
        item.lead = item.start;
        if (item.kind != ClassItem::Kind::Access && item.kind != ClassItem::Kind::Directive) {
            // Comment tokens just before item.start.
            std::size_t index = 0;
            while (index < tokens.size() && tokens[index].begin < item.start) {
                ++index;
            }
            std::size_t limit = kept.empty() ? body.open + 1 : kept.back().end;
            while (index > 0) {
                const SourceToken& c = tokens[index - 1];
                if (c.kind != SourceToken::Kind::Comment || c.begin < limit || !onlyBlanksBefore(text, c.begin) ||
                    blankLineBetween(text, c.end, item.commentStart)) {
                    break;
                }
                item.commentStart = c.begin;
                --index;
            }
            item.lead = item.commentStart;
            const bool member = item.kind == ClassItem::Kind::Field || item.kind == ClassItem::Kind::Method;
            if (member && !kept.empty() && kept.back().isMacro && !blankLineBetween(text, kept.back().end, item.lead) &&
                lineOf(text, kept.back().end) < lineOf(text, item.lead)) {
                item.lead = kept.back().lead;
                kept.pop_back();
            }
        }
        item.lineStart = onlyBlanksBefore(text, item.lead) ? lineStartOf(text, item.lead) : item.lead;
        std::size_t endAt = item.end;
        std::size_t scan = endAt;
        while (scan < text.size() && isBlank(text[scan])) {
            ++scan;
        }
        if (scan + 1 < text.size() && text[scan] == '/' && text[scan + 1] == '/') {
            while (scan < text.size() && text[scan] != '\n' && text[scan] != '\r') {
                ++scan;
            }
            endAt = scan;
        }
        item.lineEnd = pastLineEnd(text, endAt);
        if (item.lineEnd > body.close) {
            item.lineEnd = endAt;
        }
        kept.push_back(item);
    }
    body.items = std::move(kept);

    for (const ClassItem& item : body.items) {
        if (item.kind == ClassItem::Kind::Access && body.labelIndent.empty() && onlyBlanksBefore(text, item.start)) {
            body.labelIndent = leadingBlanks(text, item.start);
            if (body.labelIndent.empty()) {
                body.labelIndent = "\x01";   // seen, and empty
            }
        }
        if ((item.kind == ClassItem::Kind::Field || item.kind == ClassItem::Kind::Method) && body.memberIndent.empty() &&
            onlyBlanksBefore(text, item.start)) {
            body.memberIndent = leadingBlanks(text, item.start);
        }
    }
    if (body.labelIndent == "\x01") {
        body.labelIndent.clear();
    } else if (body.labelIndent.empty()) {
        body.labelIndent = body.classIndent;
    }
    if (body.memberIndent.empty()) {
        body.memberIndent = body.classIndent + "    ";
    }
    return body;
}

std::string templateArgumentsOf(const std::string& head) {
    const std::vector<SourceToken> tokens = tokenizeCpp(head);
    std::size_t open = tokens.size();
    for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
        if (is(head, tokens[i], "template") && is(head, tokens[i + 1], "<")) {
            open = i + 1;
            break;
        }
    }
    if (open >= tokens.size()) {
        return std::string();
    }
    const std::size_t close = matchingAngle(head, tokens, open);
    if (close >= tokens.size()) {
        return std::string();
    }
    std::vector<std::string> names;
    std::string name;
    bool pack = false;
    bool inDefault = false;
    int depth = 0;
    auto finish = [&]() {
        if (!name.empty()) {
            names.push_back(name + (pack ? "..." : ""));
        }
        name.clear();
        pack = false;
        inDefault = false;
    };
    for (std::size_t i = open + 1; i < close; ++i) {
        const SourceToken& t = tokens[i];
        if (is(head, t, "<") || is(head, t, "(") || is(head, t, "[")) {
            ++depth;
        } else if (is(head, t, ">") || is(head, t, ")") || is(head, t, "]")) {
            --depth;
        } else if (is(head, t, ">>")) {
            depth -= 2;
        }
        if (depth == 0 && is(head, t, ",")) {
            finish();
            continue;
        }
        if (depth == 0 && is(head, t, "=")) {
            inDefault = true;
        }
        if (inDefault || depth != 0) {
            continue;
        }
        if (textOf(head, t).find("...") != std::string::npos) {
            pack = true;
        } else if (t.kind == SourceToken::Kind::Identifier && !is(head, t, "typename") && !is(head, t, "class")) {
            name = textOf(head, t);
        }
    }
    finish();
    if (names.empty()) {
        return std::string();
    }
    std::string out = "<";
    for (std::size_t i = 0; i < names.size(); ++i) {
        out += (i > 0 ? ", " : "") + names[i];
    }
    return out + ">";
}

std::vector<FunctionDefinition> definitionsOf(const std::string& text, const std::string& className, std::size_t from) {
    std::vector<FunctionDefinition> out;
    const std::vector<SourceToken> tokens = tokenizeCpp(text, from);
    for (std::size_t k = 0; k < tokens.size(); ++k) {
        if (tokens[k].kind != SourceToken::Kind::Identifier || !is(text, tokens[k], className.c_str())) {
            continue;
        }
        std::size_t j = k + 1;
        if (j < tokens.size() && is(text, tokens[j], "<")) {
            j = matchingAngle(text, tokens, j) + 1;
        }
        if (j + 1 >= tokens.size() || !is(text, tokens[j], "::")) {
            continue;
        }
        ++j;
        std::string name;
        if (is(text, tokens[j], "~") && j + 1 < tokens.size()) {
            name = "~" + textOf(text, tokens[j + 1]);
        } else if (is(text, tokens[j], "operator")) {
            for (std::size_t m = j; m < tokens.size() && m < j + 6; ++m) {
                if (is(text, tokens[m], "(") && m > j + 1) {
                    break;
                }
                name += textOf(text, tokens[m]);
            }
        } else if (tokens[j].kind == SourceToken::Kind::Identifier) {
            name = textOf(text, tokens[j]);
        }
        if (name.empty()) {
            continue;
        }
        const FunctionDefinition d = findDefinition(text, name, tokens[j].line);
        if (!d.found || d.start < from || d.nameBegin < tokens[j].begin || d.nameBegin > tokens[name[0] == '~' ? j + 1 : j].begin) {
            continue;
        }
        bool seen = false;
        for (const FunctionDefinition& o : out) {
            seen = seen || o.start == d.start;
        }
        if (!seen) {
            out.push_back(d);
        }
    }
    std::sort(out.begin(), out.end(), [](const FunctionDefinition& a, const FunctionDefinition& b) { return a.start < b.start; });
    return out;
}

FunctionDefinition lastDefinitionAfter(const std::string& text, const ClassBody& body, const std::string& className) {
    if (!body.found) {
        return FunctionDefinition();
    }
    const std::vector<FunctionDefinition> all = definitionsOf(text, className, body.close);
    return all.empty() ? FunctionDefinition() : all.back();
}

FunctionDefinition findDefinition(const std::string& text, const std::string& name, std::size_t line) {
    FunctionDefinition best;
    const std::vector<SourceToken> tokens = tokenizeCpp(text);
    const bool destructor = !name.empty() && name[0] == '~';
    const std::string word = destructor ? name.substr(1) : name;
    std::size_t bestDistance = 0;
    for (std::size_t k = 0; k < tokens.size(); ++k) {
        std::size_t nameIndex = k;
        std::size_t paren = tokens.size();
        if (word.rfind("operator", 0) == 0) {
            if (!is(text, tokens[k], "operator")) {
                continue;
            }
            std::string spelled;
            std::size_t m = k;
            for (; m < tokens.size() && m < k + 6; ++m) {
                if (is(text, tokens[m], "(") && !(m == k + 1 && m + 1 < tokens.size() && is(text, tokens[m + 1], ")"))) {
                    break;
                }
                spelled += textOf(text, tokens[m]);
            }
            std::string wanted;
            for (char c : word) {
                if (c != ' ') {
                    wanted += c;
                }
            }
            if (spelled != wanted || m >= tokens.size()) {
                continue;
            }
            paren = m;
        } else {
            if (tokens[k].kind != SourceToken::Kind::Identifier || !is(text, tokens[k], word.c_str())) {
                continue;
            }
            if (destructor) {
                if (k == 0 || !is(text, tokens[k - 1], "~")) {
                    continue;
                }
                nameIndex = k - 1;
            }
            if (k + 1 >= tokens.size() || !is(text, tokens[k + 1], "(")) {
                continue;
            }
            paren = k + 1;
        }
        if (nameIndex == 0 || !is(text, tokens[nameIndex - 1], "::")) {
            continue;   // only qualified, out-of-class definitions
        }
        // The qualifier: Ident [<...>] :: ... back to its start.
        std::size_t q = nameIndex;
        while (q >= 2 && is(text, tokens[q - 1], "::")) {
            std::size_t p = q - 2;
            if (is(text, tokens[p], ">") || is(text, tokens[p], ">>")) {
                int depth = 0;
                while (p > 0) {
                    if (is(text, tokens[p], ">")) {
                        ++depth;
                    } else if (is(text, tokens[p], ">>")) {
                        depth += 2;
                    } else if (is(text, tokens[p], "<")) {
                        --depth;
                        if (depth <= 0) {
                            break;
                        }
                    }
                    --p;
                }
                if (p == 0) {
                    break;
                }
                --p;
            }
            if (tokens[p].kind != SourceToken::Kind::Identifier) {
                break;
            }
            q = p;
        }
        if (q >= 1 && is(text, tokens[q - 1], "::")) {
            --q;   // ::Shape::draw
        }
        const std::size_t close = matching(text, tokens, paren);
        if (close >= tokens.size()) {
            continue;
        }
        // The body.
        std::size_t body = tokens.size();
        bool inInit = false;
        for (std::size_t m = close + 1; m < tokens.size(); ++m) {
            const SourceToken& u = tokens[m];
            if (u.kind == SourceToken::Kind::Comment) {
                continue;
            }
            if (is(text, u, ";") || is(text, u, "=")) {
                break;
            }
            if (is(text, u, ":")) {
                inInit = true;
                continue;
            }
            if (is(text, u, "(") || is(text, u, "[")) {
                m = matching(text, tokens, m);
                continue;
            }
            if (is(text, u, "{")) {
                const SourceToken& prev = tokens[m - 1];
                if (inInit && (prev.kind == SourceToken::Kind::Identifier || is(text, prev, ">"))) {
                    m = matching(text, tokens, m);
                    continue;
                }
                body = m;
                break;
            }
        }
        if (body >= tokens.size()) {
            continue;
        }
        const std::size_t bodyClose = matching(text, tokens, body);
        if (bodyClose >= tokens.size()) {
            continue;
        }
        // Its start: after the previous ';', '}', '{' or directive.
        std::size_t s = q;
        while (s > 0) {
            const SourceToken& p = tokens[s - 1];
            if (p.kind == SourceToken::Kind::Directive || p.kind == SourceToken::Kind::Comment || is(text, p, ";") ||
                is(text, p, "}") || is(text, p, "{")) {
                break;
            }
            --s;
        }
        const std::size_t distance = tokens[k].line > line ? tokens[k].line - line : line - tokens[k].line;
        if (best.found && distance >= bestDistance) {
            continue;
        }
        FunctionDefinition def;
        def.found = true;
        def.start = tokens[s].begin;
        def.end = tokens[bodyClose].end;
        def.nameBegin = tokens[nameIndex].begin;
        def.qualifierBegin = tokens[q].begin;
        def.parenOpen = tokens[paren].begin;
        def.parenClose = tokens[close].begin;
        def.bodyOpen = tokens[body].begin;
        std::size_t lead = def.start;
        std::size_t c = s;
        while (c > 0 && tokens[c - 1].kind == SourceToken::Kind::Comment && onlyBlanksBefore(text, tokens[c - 1].begin) &&
               !blankLineBetween(text, tokens[c - 1].end, lead)) {
            lead = tokens[c - 1].begin;
            --c;
        }
        def.lineStart = onlyBlanksBefore(text, lead) ? lineStartOf(text, lead) : lead;
        def.lineEnd = pastLineEnd(text, def.end);
        best = def;
        bestDistance = distance;
    }
    return best;
}

std::string newlineOf(const std::string& text) {
    const std::size_t at = text.find('\n');
    return at != std::string::npos && at > 0 && text[at - 1] == '\r' ? "\r\n" : "\n";
}

std::size_t offsetOf(const std::string& text, std::size_t line, std::size_t column) {
    std::size_t offset = 0;
    for (std::size_t l = 1; l < line; ++l) {
        offset = text.find('\n', offset);
        if (offset == std::string::npos) {
            return std::string::npos;
        }
        ++offset;
    }
    const std::size_t at = offset + (column > 0 ? column - 1 : 0);
    return at <= text.size() ? at : std::string::npos;
}

std::size_t lineOf(const std::string& text, std::size_t offset) {
    std::size_t line = 1;
    for (std::size_t i = 0; i < offset && i < text.size(); ++i) {
        if (text[i] == '\n') {
            ++line;
        }
    }
    return line;
}

const char* accessKeyword(MemberAccess access) {
    switch (access) {
    case MemberAccess::Public: return "public";
    case MemberAccess::Protected: return "protected";
    default: return "private";
    }
}

} // namespace cpptools_codegen
