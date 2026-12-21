#include "cpptools_codegen/memberedits.h"

#include "cpptools_codegen/classbody.h"
#include "cpptools_codegen/projectedits.h"

#include <clang/Format/Format.h>
#include <clang/Tooling/Core/Replacement.h>

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace cpptools_codegen {

namespace {

using Kind = SourceToken::Kind;

struct Edit {
    std::size_t offset = 0;
    std::size_t length = 0;
    std::string text;
    std::size_t order = 0;
};

// Edits to one text, against the text as given (not overlapping; inserts at one offset keep their order).
class TextEdits {
public:
    explicit TextEdits(const std::string& text) : text_(text) {}

    void replace(std::size_t offset, std::size_t length, std::string text) {
        Edit e;
        e.offset = offset;
        e.length = length;
        e.text = std::move(text);
        e.order = edits_.size();
        edits_.push_back(std::move(e));
    }
    void insert(std::size_t offset, std::string text) { replace(offset, 0, std::move(text)); }
    void erase(std::size_t from, std::size_t to) { replace(from, to - from, std::string()); }
    bool empty() const { return edits_.empty(); }

    // The text afterwards, and where each piece of written text landed in it (for formatting).
    std::string apply(std::vector<std::pair<std::size_t, std::size_t>>& written) const {
        std::vector<Edit> sorted = edits_;
        std::stable_sort(sorted.begin(), sorted.end(), [](const Edit& a, const Edit& b) {
            if (a.offset != b.offset) {
                return a.offset < b.offset;
            }
            if ((a.length == 0) != (b.length == 0)) {
                return a.length == 0;   // inserts before a removal at the same place
            }
            return a.order < b.order;
        });
        std::string out;
        std::size_t at = 0;
        for (const Edit& e : sorted) {
            if (e.offset < at) {
                throw std::runtime_error("TextEdits::apply: overlapping edits");
            }
            out.append(text_, at, e.offset - at);
            if (!e.text.empty()) {
                written.emplace_back(out.size(), e.text.size());
            }
            out += e.text;
            at = e.offset + e.length;
        }
        out.append(text_, at, std::string::npos);
        return out;
    }

private:
    const std::string& text_;
    std::vector<Edit> edits_;
};

// The lines `written` touches, formatted with the .clang-format above `path` (none: unchanged).
std::string formatWritten(const std::string& path, const std::string& text,
                          const std::vector<std::pair<std::size_t, std::size_t>>& written) {
    if (written.empty() || path.empty()) {
        return text;
    }
    llvm::Expected<clang::format::FormatStyle> style = clang::format::getStyle("file", path, "none", text);
    if (!style) {
        llvm::consumeError(style.takeError());
        return text;
    }
    if (style->DisableFormat) {
        return text;
    }
    std::vector<clang::tooling::Range> ranges;
    for (const auto& w : written) {
        ranges.emplace_back(static_cast<unsigned>(w.first), static_cast<unsigned>(w.second));
    }
    const clang::tooling::Replacements replacements = clang::format::reformat(*style, text, ranges, path);
    llvm::Expected<std::string> formatted = clang::tooling::applyAllReplacements(text, replacements);
    if (!formatted) {
        llvm::consumeError(formatted.takeError());
        return text;
    }
    return *formatted;
}

std::string finish(const std::string& path, const std::string& text, const TextEdits& edits, bool& changed) {
    std::vector<std::pair<std::size_t, std::size_t>> written;
    const std::string out = formatWritten(path, edits.apply(written), written);
    changed = out != text;
    return out;
}

MemberEditResult failure(const MemberEditFiles& files, std::string error) {
    MemberEditResult r;
    r.ok = false;
    r.error = std::move(error);
    r.header = files.header;
    r.source = files.source;
    return r;
}

MemberEditResult done(const MemberEditFiles& files, const TextEdits& header, const TextEdits& source) {
    MemberEditResult r;
    r.ok = true;
    r.header = finish(files.headerPath, files.header, header, r.headerChanged);
    r.source = finish(files.sourcePath, files.source, source, r.sourceChanged);
    return r;
}

std::string text(const std::string& s, const SourceToken& t) {
    return s.substr(t.begin, t.end - t.begin);
}

bool is(const std::string& s, const SourceToken& t, const char* value) {
    const std::size_t length = t.end - t.begin;
    return s.compare(t.begin, length, value) == 0 && value[length] == '\0';
}

std::string trim(const std::string& s) {
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) {
        ++a;
    }
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) {
        --b;
    }
    return s.substr(a, b - a);
}

std::size_t lineStartAt(const std::string& s, std::size_t offset) {
    while (offset > 0 && s[offset - 1] != '\n') {
        --offset;
    }
    return offset;
}

struct Found {
    ClassBody body;
    int index = -1;
    const ClassItem& item() const { return body.items[static_cast<std::size_t>(index)]; }
};

bool findMember(const std::string& header, const MemberTarget& member, Found& found, std::string& error) {
    found.body = scanClass(header, member.owner.name, member.owner.line);
    if (!found.body.found) {
        error = "class " + member.owner.name + " was not found in the header";
        return false;
    }
    found.index = found.body.find(member.name, member.line, member.isMethod);
    if (found.index < 0) {
        error = "'" + member.name + "' was not found in " + member.owner.name;
        return false;
    }
    return true;
}

std::string labelLine(const ClassBody& body, MemberAccess access) {
    return body.labelIndent + accessKeyword(access) + ":" + body.newline;
}

// The member's lines as they will be written elsewhere: whole lines, ending with a line break.
std::string memberLines(const std::string& header, const ClassBody& body, const ClassItem& item) {
    std::string lines = header.substr(item.lineStart, item.lineEnd - item.lineStart);
    if (item.lineStart == item.lead && (item.lead == 0 || header[item.lead - 1] != '\n')) {
        lines = body.memberIndent + lines;
    }
    if (lines.empty() || lines.back() != '\n') {
        lines = trim(lines).empty() ? lines : lines + body.newline;
        if (lines.size() >= body.newline.size() && lines.compare(lines.size() - body.newline.size(), body.newline.size(), body.newline) != 0) {
            lines += body.newline;
        }
    }
    return lines;
}

// The label item a member is under, or -1 for the class's leading section.
int labelOf(const ClassBody& body, int index) {
    for (int i = index - 1; i >= 0; --i) {
        if (body.items[static_cast<std::size_t>(i)].kind == ClassItem::Kind::Access) {
            return i;
        }
    }
    return -1;
}

// The label above `index`, if `index` is all its section holds (so moving it out leaves the label alone).
int labelLeftEmpty(const ClassBody& body, int index) {
    const int label = labelOf(body, index);
    if (label < 0) {
        return -1;
    }
    for (std::size_t i = static_cast<std::size_t>(label) + 1; i < body.items.size(); ++i) {
        if (body.items[i].kind == ClassItem::Kind::Access) {
            break;
        }
        if (static_cast<int>(i) != index) {
            return -1;
        }
    }
    return label;
}

// Erases a label whose section is left empty by moving or deleting `item` (adjacent to it), and a blank line before it
// when another blank line (or the class's end) follows, so no double blank line is left.
void eraseEmptiedLabel(const std::string& header, const ClassBody& body, int emptied, const ClassItem& item, TextEdits& edits) {
    const ClassItem& label = body.items[static_cast<std::size_t>(emptied)];
    std::size_t from = label.lineStart;
    if (label.lineEnd == item.lineStart && from > 0) {
        const std::size_t prevStart = lineStartAt(header, from - 1);
        const bool prevBlank = trim(header.substr(prevStart, from - prevStart)).empty();
        std::size_t next = item.lineEnd;
        std::size_t nextEnd = header.find('\n', next);
        nextEnd = nextEnd == std::string::npos ? header.size() : nextEnd;
        const bool nextBlank = trim(header.substr(next, nextEnd - next)).empty() || next >= body.closeLineStart;
        if (prevBlank && nextBlank && prevStart > body.open) {
            from = prevStart;
        }
    }
    edits.erase(from, label.lineEnd);
}

// Where a member of `access` goes: the end of the last section with that access. `skip` is a member being moved.
// False: there is none, and `offset` is where a new section goes (with a label).
bool sectionEnd(const ClassBody& body, MemberAccess access, int skip, std::size_t& offset) {
    int lastLabel = -1;
    for (std::size_t i = 0; i < body.items.size(); ++i) {
        if (body.items[i].kind == ClassItem::Kind::Access && body.items[i].access == access) {
            lastLabel = static_cast<int>(i);
        }
    }
    if (lastLabel >= 0) {
        offset = body.items[static_cast<std::size_t>(lastLabel)].lineEnd;
        for (std::size_t i = static_cast<std::size_t>(lastLabel) + 1; i < body.items.size(); ++i) {
            if (body.items[i].kind == ClassItem::Kind::Access) {
                break;
            }
            if (static_cast<int>(i) != skip) {
                offset = body.items[i].lineEnd;
            }
        }
        return true;
    }
    if (access == body.implicitAccess()) {
        bool any = false;
        for (std::size_t i = 0; i < body.items.size(); ++i) {
            if (body.items[i].kind == ClassItem::Kind::Access) {
                break;
            }
            if (static_cast<int>(i) != skip) {
                offset = body.items[i].lineEnd;
                any = true;
            }
        }
        if (any) {
            return true;
        }
    }
    offset = body.closeLineStart;
    return false;
}

// Writes `lines` (whole member lines) at the end of the access's section, making the section when there is none.
void insertInSection(const std::string& header, const ClassBody& body, MemberAccess access, int skip, const std::string& lines,
                     TextEdits& edits) {
    std::size_t offset = 0;
    if (sectionEnd(body, access, skip, offset)) {
        edits.insert(offset, lines);
        return;
    }
    std::string prefix;
    if (offset > 0 && header[offset - 1] != '\n') {
        prefix = body.newline;   // `};` not on its own line
    }
    edits.insert(offset, prefix + labelLine(body, access) + lines);
}

// The code tokens of [from, to).
std::vector<SourceToken> codeTokens(const std::string& s, std::size_t from, std::size_t to) {
    std::vector<SourceToken> out;
    for (const SourceToken& t : tokenizeCpp(s, from, to)) {
        if (t.kind != Kind::Comment) {
            out.push_back(t);
        }
    }
    return out;
}

// The first token past leading attributes and template<...> (where `virtual ` or `static ` is written).
std::size_t specifierStart(const std::string& s, const std::vector<SourceToken>& tokens) {
    std::size_t k = 0;
    while (k < tokens.size()) {
        if (is(s, tokens[k], "[") && k + 1 < tokens.size() && is(s, tokens[k + 1], "[")) {
            int depth = 0;
            for (; k < tokens.size(); ++k) {
                if (is(s, tokens[k], "[")) {
                    ++depth;
                } else if (is(s, tokens[k], "]")) {
                    --depth;
                    if (depth == 0) {
                        ++k;
                        break;
                    }
                }
            }
            continue;
        }
        if (is(s, tokens[k], "template") && k + 1 < tokens.size() && is(s, tokens[k + 1], "<")) {
            int depth = 0;
            for (k = k + 1; k < tokens.size(); ++k) {
                if (is(s, tokens[k], "<")) {
                    ++depth;
                } else if (is(s, tokens[k], ">")) {
                    --depth;
                } else if (is(s, tokens[k], ">>")) {
                    depth -= 2;
                }
                if (depth <= 0) {
                    ++k;
                    break;
                }
            }
            continue;
        }
        break;
    }
    return k < tokens.size() ? tokens[k].begin : (tokens.empty() ? 0 : tokens.back().end);
}

// A keyword token in [from, to) at depth 0; npos if none.
const SourceToken* findWord(const std::string& s, const std::vector<SourceToken>& tokens, std::size_t from, std::size_t to,
                            const char* word) {
    int depth = 0;
    for (const SourceToken& t : tokens) {
        if (t.begin < from || t.end > to) {
            continue;
        }
        if (is(s, t, "(") || is(s, t, "[") || is(s, t, "{")) {
            ++depth;
        } else if (is(s, t, ")") || is(s, t, "]") || is(s, t, "}")) {
            --depth;
        } else if (depth == 0 && is(s, t, word)) {
            return &t;
        }
    }
    return nullptr;
}

// Removes a word and the blanks after it (before it, when it ends the run).
void eraseWord(const std::string& s, const SourceToken& word, TextEdits& edits) {
    std::size_t to = word.end;
    while (to < s.size() && (s[to] == ' ' || s[to] == '\t')) {
        ++to;
    }
    std::size_t from = word.begin;
    if (to < s.size() && (s[to] == ';' || s[to] == '{' || s[to] == '=' || s[to] == '\r' || s[to] == '\n')) {
        to = word.end;
        while (from > 0 && (s[from - 1] == ' ' || s[from - 1] == '\t')) {
            --from;
        }
        if (to < s.size() && s[to] == '{') {
            to = word.end;
            while (to < s.size() && (s[to] == ' ' || s[to] == '\t')) {
                ++to;
            }
            from = word.begin;
            while (from > 0 && (s[from - 1] == ' ' || s[from - 1] == '\t')) {
                --from;
            }
            edits.replace(from, to - from, " ");
            return;
        }
    }
    edits.erase(from, to);
}

// The method's qualifier tokens: after its `)`, up to its body, `;` or the end of the declaration.
struct MethodShape {
    std::vector<SourceToken> tokens;   // the declaration's code tokens
    std::size_t afterParams = 0;       // just past `)`
    std::size_t tailEnd = 0;           // where `;` or the body starts (or the declaration's end)
    const SourceToken* pure = nullptr; // the `=` of `= 0`
    const SourceToken* lastQualifier = nullptr;   // the last token before tailEnd (`)` or a qualifier)
};

MethodShape shapeOf(const std::string& s, const ClassItem& item) {
    MethodShape shape;
    shape.tokens = codeTokens(s, item.start, item.end);
    shape.afterParams = item.parenClose + 1;
    shape.tailEnd = item.hasBody ? item.bodyOpen : item.end;
    if (!item.hasBody && item.end > 0 && s[item.end - 1] == ';') {
        shape.tailEnd = item.end - 1;
    }
    int depth = 0;
    for (std::size_t i = 0; i < shape.tokens.size(); ++i) {
        const SourceToken& t = shape.tokens[i];
        if (t.begin < shape.afterParams - 1 || t.begin >= shape.tailEnd) {
            continue;
        }
        if (t.begin == item.parenClose) {
            shape.lastQualifier = &shape.tokens[i];
            continue;
        }
        if (is(s, t, "(")) {
            ++depth;
        } else if (is(s, t, ")")) {
            --depth;
        }
        if (depth == 0 && is(s, t, "=") && i + 1 < shape.tokens.size() && is(s, shape.tokens[i + 1], "0")) {
            shape.pure = &shape.tokens[i];
            break;
        }
        if (depth == 0 && is(s, t, "=")) {
            break;   // = default, = delete
        }
        shape.lastQualifier = &shape.tokens[i];
    }
    return shape;
}

// A declaration split into what a definition needs.
struct Declaration {
    std::string templatePrefix;   // "template <typename T>" or ""
    std::string beforeName;       // the return type, specifiers dropped ("void", "const std::string&"); "" for ctor/dtor
    std::string name;
    std::vector<std::string> params;      // each without its default argument
    std::vector<std::string> paramNames;  // "" where unnamed
    std::string qualifiers;       // after ')': "const", "const noexcept"; override/final/= 0 dropped
    bool isVoid = false;
    bool ok = false;
};

bool isTypeKeyword(const std::string& w) {
    static const char* const words[] = { "void", "int", "char", "bool", "short", "long", "float", "double", "unsigned",
                                         "signed", "auto", "const", "volatile", "wchar_t", "char8_t", "char16_t",
                                         "char32_t", "struct", "class", "enum", "typename" };
    for (const char* x : words) {
        if (w == x) {
            return true;
        }
    }
    return false;
}

std::string joinTokens(const std::string& s, const std::vector<SourceToken>& tokens, std::size_t from, std::size_t to) {
    if (from >= to) {
        return std::string();
    }
    return trim(s.substr(tokens[from].begin, tokens[to - 1].end - tokens[from].begin));
}

Declaration parseDeclaration(const std::string& decl) {
    Declaration d;
    std::string s = trim(decl);
    while (!s.empty() && s.back() == ';') {
        s.pop_back();
        s = trim(s);
    }
    const std::string wrapped = "struct X__ { " + s + "; };";
    const ClassBody body = scanClass(wrapped, "X__");
    if (!body.found || body.items.size() != 1 || body.items[0].kind != ClassItem::Kind::Method) {
        return d;
    }
    const ClassItem& item = body.items[0];
    const std::vector<SourceToken> tokens = codeTokens(wrapped, item.start, item.end);
    std::size_t nameIndex = 0;
    std::size_t parenIndex = 0;
    std::size_t closeIndex = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].begin == item.nameBegin) {
            nameIndex = i;
        }
        if (tokens[i].begin == item.parenOpen) {
            parenIndex = i;
        }
        if (tokens[i].begin == item.parenClose) {
            closeIndex = i;
        }
    }
    // Before the name: template<>, attributes and specifiers dropped.
    std::size_t k = 0;
    while (k < nameIndex) {
        const SourceToken& t = tokens[k];
        if (is(wrapped, t, "template") && k + 1 < nameIndex && is(wrapped, tokens[k + 1], "<")) {
            int depth = 0;
            std::size_t m = k + 1;
            for (; m < nameIndex; ++m) {
                if (is(wrapped, tokens[m], "<")) {
                    ++depth;
                } else if (is(wrapped, tokens[m], ">")) {
                    --depth;
                } else if (is(wrapped, tokens[m], ">>")) {
                    depth -= 2;
                }
                if (depth <= 0) {
                    break;
                }
            }
            d.templatePrefix = joinTokens(wrapped, tokens, k, m + 1);
            k = m + 1;
            continue;
        }
        if (is(wrapped, t, "[") && k + 1 < nameIndex && is(wrapped, tokens[k + 1], "[")) {
            int depth = 0;
            for (; k < nameIndex; ++k) {
                if (is(wrapped, tokens[k], "[")) {
                    ++depth;
                } else if (is(wrapped, tokens[k], "]")) {
                    --depth;
                    if (depth == 0) {
                        ++k;
                        break;
                    }
                }
            }
            continue;
        }
        if (is(wrapped, t, "virtual") || is(wrapped, t, "static") || is(wrapped, t, "explicit") || is(wrapped, t, "inline") ||
            is(wrapped, t, "friend") || is(wrapped, t, "constexpr")) {
            ++k;
            continue;
        }
        break;
    }
    d.beforeName = joinTokens(wrapped, tokens, k, nameIndex);
    d.isVoid = d.beforeName.empty() || d.beforeName == "void";
    d.name = item.name;
    // Parameters, each without its default.
    std::size_t paramStart = parenIndex + 1;
    int depth = 0;
    int angle = 0;
    std::size_t defaultAt = 0;
    for (std::size_t i = parenIndex + 1; i <= closeIndex; ++i) {
        const SourceToken& t = tokens[i];
        const bool atEnd = i == closeIndex;
        if (!atEnd) {
            if (is(wrapped, t, "(") || is(wrapped, t, "[") || is(wrapped, t, "{")) {
                ++depth;
            } else if (is(wrapped, t, ")") || is(wrapped, t, "]") || is(wrapped, t, "}")) {
                --depth;
            } else if (is(wrapped, t, "<")) {
                ++angle;
            } else if (is(wrapped, t, ">") && angle > 0) {
                --angle;
            } else if (is(wrapped, t, ">>") && angle > 0) {
                angle = angle >= 2 ? angle - 2 : 0;
            }
        }
        if (!atEnd && depth == 0 && angle == 0 && is(wrapped, t, "=") && defaultAt == 0) {
            defaultAt = i;
        }
        if (atEnd || (depth == 0 && angle == 0 && is(wrapped, t, ","))) {
            const std::size_t paramEnd = defaultAt != 0 ? defaultAt : i;
            const std::string param = joinTokens(wrapped, tokens, paramStart, paramEnd);
            if (!param.empty() && !(param == "void" && closeIndex == parenIndex + 2)) {
                d.params.push_back(param);
                std::string name;
                if (paramEnd - paramStart >= 2) {
                    const SourceToken& last = tokens[paramEnd - 1];
                    const SourceToken& prev = tokens[paramEnd - 2];
                    if (last.kind == Kind::Identifier && !isTypeKeyword(text(wrapped, last)) && !is(wrapped, prev, "::") &&
                        !(text(wrapped, prev) == "struct" || text(wrapped, prev) == "class" || text(wrapped, prev) == "enum")) {
                        name = text(wrapped, last);
                    }
                }
                d.paramNames.push_back(name);
            }
            paramStart = i + 1;
            defaultAt = 0;
        }
    }
    // Qualifiers: up to a body, '=' or the end; override and final dropped.
    std::string qualifiers;
    for (std::size_t i = closeIndex + 1; i < tokens.size(); ++i) {
        const SourceToken& t = tokens[i];
        if (is(wrapped, t, ";") || is(wrapped, t, "{") || is(wrapped, t, "=")) {
            break;
        }
        if (is(wrapped, t, "override") || is(wrapped, t, "final")) {
            continue;
        }
        if (!qualifiers.empty() && !(is(wrapped, t, "(") || is(wrapped, t, ")")) &&
            !(qualifiers.back() == '(')) {
            qualifiers += ' ';
        }
        qualifiers += text(wrapped, t);
    }
    d.qualifiers = qualifiers;
    d.ok = true;
    return d;
}

// The declaration as the class writes it: `virtual`, `= 0`, `override`, `final` dropped, `override` added.
std::string overrideDeclaration(const std::string& declaration) {
    std::string s = trim(declaration);
    while (!s.empty() && s.back() == ';') {
        s.pop_back();
        s = trim(s);
    }
    const std::vector<SourceToken> tokens = codeTokens(s, 0, s.size());
    TextEdits edits(s);
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const SourceToken& t = tokens[i];
        if (is(s, t, "virtual")) {
            std::size_t to = t.end;
            while (to < s.size() && s[to] == ' ') {
                ++to;
            }
            edits.erase(t.begin, to);
        } else if (is(s, t, "override") || is(s, t, "final")) {
            std::size_t from = t.begin;
            while (from > 0 && s[from - 1] == ' ') {
                --from;
            }
            edits.erase(from, t.end);
        } else if (is(s, t, "=") && i + 1 < tokens.size() && is(s, tokens[i + 1], "0")) {
            std::size_t from = t.begin;
            while (from > 0 && s[from - 1] == ' ') {
                --from;
            }
            edits.erase(from, tokens[i + 1].end);
            break;
        }
    }
    std::vector<std::pair<std::size_t, std::size_t>> written;
    return trim(edits.apply(written)) + " override";
}

struct SourceStyle {
    bool braceOnOwnLine = true;
    std::string indent = "    ";
};

SourceStyle styleOf(const std::string& source, const FunctionDefinition& sample) {
    SourceStyle style;
    if (!sample.found) {
        return style;
    }
    const std::string between = source.substr(sample.parenClose, sample.bodyOpen - sample.parenClose);
    style.braceOnOwnLine = between.find('\n') != std::string::npos;
    return style;
}

// A definition's text (no trailing line break): the class's template head (`classHead`, "" for none) and the member's,
// the signature with `qualifier` before the name, and a body.
std::string definitionText(const Declaration& d, const std::string& classHead, const std::string& qualifier,
                           const std::vector<std::string>& bodyLines, const SourceStyle& style, const std::string& nl,
                           std::size_t& unnamed) {
    std::string out;
    if (!classHead.empty()) {
        out += classHead + nl;
    }
    if (!d.templatePrefix.empty()) {
        out += d.templatePrefix + nl;
    }
    if (!d.beforeName.empty()) {
        out += d.beforeName + " ";
    }
    out += qualifier + d.name + "(";
    for (std::size_t i = 0; i < d.params.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += d.params[i];
        if (d.paramNames[i].empty() && unnamed != 0) {
            out += " arg" + std::to_string(i + 1);
        }
    }
    out += ")";
    if (!d.qualifiers.empty()) {
        out += " " + d.qualifiers;
    }
    out += style.braceOnOwnLine ? nl + "{" : std::string(" {");
    out += nl;
    for (const std::string& line : bodyLines) {
        out += style.indent + line + nl;
    }
    out += "}";
    return out;
}

std::vector<std::string> emptyBody(const Declaration& d) {
    if (d.isVoid) {
        return {};
    }
    return { "return {};" };
}

bool hasSource(const MemberEditFiles& files);

// A class template's definitions, and a member template's, go in the header (a template is defined where it is
// declared): after the class's out-of-line definitions there, else in the class. Others go in the .cpp.
bool definedInHeader(const MemberEditFiles& files, const ClassBody& body, const Declaration& d) {
    return !body.templateHead.empty() || !d.templatePrefix.empty() || !hasSource(files);
}
bool definedInClass(const MemberEditFiles& files, const ClassBody& body, const ClassTarget& owner, const Declaration& d) {
    return definedInHeader(files, body, d) && !lastDefinitionAfter(files.header, body, owner.name).found;
}

// Writes definitions into `source` at the place (after the definition named there, else at the end), qualified as
// that definition is (else with the class's qualified name). Those definedInHeader() go after the class's last
// out-of-line definition in the header, with the class's template head and `Box<T>::` (the caller writes the ones
// definedInClass() itself).
void writeDefinitions(const MemberEditFiles& files, const ClassTarget& owner, const DefinitionPlace& place,
                      const std::vector<std::pair<Declaration, std::vector<std::string>>>& definitions, bool nameUnnamed,
                      TextEdits& headerEdits, TextEdits& edits) {
    const ClassBody body = scanClass(files.header, owner.name, owner.line);
    std::vector<std::pair<Declaration, std::vector<std::string>>> inSource;
    std::vector<std::pair<Declaration, std::vector<std::string>>> inHeader;
    for (const auto& def : definitions) {
        (definedInHeader(files, body, def.first) ? inHeader : inSource).push_back(def);
    }
    const FunctionDefinition last = inHeader.empty() ? FunctionDefinition() : lastDefinitionAfter(files.header, body, owner.name);
    if (last.found) {
        const std::string hnl = newlineOf(files.header);
        const SourceStyle style = styleOf(files.header, last);
        const std::string qualifier = files.header.substr(last.qualifierBegin, last.nameBegin - last.qualifierBegin);
        std::size_t offset = last.lineEnd;
        std::string out = offset > 0 && files.header[offset - 1] != '\n' ? hnl : std::string();
        for (const auto& def : inHeader) {
            std::size_t unnamed = nameUnnamed ? 1 : 0;
            out += hnl + definitionText(def.first, body.templateHead, qualifier, def.second, style, hnl, unnamed) + hnl;
        }
        headerEdits.insert(offset, out);
    }
    if (inSource.empty()) {
        return;
    }
    const std::string nl = newlineOf(files.source.empty() ? files.header : files.source);
    FunctionDefinition after;
    if (!place.afterName.empty()) {
        after = findDefinition(files.source, place.afterName, place.afterLine);
    }
    const SourceStyle style = styleOf(files.source, after);
    std::string qualifier = (owner.qualifiedName.empty() ? owner.name : owner.qualifiedName) + "::";
    std::size_t offset = files.source.size();
    std::string prefix;
    if (after.found) {
        qualifier = files.source.substr(after.qualifierBegin, after.nameBegin - after.qualifierBegin);
        offset = after.lineEnd;
        if (offset > 0 && files.source[offset - 1] != '\n') {
            prefix = nl;
        }
    } else if (!files.source.empty() && files.source.back() != '\n') {
        prefix = nl;
    }
    std::string out = prefix;
    for (const auto& def : inSource) {
        std::size_t unnamed = nameUnnamed ? 1 : 0;
        out += nl + definitionText(def.first, std::string(), qualifier, def.second, style, nl, unnamed) + nl;
    }
    edits.insert(offset, out);
}

bool hasSource(const MemberEditFiles& files) {
    return !files.sourcePath.empty();
}

// The leading comment block's lines (from the start of the line of commentStart to the start of the declaration's line).
void commentBlock(const std::string& header, const ClassItem& item, std::size_t& from, std::size_t& to) {
    to = lineStartAt(header, item.start);
    from = item.commentStart == item.start ? to : lineStartAt(header, item.commentStart);
}

} // namespace

TextReplacement replacementBetween(const std::string& before, const std::string& after) {
    std::size_t prefix = 0;
    const std::size_t limit = before.size() < after.size() ? before.size() : after.size();
    while (prefix < limit && before[prefix] == after[prefix]) {
        ++prefix;
    }
    std::size_t suffix = 0;
    while (suffix < limit - prefix && before[before.size() - 1 - suffix] == after[after.size() - 1 - suffix]) {
        ++suffix;
    }
    TextReplacement r;
    r.offset = prefix;
    r.length = before.size() - prefix - suffix;
    r.text = after.substr(prefix, after.size() - prefix - suffix);
    return r;
}

MemberEditResult planChangeAccess(const MemberEditFiles& files, const MemberTarget& member, MemberAccess access,
                                  bool moveField) {
    Found found;
    std::string error;
    if (!findMember(files.header, member, found, error)) {
        return failure(files, error);
    }
    const ClassBody& body = found.body;
    const ClassItem& item = found.item();
    if (item.access == access) {
        return failure(files, "'" + member.name + "' is already " + accessKeyword(access));
    }
    if (item.kind == ClassItem::Kind::Field && item.names.size() > 1) {
        return failure(files, "'" + member.name + "' is declared together with other fields: split the declaration first");
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    const std::size_t index = static_cast<std::size_t>(found.index);
    if (item.kind == ClassItem::Kind::Field && !moveField) {
        // Labels around it: the new access before, the old one after.
        const int prev = found.index - 1;
        if (prev >= 0 && body.items[static_cast<std::size_t>(prev)].kind == ClassItem::Kind::Access) {
            const ClassItem& label = body.items[static_cast<std::size_t>(prev)];
            const MemberAccess before = prev >= 1 ? body.items[static_cast<std::size_t>(prev - 1)].access : body.implicitAccess();
            if (before == access) {
                header.erase(label.lineStart, label.lineEnd);
            } else {
                header.replace(label.start, label.end - label.start, std::string(accessKeyword(access)) + ":");
            }
        } else {
            header.insert(item.lineStart, labelLine(body, access));
        }
        if (index + 1 < body.items.size()) {
            const ClassItem& next = body.items[index + 1];
            if (next.kind == ClassItem::Kind::Access) {
                if (next.access == access) {
                    header.erase(next.lineStart, next.lineEnd);
                }
            } else {
                header.insert(item.lineEnd, labelLine(body, item.access));
            }
        }
        return done(files, header, source);
    }
    const std::string lines = memberLines(files.header, body, item);
    header.erase(item.lineStart, item.lineEnd);
    const int emptied = labelLeftEmpty(body, found.index);
    if (emptied >= 0) {
        eraseEmptiedLabel(files.header, body, emptied, item, header);
    }
    insertInSection(files.header, body, access, found.index, lines, header);
    return done(files, header, source);
}

MemberEditResult planMoveMember(const MemberEditFiles& files, const MemberTarget& member, const MemberTarget& anchor,
                                bool after) {
    Found found;
    std::string error;
    if (!findMember(files.header, member, found, error)) {
        return failure(files, error);
    }
    const ClassBody& body = found.body;
    const int anchorIndex = body.find(anchor.name, anchor.line, anchor.isMethod);
    if (anchorIndex < 0) {
        return failure(files, "'" + anchor.name + "' was not found in " + member.owner.name);
    }
    if (anchorIndex == found.index) {
        return failure(files, "'" + member.name + "' can't move next to itself");
    }
    const ClassItem& item = found.item();
    const ClassItem& target = body.items[static_cast<std::size_t>(anchorIndex)];
    if (target.access != item.access) {
        return failure(files, "'" + anchor.name + "' is " + accessKeyword(target.access) + ", '" + member.name + "' is " +
                                  accessKeyword(item.access));
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    const std::string lines = memberLines(files.header, body, item);
    const std::size_t at = after ? target.lineEnd : target.lineStart;
    if (at >= item.lineStart && at <= item.lineEnd) {
        return failure(files, "'" + member.name + "' is already there");
    }
    header.erase(item.lineStart, item.lineEnd);
    const int emptied = labelLeftEmpty(body, found.index);
    if (emptied >= 0 && labelOf(body, anchorIndex) != emptied) {
        eraseEmptiedLabel(files.header, body, emptied, item, header);
    }
    header.insert(at, lines);
    return done(files, header, source);
}

MemberEditResult planToggle(const MemberEditFiles& files, const MemberTarget& method, MethodToggle toggle, bool on,
                            const DefinitionPlace& place) {
    Found found;
    std::string error;
    if (!method.isMethod) {
        return failure(files, "'" + method.name + "' is not a method");
    }
    if (!findMember(files.header, method, found, error)) {
        return failure(files, error);
    }
    const std::string& h = files.header;
    const ClassItem& item = found.item();
    const MethodShape shape = shapeOf(h, item);
    const std::size_t nameAt = item.nameBegin;
    const SourceToken* isVirtual = findWord(h, shape.tokens, item.start, nameAt, "virtual");
    const SourceToken* isStatic = findWord(h, shape.tokens, item.start, nameAt, "static");
    const SourceToken* isConst = findWord(h, shape.tokens, shape.afterParams, shape.tailEnd, "const");
    const SourceToken* isOverride = findWord(h, shape.tokens, shape.afterParams, shape.tailEnd, "override");
    const SourceToken* isFinal = findWord(h, shape.tokens, shape.afterParams, shape.tailEnd, "final");
    TextEdits header(files.header);
    TextEdits source(files.source);
    const std::size_t specAt = specifierStart(h, shape.tokens);
    const std::size_t qualifierEnd = shape.lastQualifier != nullptr ? shape.lastQualifier->end : shape.afterParams;
    // Its definition outside the class: in the .cpp, or (a template's) after the class in the header.
    const bool defInHeader = method.definitionLine == 0 && method.headerDefinitionLine > 0;
    const std::string& defText = defInHeader ? files.header : files.source;
    TextEdits& defEdits = defInHeader ? header : source;
    FunctionDefinition def;
    if (!item.hasBody && (method.definitionLine > 0 || defInHeader)) {
        def = findDefinition(defText, method.name, defInHeader ? method.headerDefinitionLine : method.definitionLine);
    }
    auto already = [&](const char* what) { return failure(files, "'" + method.name + "' is " + (on ? "already " : "not ") + what); };
    switch (toggle) {
    case MethodToggle::Virtual:
        if (on) {
            if (isVirtual != nullptr) {
                return already("virtual");
            }
            if (isStatic != nullptr) {
                return failure(files, "a static method can't be virtual");
            }
            header.insert(specAt, "virtual ");
        } else {
            if (shape.pure != nullptr) {
                return failure(files, "'" + method.name + "' is pure (= 0): turn that off first");
            }
            if (isVirtual == nullptr) {
                return failure(files, isOverride != nullptr || isFinal != nullptr
                                          ? "'" + method.name + "' overrides a base method, so it stays virtual"
                                          : "'" + method.name + "' is not declared virtual");
            }
            eraseWord(h, *isVirtual, header);
        }
        break;
    case MethodToggle::Const:
        if (isStatic != nullptr && on) {
            return failure(files, "a static method can't be const");
        }
        if (on == (isConst != nullptr)) {
            return already("const");
        }
        if (on) {
            header.insert(shape.afterParams, " const");
        } else {
            eraseWord(h, *isConst, header);
        }
        if (def.found) {
            const std::vector<SourceToken> tokens = codeTokens(defText, def.parenClose, def.bodyOpen);
            const SourceToken* c = findWord(defText, tokens, def.parenClose + 1, def.bodyOpen, "const");
            if (on && c == nullptr) {
                defEdits.insert(def.parenClose + 1, " const");
            } else if (!on && c != nullptr) {
                eraseWord(defText, *c, defEdits);
            }
        }
        break;
    case MethodToggle::Static:
        if (on) {
            if (isStatic != nullptr) {
                return already("static");
            }
            if (isVirtual != nullptr || isOverride != nullptr || isFinal != nullptr || shape.pure != nullptr) {
                return failure(files, "a virtual method can't be static");
            }
            header.insert(specAt, "static ");
            if (isConst != nullptr) {
                eraseWord(h, *isConst, header);
                if (def.found) {
                    const std::vector<SourceToken> tokens = codeTokens(defText, def.parenClose, def.bodyOpen);
                    const SourceToken* c = findWord(defText, tokens, def.parenClose + 1, def.bodyOpen, "const");
                    if (c != nullptr) {
                        eraseWord(defText, *c, defEdits);
                    }
                }
            }
        } else {
            if (isStatic == nullptr) {
                return already("static");
            }
            eraseWord(h, *isStatic, header);
        }
        break;
    case MethodToggle::Override:
        if (on == (isOverride != nullptr)) {
            return already("marked override");
        }
        if (on) {
            if (isStatic != nullptr) {
                return failure(files, "a static method can't override");
            }
            header.insert(qualifierEnd, " override");
        } else {
            eraseWord(h, *isOverride, header);
        }
        break;
    case MethodToggle::Pure:
        if (on == (shape.pure != nullptr)) {
            return already("pure (= 0)");
        }
        if (on) {
            if (item.hasBody) {
                return failure(files, "'" + method.name + "' has its body in the class: move it out first");
            }
            if (isStatic != nullptr) {
                return failure(files, "a static method can't be pure");
            }
            if (isVirtual == nullptr && isOverride == nullptr && isFinal == nullptr) {
                header.insert(specAt, "virtual ");
            }
            header.insert(qualifierEnd, " = 0");
        } else {
            std::size_t from = shape.pure->begin;
            while (from > 0 && (h[from - 1] == ' ' || h[from - 1] == '\t')) {
                --from;
            }
            std::size_t to = shape.pure->end;
            for (const SourceToken& t : shape.tokens) {
                if (t.begin > shape.pure->begin) {
                    to = t.end;   // the 0
                    break;
                }
            }
            header.erase(from, to);
            if (method.definitionLine == 0 && method.headerDefinitionLine == 0) {
                const Declaration d = parseDeclaration(memberDeclaration(h, method));
                if (d.ok && !definedInClass(files, found.body, method.owner, d)) {
                    writeDefinitions(files, method.owner, place, { { d, emptyBody(d) } }, false, header, source);
                } else if (d.ok) {
                    // No .cpp (or a template with no definitions after the class): an empty body in the class.
                    header.replace(item.end - 1, 1, std::string(d.isVoid ? " {}" : " { return {}; }"));
                }
            }
        }
        break;
    }
    return done(files, header, source);
}

MemberEditResult planInitializer(const MemberEditFiles& files, const MemberTarget& field, const std::string& value) {
    Found found;
    std::string error;
    if (field.isMethod) {
        return failure(files, "'" + field.name + "' is not a field");
    }
    if (!findMember(files.header, field, found, error)) {
        return failure(files, error);
    }
    const std::string& h = files.header;
    const ClassItem& item = found.item();
    if (item.names.size() > 1) {
        return failure(files, "'" + field.name + "' is declared together with other fields: split the declaration first");
    }
    const std::vector<SourceToken> tokens = codeTokens(h, item.nameEnd, item.end);
    std::size_t introducer = std::string::npos;
    std::size_t semicolon = item.end;
    const SourceToken* beforeSemicolon = nullptr;
    int depth = 0;
    for (const SourceToken& t : tokens) {
        if (is(h, t, ";") && depth == 0) {
            semicolon = t.begin;
            break;
        }
        if (depth == 0 && introducer == std::string::npos && (is(h, t, "=") || is(h, t, "{"))) {
            introducer = t.begin;
        }
        if (is(h, t, "(") || is(h, t, "[") || is(h, t, "{")) {
            ++depth;
        } else if (is(h, t, ")") || is(h, t, "]") || is(h, t, "}")) {
            --depth;
        }
        beforeSemicolon = &t;
    }
    const std::string v = trim(value);
    std::string written;
    if (!v.empty()) {
        written = v[0] == '{' ? v : v[0] == '=' ? " " + v : " = " + v;
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    if (introducer != std::string::npos) {
        std::size_t from = introducer;
        while (from > item.nameEnd && (h[from - 1] == ' ' || h[from - 1] == '\t')) {
            --from;
        }
        if (h.substr(from, semicolon - from) == written) {
            return failure(files, "'" + field.name + "' already has that initializer");
        }
        header.replace(from, semicolon - from, written);
    } else {
        if (written.empty()) {
            return failure(files, "'" + field.name + "' has no initializer");
        }
        const std::size_t at = beforeSemicolon != nullptr ? beforeSemicolon->end : item.nameEnd;
        header.insert(at, written);
    }
    return done(files, header, source);
}

std::string docCommentOf(const std::string& header, const MemberTarget& member) {
    Found found;
    std::string error;
    if (!findMember(header, member, found, error)) {
        return std::string();
    }
    const ClassItem& item = found.item();
    std::string out;
    for (const SourceToken& t : tokenizeCpp(header, item.commentStart, item.start)) {
        if (t.kind != Kind::Comment) {
            continue;
        }
        std::string c = text(header, t);
        if (c.rfind("/*", 0) == 0) {
            c = c.substr(c[2] == '*' || c[2] == '!' ? 3 : 2);
            if (c.size() >= 2 && c.compare(c.size() - 2, 2, "*/") == 0) {
                c.resize(c.size() - 2);
            }
            std::size_t start = 0;
            while (start <= c.size()) {
                std::size_t end = c.find('\n', start);
                if (end == std::string::npos) {
                    end = c.size();
                }
                std::string line = trim(c.substr(start, end - start));
                if (!line.empty() && line[0] == '*') {
                    line = trim(line.substr(1));
                }
                if (!line.empty() || (!out.empty() && end < c.size())) {
                    out += line + "\n";
                }
                start = end + 1;
            }
            continue;
        }
        std::size_t skip = 2;
        while (skip < c.size() && (c[skip] == '/' || c[skip] == '!')) {
            ++skip;
        }
        if (skip < c.size() && c[skip] == ' ') {
            ++skip;
        }
        out += c.substr(skip) + "\n";
    }
    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

MemberEditResult planDocComment(const MemberEditFiles& files, const MemberTarget& member, const std::string& comment) {
    Found found;
    std::string error;
    if (!findMember(files.header, member, found, error)) {
        return failure(files, error);
    }
    const ClassBody& body = found.body;
    const ClassItem& item = found.item();
    std::size_t from = 0;
    std::size_t to = 0;
    commentBlock(files.header, item, from, to);
    std::string lines;
    const std::string indent = files.header.substr(to, item.start - to);
    std::string rest = comment;
    while (!rest.empty() && (rest.back() == '\n' || rest.back() == '\r')) {
        rest.pop_back();
    }
    if (!trim(rest).empty()) {
        std::size_t start = 0;
        while (start <= rest.size()) {
            std::size_t end = rest.find('\n', start);
            if (end == std::string::npos) {
                end = rest.size();
            }
            std::string line = rest.substr(start, end - start);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines += indent + (line.empty() ? std::string("//") : "// " + line) + body.newline;
            start = end + 1;
        }
    }
    if (files.header.substr(from, to - from) == lines) {
        return failure(files, "the comment is unchanged");
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    header.replace(from, to - from, lines);
    return done(files, header, source);
}

MemberEditResult planAddField(const MemberEditFiles& files, const ClassTarget& owner, MemberAccess access,
                              const std::string& declaration) {
    const ClassBody body = scanClass(files.header, owner.name, owner.line);
    if (!body.found) {
        return failure(files, "class " + owner.name + " was not found in the header");
    }
    std::string decl = trim(declaration);
    while (!decl.empty() && decl.back() == ';') {
        decl.pop_back();
        decl = trim(decl);
    }
    if (decl.empty()) {
        return failure(files, "no field given");
    }
    const ClassBody check = scanClass("struct X__ { " + decl + "; };", "X__");
    if (check.items.size() != 1 || check.items[0].kind != ClassItem::Kind::Field) {
        return failure(files, "'" + decl + "' is not a field declaration");
    }
    for (const ClassItem& item : body.items) {
        if (item.name == check.items[0].name && (item.kind == ClassItem::Kind::Field || item.kind == ClassItem::Kind::Method)) {
            return failure(files, owner.name + " already has a member called '" + item.name + "'");
        }
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    insertInSection(files.header, body, access, -1, body.memberIndent + decl + ";" + body.newline, header);
    return done(files, header, source);
}

namespace {

// Just past a declaration's leading `template <...>` (npos: none).
std::size_t templateHeadEnd(const std::string& decl) {
    const std::vector<SourceToken> tokens = codeTokens(decl, 0, decl.size());
    if (tokens.size() < 2 || !is(decl, tokens[0], "template") || !is(decl, tokens[1], "<")) {
        return std::string::npos;
    }
    int depth = 0;
    for (std::size_t i = 1; i < tokens.size(); ++i) {
        if (is(decl, tokens[i], "<")) {
            ++depth;
        } else if (is(decl, tokens[i], ">")) {
            --depth;
        } else if (is(decl, tokens[i], ">>")) {
            depth -= 2;
        }
        if (depth <= 0) {
            return tokens[i].end;
        }
    }
    return std::string::npos;
}

}  // namespace

MemberEditResult planAddMethod(const MemberEditFiles& files, const ClassTarget& owner, MemberAccess access,
                               const std::string& declaration, const DefinitionPlace& place) {
    const ClassBody body = scanClass(files.header, owner.name, owner.line);
    if (!body.found) {
        return failure(files, "class " + owner.name + " was not found in the header");
    }
    std::string decl = trim(declaration);
    while (!decl.empty() && decl.back() == ';') {
        decl.pop_back();
        decl = trim(decl);
    }
    const Declaration d = parseDeclaration(decl);
    if (!d.ok) {
        return failure(files, "'" + decl + "' is not a method declaration");
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    const std::size_t assign = decl.rfind('=');
    const bool pure = assign != std::string::npos && trim(decl.substr(assign + 1)) == "0";
    // A member template's head on its own line, as the class writes its members.
    std::string lines = body.memberIndent + decl;
    if (!d.templatePrefix.empty()) {
        const std::size_t headEnd = templateHeadEnd(decl);
        if (headEnd != std::string::npos) {
            lines = body.memberIndent + trim(decl.substr(0, headEnd)) + body.newline + body.memberIndent + trim(decl.substr(headEnd));
        }
    }
    if (pure || !definedInClass(files, body, owner, d)) {
        insertInSection(files.header, body, access, -1, lines + ";" + body.newline, header);
        if (!pure) {
            writeDefinitions(files, owner, place, { { d, emptyBody(d) } }, false, header, source);
        }
    } else {
        std::string inlineBody = d.isVoid ? " {}" : " { return {}; }";
        insertInSection(files.header, body, access, -1, lines + inlineBody + body.newline, header);
    }
    return done(files, header, source);
}

namespace {

// Where a field's type starts: past the specifiers and attributes in front of it.
std::size_t typeStart(const std::string& h, const ClassItem& item) {
    static const char* specifiers[] = { "static", "mutable", "inline", "constexpr", "thread_local" };
    int brackets = 0;   // inside [[attributes]]
    for (const SourceToken& t : codeTokens(h, item.start, item.nameBegin)) {
        if (is(h, t, "[")) {
            ++brackets;
            continue;
        }
        if (is(h, t, "]")) {
            --brackets;
            continue;
        }
        bool specifier = false;
        for (const char* s : specifiers) {
            specifier = specifier || is(h, t, s);
        }
        if (brackets == 0 && !specifier) {
            return t.begin;
        }
    }
    return item.nameBegin;
}

}  // namespace

std::string fieldTypeOf(const std::string& header, const MemberTarget& field) {
    Found found;
    std::string error;
    if (field.isMethod || !findMember(header, field, found, error) || found.item().kind != ClassItem::Kind::Field) {
        return std::string();
    }
    return trim(header.substr(typeStart(header, found.item()), found.item().nameBegin - typeStart(header, found.item())));
}

MemberEditResult planFieldType(const MemberEditFiles& files, const MemberTarget& field, const std::string& type) {
    Found found;
    std::string error;
    if (field.isMethod) {
        return failure(files, "'" + field.name + "' is not a field");
    }
    if (!findMember(files.header, field, found, error)) {
        return failure(files, error);
    }
    const ClassItem& item = found.item();
    if (item.kind != ClassItem::Kind::Field) {
        return failure(files, "'" + field.name + "' is not a field");
    }
    if (item.names.size() > 1) {
        return failure(files, "'" + field.name + "' is declared together with other fields: split the declaration first");
    }
    const std::string written = trim(type);
    if (written.empty()) {
        return failure(files, "the type can't be empty");
    }
    const std::size_t from = typeStart(files.header, item);
    if (trim(files.header.substr(from, item.nameBegin - from)) == written) {
        return failure(files, "'" + field.name + "' is already " + written);
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    header.replace(from, item.nameBegin - from, written + " ");
    return done(files, header, source);
}

std::vector<std::string> parametersOf(const std::string& header, const MemberTarget& method) {
    Found found;
    std::string error;
    if (!method.isMethod || !findMember(header, method, found, error) || found.item().parenClose <= found.item().parenOpen) {
        return {};
    }
    const ClassItem& item = found.item();
    std::vector<std::string> out = splitArguments(header.substr(item.parenOpen + 1, item.parenClose - item.parenOpen - 1));
    if (out.size() == 1 && out[0] == "void") {
        out.clear();
    }
    return out;
}

namespace {

// The length of a parameter before its top-level `=` (its default); the whole when it has none.
std::size_t withoutDefaultLength(const std::string& parameter) {
    int depth = 0;
    for (std::size_t i = 0; i < parameter.size(); ++i) {
        const char c = parameter[i];
        if (c == '<' || c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == '>' || c == ')' || c == ']' || c == '}') {
            --depth;
        } else if (c == '=' && depth == 0) {
            return i;
        }
    }
    return parameter.size();
}

}  // namespace

MemberEditResult planSignature(const MemberEditFiles& files, const MemberTarget& method, const std::vector<SignatureParameter>& parameters) {
    Found found;
    std::string error;
    if (!method.isMethod) {
        return failure(files, "'" + method.name + "' is not a method");
    }
    if (!findMember(files.header, method, found, error)) {
        return failure(files, error);
    }
    const ClassItem& item = found.item();
    if (item.parenClose <= item.parenOpen) {
        return failure(files, "the parameters of '" + method.name + "' weren't found");
    }
    const std::vector<std::string> declared = parametersOf(files.header, method);
    // Defaults must come last: a parameter without one after one with one doesn't compile.
    bool defaulted = false;
    for (const SignatureParameter& p : parameters) {
        const bool has = p.from >= 0 ? (static_cast<std::size_t>(p.from) < declared.size() &&
                                        declared[static_cast<std::size_t>(p.from)].find('=') != std::string::npos)
                                     : !trim(p.defaultValue).empty();
        if (defaulted && !has) {
            return failure(files, "a parameter without a default value can't come after one with a default");
        }
        defaulted = defaulted || has;
        if (p.from >= 0 && static_cast<std::size_t>(p.from) >= declared.size()) {
            return failure(files, "'" + method.name + "' has no parameter " + std::to_string(p.from + 1));
        }
        if (p.from < 0 && trim(p.declaration).empty()) {
            return failure(files, "a new parameter needs a type and a name");
        }
    }
    const auto listText = [&parameters](const std::vector<std::string>& old, bool withDefaults) {
        std::string out;
        for (std::size_t i = 0; i < parameters.size(); ++i) {
            const SignatureParameter& p = parameters[i];
            std::string one = p.from >= 0 ? old[static_cast<std::size_t>(p.from)] : trim(p.declaration);
            if (p.from >= 0 && !trim(p.declaration).empty()) {
                // The same parameter written anew (its type changed): its default kept unless a new one is given.
                const std::string was = old[static_cast<std::size_t>(p.from)];
                const std::string kept = trim(was.substr(withoutDefaultLength(was)));
                one = trim(p.declaration);
                if (withDefaults && !trim(p.defaultValue).empty()) {
                    one += " = " + trim(p.defaultValue);
                } else if (withDefaults && !kept.empty()) {
                    one += " " + kept;
                }
            }
            if (p.from < 0 && withDefaults && !trim(p.defaultValue).empty()) {
                one += " = " + trim(p.defaultValue);
            }
            out += (i == 0 ? "" : ", ") + one;
        }
        return out;
    };
    TextEdits header(files.header);
    TextEdits source(files.source);
    const std::string newDeclared = listText(declared, true);
    if (newDeclared == files.header.substr(item.parenOpen + 1, item.parenClose - item.parenOpen - 1)) {
        return failure(files, "the parameters are the same");
    }
    header.replace(item.parenOpen + 1, item.parenClose - item.parenOpen - 1, newDeclared);
    const bool defInHeader = method.definitionLine == 0 && method.headerDefinitionLine > 0;
    const std::string& defText = defInHeader ? files.header : files.source;
    TextEdits& defEdits = defInHeader ? header : source;
    if ((method.definitionLine > 0 || defInHeader) && !item.hasBody) {
        const FunctionDefinition def = findDefinition(defText, method.name, defInHeader ? method.headerDefinitionLine : method.definitionLine);
        if (def.found && def.parenClose > def.parenOpen) {
            std::vector<std::string> defined = splitArguments(defText.substr(def.parenOpen + 1, def.parenClose - def.parenOpen - 1));
            if (defined.size() == 1 && defined[0] == "void") {
                defined.clear();
            }
            if (defined.size() != declared.size()) {
                return failure(files, "the definition of '" + method.name + "' has a different number of parameters");
            }
            defEdits.replace(def.parenOpen + 1, def.parenClose - def.parenOpen - 1, listText(defined, false));
        }
    }
    return done(files, header, source);
}

MemberEditResult planDeleteMember(const MemberEditFiles& files, const MemberTarget& member) {
    Found found;
    std::string error;
    if (!findMember(files.header, member, found, error)) {
        return failure(files, error);
    }
    const ClassBody& body = found.body;
    const ClassItem& item = found.item();
    if (item.kind == ClassItem::Kind::Field && item.names.size() > 1) {
        return failure(files, "'" + member.name + "' is declared together with other fields: split the declaration first");
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    header.erase(item.lineStart, item.lineEnd);
    const int emptied = labelLeftEmpty(body, found.index);
    if (emptied >= 0) {
        eraseEmptiedLabel(files.header, body, emptied, item, header);
    }
    const bool defInHeader = member.definitionLine == 0 && member.headerDefinitionLine > 0;
    const std::string& defText = defInHeader ? files.header : files.source;
    TextEdits& defEdits = defInHeader ? header : source;
    if (member.isMethod && (member.definitionLine > 0 || defInHeader) && !item.hasBody) {
        const FunctionDefinition def = findDefinition(defText, member.name, defInHeader ? member.headerDefinitionLine : member.definitionLine);
        if (def.found) {
            std::size_t to = def.lineEnd;
            const std::string& s = defText;
            // One blank line goes with it when it sits between blank lines (or at the end).
            const bool blankBefore = def.lineStart == 0 || (def.lineStart >= 2 && s[def.lineStart - 2] == '\n') ||
                                     (def.lineStart >= 3 && s[def.lineStart - 2] == '\r' && s[def.lineStart - 3] == '\n');
            std::size_t blankEnd = to;
            while (blankEnd < s.size() && (s[blankEnd] == ' ' || s[blankEnd] == '\t' || s[blankEnd] == '\r')) {
                ++blankEnd;
            }
            if (blankEnd < s.size() && s[blankEnd] == '\n' && blankBefore) {
                to = blankEnd + 1;
            } else if (blankEnd >= s.size() && def.lineStart > 0) {
                // the last definition: take the blank line before it instead
                std::size_t from = def.lineStart;
                std::size_t p = from;
                if (p > 0 && s[p - 1] == '\n') {
                    --p;
                    if (p > 0 && s[p - 1] == '\r') {
                        --p;
                    }
                    const std::size_t prevStart = lineStartAt(s, p);
                    if (trim(s.substr(prevStart, p - prevStart)).empty() && prevStart < from) {
                        from = prevStart;
                    }
                }
                defEdits.erase(from, to);
                return done(files, header, source);
            }
            defEdits.erase(def.lineStart, to);
        }
    }
    return done(files, header, source);
}

MemberEditResult planImplement(const MemberEditFiles& files, const std::vector<MemberTarget>& methods,
                               const DefinitionPlace& place) {
    if (methods.empty()) {
        return failure(files, "nothing to implement");
    }
    std::vector<std::pair<Declaration, std::vector<std::string>>> definitions;
    TextEdits header(files.header);
    TextEdits source(files.source);
    for (const MemberTarget& method : methods) {
        Found found;
        std::string error;
        if (!findMember(files.header, method, found, error)) {
            return failure(files, error);
        }
        if (found.item().hasBody) {
            return failure(files, "'" + method.name + "' is defined in the class");
        }
        const Declaration d = parseDeclaration(memberDeclaration(files.header, method));
        if (!d.ok) {
            return failure(files, "'" + method.name + "' could not be read");
        }
        if (definedInClass(files, found.body, method.owner, d)) {
            // A template with no definitions after the class (or no .cpp): the body goes on the declaration.
            const ClassItem& item = found.item();
            if (item.end > 0 && files.header[item.end - 1] == ';') {
                header.replace(item.end - 1, 1, std::string(d.isVoid ? " {}" : " { return {}; }"));
            }
            continue;
        }
        definitions.emplace_back(d, emptyBody(d));
    }
    if (!definitions.empty()) {
        writeDefinitions(files, methods.front().owner, place, definitions, false, header, source);
    }
    return done(files, header, source);
}

MemberEditResult planOverride(const MemberEditFiles& files, const ClassTarget& owner, const std::vector<BaseMethod>& methods,
                              const DefinitionPlace& place) {
    const ClassBody body = scanClass(files.header, owner.name, owner.line);
    if (!body.found) {
        return failure(files, "class " + owner.name + " was not found in the header");
    }
    if (methods.empty()) {
        return failure(files, "nothing to override");
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    std::vector<std::pair<Declaration, std::vector<std::string>>> definitions;
    // Each access's new lines together, so methods going to one section keep their order.
    std::vector<std::pair<MemberAccess, std::string>> bySection;
    for (const BaseMethod& base : methods) {
        const std::string decl = overrideDeclaration(base.declaration);
        const Declaration d = parseDeclaration(decl);
        if (!d.ok) {
            return failure(files, "'" + base.declaration + "' could not be read");
        }
        for (const ClassItem& item : body.items) {
            if (item.kind == ClassItem::Kind::Method && item.name == d.name) {
                const Declaration mine = parseDeclaration(trim(files.header.substr(item.start, (item.hasBody ? item.bodyOpen : item.end) - item.start)));
                if (mine.ok && mine.params == d.params && mine.qualifiers == d.qualifiers) {
                    return failure(files, owner.name + " already overrides '" + d.name + "'");
                }
            }
        }
        const bool inClass = definedInClass(files, body, owner, d);
        std::vector<std::string> bodyLines;
        if (base.isPure) {
            bodyLines = emptyBody(d);
        } else {
            std::string call = base.baseQualifier + "::" + d.name + "(";
            for (std::size_t i = 0; i < d.params.size(); ++i) {
                call += (i > 0 ? ", " : "") + (d.paramNames[i].empty() ? "arg" + std::to_string(i + 1) : d.paramNames[i]);
            }
            call += ");";
            bodyLines.push_back(d.isVoid ? call : "return " + call);
        }
        std::string line;
        if (inClass) {
            // No .cpp: defined in the class.
            std::string params;
            for (std::size_t i = 0; i < d.params.size(); ++i) {
                params += (i > 0 ? ", " : "") + d.params[i] + (d.paramNames[i].empty() ? " arg" + std::to_string(i + 1) : "");
            }
            std::string signature = decl;
            line = body.memberIndent + signature + " {";
            for (const std::string& b : bodyLines) {
                line += " " + b;
            }
            line += bodyLines.empty() ? "}" : " }";
            line += body.newline;
            (void)params;
        } else {
            line = body.memberIndent + decl + ";" + body.newline;
            definitions.emplace_back(d, bodyLines);
        }
        bool merged = false;
        for (auto& section : bySection) {
            if (section.first == base.access) {
                section.second += line;
                merged = true;
            }
        }
        if (!merged) {
            bySection.emplace_back(base.access, line);
        }
    }
    for (const auto& section : bySection) {
        insertInSection(files.header, body, section.first, -1, section.second, header);
    }
    if (!definitions.empty()) {
        writeDefinitions(files, owner, place, definitions, true, header, source);
    }
    return done(files, header, source);
}

std::string baseAsWritten(const std::string& header, const ClassTarget& owner, const std::string& baseName) {
    const ClassBody body = scanClass(header, owner.name, owner.line);
    if (!body.found) {
        return std::string();
    }
    const std::size_t sep = baseName.rfind("::");
    const std::string last = sep == std::string::npos ? baseName : baseName.substr(sep + 2);
    const std::vector<SourceToken> tokens = codeTokens(header, body.keyword, body.open);
    bool inBases = false;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (!inBases) {
            inBases = is(header, tokens[i], ":");
            continue;
        }
        if (tokens[i].kind != SourceToken::Kind::Identifier || !is(header, tokens[i], last.c_str())) {
            continue;
        }
        // Back over the qualifier written before it, forward over its <...>.
        std::size_t from = i;
        while (from >= 2 && is(header, tokens[from - 1], "::") && tokens[from - 2].kind == SourceToken::Kind::Identifier) {
            from -= 2;
        }
        std::size_t to = i + 1;
        if (to < tokens.size() && is(header, tokens[to], "<")) {
            int depth = 0;
            for (; to < tokens.size(); ++to) {
                if (is(header, tokens[to], "<")) {
                    ++depth;
                } else if (is(header, tokens[to], ">")) {
                    --depth;
                } else if (is(header, tokens[to], ">>")) {
                    depth -= 2;
                }
                if (depth <= 0) {
                    ++to;
                    break;
                }
            }
        }
        return joinTokens(header, tokens, from, to);
    }
    return std::string();
}

std::string memberDeclaration(const std::string& header, const MemberTarget& member) {
    Found found;
    std::string error;
    if (!findMember(header, member, found, error)) {
        return std::string();
    }
    const ClassItem& item = found.item();
    const std::vector<SourceToken> tokens = codeTokens(header, item.start, item.end);
    std::size_t from = specifierStart(header, tokens);
    // template<> is part of what a definition needs: keep it.
    if (!tokens.empty() && is(header, tokens[0], "template")) {
        from = tokens[0].begin;
        for (const SourceToken& t : tokens) {
            if (is(header, t, "[") ) {
                break;
            }
        }
    }
    std::size_t to = item.hasBody ? item.bodyOpen : item.end;
    std::string decl = trim(header.substr(from, to - from));
    while (!decl.empty() && decl.back() == ';') {
        decl.pop_back();
        decl = trim(decl);
    }
    return decl;
}

bool memberAccessNow(const std::string& header, const MemberTarget& member, MemberAccess& access) {
    Found found;
    std::string error;
    if (!findMember(header, member, found, error)) {
        return false;
    }
    access = found.item().access;
    return true;
}

std::vector<std::string> friendsOf(const std::string& header, const ClassTarget& owner) {
    std::vector<std::string> out;
    const ClassBody body = scanClass(header, owner.name, owner.line);
    for (const ClassItem& item : body.items) {
        if (item.isFriend && !item.name.empty()) {
            out.push_back(item.name);
        }
    }
    return out;
}

std::vector<std::string> fieldOrder(const std::string& header, const ClassTarget& owner) {
    std::vector<std::string> out;
    const ClassBody body = scanClass(header, owner.name, owner.line);
    for (const ClassItem& item : body.items) {
        if (item.kind == ClassItem::Kind::Field) {
            for (const std::string& name : item.names) {
                out.push_back(name);
            }
        }
    }
    return out;
}

// --- CL-3d: templates, new classes, parameters ------------------------------------------------------------------

namespace {

bool isKeyword(const std::string& w) {
    static const char* const words[] = { "alignas", "alignof", "and", "asm", "break", "case", "catch", "class", "concept",
                                         "const_cast", "continue", "decltype", "default", "delete", "do", "dynamic_cast",
                                         "else", "enum", "explicit", "export", "extern", "false", "for", "friend", "goto",
                                         "if", "inline", "mutable", "namespace", "new", "noexcept", "not", "nullptr",
                                         "operator", "or", "private", "protected", "public", "register", "reinterpret_cast",
                                         "requires", "return", "sizeof", "static", "static_assert", "static_cast", "switch",
                                         "template", "this", "throw", "true", "try", "typedef", "typeid", "union", "using",
                                         "virtual", "while", "constexpr", "consteval", "constinit", "co_await", "co_return",
                                         "co_yield", "thread_local", "xor" };
    for (const char* x : words) {
        if (w == x) {
            return true;
        }
    }
    return isTypeKeyword(w);
}

std::string lowered(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// Past the end of the line `pos` is on (past its newline).
std::size_t lineEndAt(const std::string& s, std::size_t pos) {
    while (pos < s.size() && s[pos] != '\n') {
        ++pos;
    }
    return pos < s.size() ? pos + 1 : pos;
}

bool onlyBlanks(const std::string& s, std::size_t from, std::size_t to) {
    for (std::size_t i = from; i < to; ++i) {
        if (s[i] != ' ' && s[i] != '\t') {
            return false;
        }
    }
    return true;
}

bool blankLine(const std::string& s, std::size_t lineStart) {
    std::size_t i = lineStart;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) {
        ++i;
    }
    return i >= s.size() || s[i] == '\n';
}

// The line after the class's closing `};`.
std::size_t classEndLine(const std::string& h, const ClassBody& body) {
    return lineEndAt(h, body.close);
}

// Removes whole lines [from, to) and one blank line with them when they sat between blank lines (or at the end).
void eraseLines(const std::string& s, std::size_t from, std::size_t to, TextEdits& edits) {
    const bool blankBefore = from == 0 || blankLine(s, lineStartAt(s, from - 1));
    if (to < s.size() && blankLine(s, to) && blankBefore) {
        to = lineEndAt(s, to);
    } else if (to >= s.size() && from > 0 && blankBefore) {
        from = lineStartAt(s, from - 1);
    }
    edits.erase(from, to);
}

// "<T, N, Ts...>" -> {T, N, Ts}.
std::vector<std::string> argumentNames(const std::string& arguments) {
    std::vector<std::string> out;
    std::string inner = arguments;
    if (inner.size() >= 2 && inner.front() == '<' && inner.back() == '>') {
        inner = inner.substr(1, inner.size() - 2);
    }
    for (std::string a : splitArguments(inner)) {
        if (a.size() > 3 && a.compare(a.size() - 3, 3, "...") == 0) {
            a.resize(a.size() - 3);
        }
        if (!trim(a).empty()) {
            out.push_back(trim(a));
        }
    }
    return out;
}

// A parameter without its default: "int N = 4" -> "int N".
std::string withoutDefault(const std::string& parameter) {
    int depth = 0;
    for (std::size_t i = 0; i < parameter.size(); ++i) {
        const char c = parameter[i];
        if (c == '<' || c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == '>' || c == ')' || c == ']' || c == '}') {
            --depth;
        } else if (c == '=' && depth == 0) {
            return trim(parameter.substr(0, i));
        }
    }
    return trim(parameter);
}

// Identifier tokens `word` in [from, to), not a member named after a `.`, `->` or `::`.
std::vector<SourceToken> wordUses(const std::string& s, std::size_t from, std::size_t to, const std::string& word) {
    std::vector<SourceToken> out;
    if (word.empty() || from >= to) {
        return out;
    }
    const std::vector<SourceToken> tokens = codeTokens(s, from, to);
    for (std::size_t k = 0; k < tokens.size(); ++k) {
        if (tokens[k].kind != Kind::Identifier || !is(s, tokens[k], word.c_str())) {
            continue;
        }
        if (k > 0 && (is(s, tokens[k - 1], ".") || is(s, tokens[k - 1], "->") || is(s, tokens[k - 1], "::"))) {
            continue;
        }
        out.push_back(tokens[k]);
    }
    return out;
}

// Past a `template <...>` head that starts at tokens[k]: the index after its `>`; k when there is none.
std::size_t headEnd(const std::string& s, const std::vector<SourceToken>& tokens, std::size_t k) {
    if (k + 1 >= tokens.size() || !is(s, tokens[k], "template") || !is(s, tokens[k + 1], "<")) {
        return k;
    }
    int depth = 0;
    for (std::size_t i = k + 1; i < tokens.size(); ++i) {
        if (is(s, tokens[i], "<")) {
            ++depth;
        } else if (is(s, tokens[i], ">")) {
            --depth;
        } else if (is(s, tokens[i], ">>")) {
            depth -= 2;
        }
        if (depth <= 0) {
            return i + 1;
        }
    }
    return k;
}

// The class token in a definition's qualifier (`geo::Box<T>::` gives Box): its end and the end of its arguments
// (== its end when it has none). False if the qualifier doesn't name the class.
bool qualifierClass(const std::string& s, const FunctionDefinition& d, const std::string& className, std::size_t& nameEnd,
                    std::size_t& argsEnd) {
    const std::vector<SourceToken> tokens = codeTokens(s, d.qualifierBegin, d.nameBegin);
    for (std::size_t k = tokens.size(); k-- > 0;) {
        if (tokens[k].kind != Kind::Identifier || !is(s, tokens[k], className.c_str())) {
            continue;
        }
        nameEnd = argsEnd = tokens[k].end;
        if (k + 1 < tokens.size() && is(s, tokens[k + 1], "<")) {
            int depth = 0;
            for (std::size_t i = k + 1; i < tokens.size(); ++i) {
                if (is(s, tokens[i], "<")) {
                    ++depth;
                } else if (is(s, tokens[i], ">")) {
                    --depth;
                } else if (is(s, tokens[i], ">>")) {
                    depth -= 2;
                }
                if (depth <= 0) {
                    argsEnd = tokens[i].end;
                    break;
                }
            }
        }
        return true;
    }
    return false;
}

// A definition's text (comments above it included) as it goes elsewhere: `heads` written above it (after its
// comments), its qualifier's class given `arguments` ("" takes them away). Text before `dropTo` (a head) is left out.
std::string movedDefinition(const std::string& s, const FunctionDefinition& d, const std::string& className,
                            const std::string& heads, const std::string& arguments, const std::string& nl,
                            std::size_t dropTo = 0) {
    const std::size_t startLine = lineStartAt(s, d.start);
    const std::string indent = onlyBlanks(s, startLine, d.start) ? s.substr(startLine, d.start - startLine) : std::string();
    std::size_t nameEnd = d.nameBegin;
    std::size_t argsEnd = d.nameBegin;
    const bool named = qualifierClass(s, d, className, nameEnd, argsEnd);
    const std::size_t from = dropTo > d.start ? dropTo : d.start;
    std::string out = s.substr(d.lineStart, startLine > d.lineStart ? startLine - d.lineStart : 0);
    out += heads.empty() ? std::string() : indent + heads;
    out += indent;
    if (named) {
        out += s.substr(from, nameEnd - from) + arguments + s.substr(argsEnd, d.lineEnd - argsEnd);
    } else {
        out += s.substr(from, d.lineEnd - from);
    }
    if (out.empty() || out.back() != '\n') {
        out += nl;
    }
    return out;
}

// The file's own #include lines that `to` doesn't have (the class's own header left out), inserted after `to`'s last
// #include (or its #pragma once).
void carryIncludes(const std::string& from, const std::string& ownHeader, const std::string& to, TextEdits& edits) {
    const std::string nl = newlineOf(to);
    std::vector<std::string> have;
    std::size_t after = std::string::npos;
    for (const SourceToken& t : tokenizeCpp(to)) {
        if (t.kind != Kind::Directive) {
            continue;
        }
        const std::string line = trim(text(to, t));
        if (line.rfind("#include", 0) == 0 || line.rfind("#pragma once", 0) == 0) {
            have.push_back(line);
            after = lineEndAt(to, t.begin);
        }
    }
    std::string own = ownHeader;
    const std::size_t slash = own.find_last_of("/\\");
    if (slash != std::string::npos) {
        own = own.substr(slash + 1);
    }
    std::string lines;
    for (const SourceToken& t : tokenizeCpp(from)) {
        if (t.kind != Kind::Directive) {
            continue;
        }
        const std::string line = trim(text(from, t));
        if (line.rfind("#include", 0) != 0) {
            continue;
        }
        const std::size_t open = line.find_first_of("\"<");
        const std::size_t close = line.find_last_of("\">");
        if (open != std::string::npos && close != std::string::npos && close > open) {
            const std::string spelled = line.substr(open + 1, close - open - 1);
            const std::size_t s2 = spelled.find_last_of('/');
            if ((s2 == std::string::npos ? spelled : spelled.substr(s2 + 1)) == own) {
                continue;
            }
        }
        bool present = false;
        for (const std::string& h : have) {
            present = present || h == line;
        }
        if (!present) {
            lines += line + nl;
            have.push_back(line);
        }
    }
    if (lines.empty()) {
        return;
    }
    if (after == std::string::npos) {
        edits.insert(0, lines + nl);
    } else {
        edits.insert(after, lines);
    }
}

// What is left is only includes, comments, blank lines, `using` lines and namespace braces.
bool onlyScaffolding(const std::string& s) {
    const std::vector<SourceToken> tokens = tokenizeCpp(s);
    for (std::size_t k = 0; k < tokens.size(); ++k) {
        const SourceToken& t = tokens[k];
        if (t.kind == Kind::Comment || t.kind == Kind::Directive || is(s, t, "}") || is(s, t, ";")) {
            continue;
        }
        if (is(s, t, "namespace")) {
            while (k + 1 < tokens.size() && !is(s, tokens[k + 1], "{")) {
                ++k;
            }
            ++k;
            continue;
        }
        if (is(s, t, "using")) {
            while (k + 1 < tokens.size() && !is(s, tokens[k + 1], ";")) {
                ++k;
            }
            continue;
        }
        return false;
    }
    return true;
}

// The parameters in (open, close) with their offsets (top-level commas).
std::vector<std::pair<std::size_t, std::size_t>> parameterRanges(const std::string& s, std::size_t open, std::size_t close) {
    std::vector<std::pair<std::size_t, std::size_t>> out;
    const std::string inside = trim(s.substr(open + 1, close - open - 1));
    if (inside.empty() || inside == "void") {
        return out;
    }
    int depth = 0;
    std::size_t begin = open + 1;
    for (std::size_t i = open + 1; i < close; ++i) {
        const char c = s[i];
        if (c == '<' || c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == '>' || c == ')' || c == ']' || c == '}') {
            --depth;
        } else if (c == ',' && depth == 0) {
            out.emplace_back(begin, i);
            begin = i + 1;
        }
    }
    out.emplace_back(begin, close);
    return out;
}

// A parameter's name token in [from, to) (before its default); false when it is unnamed. `typeEnd`: where a name
// would go (past the type).
bool parameterName(const std::string& s, std::size_t from, std::size_t to, SourceToken& name, std::size_t& typeEnd) {
    std::vector<SourceToken> tokens;
    int depth = 0;
    for (const SourceToken& t : codeTokens(s, from, to)) {
        if (is(s, t, "<") || is(s, t, "(")) {
            ++depth;
        } else if (is(s, t, ">") || is(s, t, ")")) {
            --depth;
        } else if (is(s, t, ">>")) {
            depth -= 2;
        }
        if (depth == 0 && (is(s, t, "=") || is(s, t, "["))) {
            break;
        }
        tokens.push_back(t);
    }
    if (tokens.empty()) {
        typeEnd = from;
        return false;
    }
    typeEnd = tokens.back().end;
    const SourceToken& last = tokens.back();
    if (tokens.size() < 2 || last.kind != Kind::Identifier || isKeyword(text(s, last)) || is(s, tokens[tokens.size() - 2], "::")) {
        return false;
    }
    name = last;
    typeEnd = tokens[tokens.size() - 2].end;
    return true;
}

// Where a function's return type starts (past attributes, template heads and specifiers) in [from, to).
std::size_t returnTypeStart(const std::string& s, std::size_t from, std::size_t to) {
    static const char* specifiers[] = { "virtual", "static", "inline", "explicit", "constexpr", "consteval", "friend" };
    const std::vector<SourceToken> tokens = codeTokens(s, from, to);
    const std::size_t at = specifierStart(s, tokens);
    std::size_t k = 0;
    while (k < tokens.size() && tokens[k].begin < at) {
        ++k;
    }
    for (; k < tokens.size(); ++k) {
        bool specifier = false;
        for (const char* w : specifiers) {
            specifier = specifier || is(s, tokens[k], w);
        }
        if (!specifier) {
            return tokens[k].begin;
        }
    }
    return to;
}

std::string scopeOpen(const std::string& scope, const std::string& nl) {
    return "namespace " + scope + " {" + nl;
}
std::string scopeClose(const std::string& scope, const std::string& nl) {
    return "}  // namespace " + scope + nl;
}

// The whole text formatted with the .clang-format above `path` (none: as written).
std::string formatAll(const std::string& path, const std::string& text) {
    return formatWritten(path, text, { { 0, text.size() } });
}

// Inserts the definitions after the class's last out-of-line definition in the header, else after the class.
void insertAfterClass(const std::string& h, const ClassBody& body, const std::string& className, const std::string& moved,
                      const std::string& nl, TextEdits& header) {
    const FunctionDefinition last = lastDefinitionAfter(h, body, className);
    const std::size_t at = last.found ? last.lineEnd : classEndLine(h, body);
    header.insert(at, (at > 0 && h[at - 1] != '\n' ? nl : std::string()) + moved);
}

}  // namespace

bool isCppIdentifier(const std::string& name) {
    if (name.empty() || !(std::isalpha(static_cast<unsigned char>(name[0])) != 0 || name[0] == '_')) {
        return false;
    }
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '_') {
            return false;
        }
    }
    return !isKeyword(name);
}

std::string snakeCase(const std::string& name) {
    std::string out;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (std::isupper(c) != 0 && i > 0) {
            const unsigned char prev = static_cast<unsigned char>(name[i - 1]);
            const bool nextLower = i + 1 < name.size() && std::islower(static_cast<unsigned char>(name[i + 1])) != 0;
            if (std::islower(prev) != 0 || std::isdigit(prev) != 0 || (std::isupper(prev) != 0 && nextLower)) {
                out += '_';
            }
        }
        out += static_cast<char>(std::tolower(c));
    }
    return out;
}

std::string fileStemFor(const std::string& className, const std::string& neighbourStem, const std::string& neighbourClass) {
    if (!neighbourStem.empty() && neighbourStem == neighbourClass) {
        return className;   // the project names its files as its classes
    }
    if (!neighbourStem.empty() && neighbourStem != snakeCase(neighbourClass) && neighbourStem == lowered(neighbourClass)) {
        return lowered(className);
    }
    return snakeCase(className);
}

NewClassFiles newClassFiles(const NewClassRequest& request) {
    const std::string nl = request.newline.empty() ? "\n" : request.newline;
    NewClassFiles out;
    std::string h = "#pragma once" + nl + nl;
    if (!request.scope.empty()) {
        h += scopeOpen(request.scope, nl) + nl;
    }
    if (!request.templateParams.empty()) {
        h += "template <";
        for (std::size_t i = 0; i < request.templateParams.size(); ++i) {
            h += (i == 0 ? "" : ", ") + request.templateParams[i];
        }
        h += ">" + nl;
    }
    h += "class " + request.name + " {" + nl + "public:" + nl + "};" + nl;
    if (!request.scope.empty()) {
        h += nl + scopeClose(request.scope, nl);
    }
    out.header = formatAll(request.headerPath, h);
    if (request.templateParams.empty()) {
        std::string s = "#include \"" + request.include + "\"" + nl;
        if (!request.scope.empty()) {
            s += nl + scopeOpen(request.scope, nl) + nl + scopeClose(request.scope, nl);
        }
        out.source = formatAll(request.sourcePath, s);
    }
    return out;
}

MemberEditResult planMakeTemplate(const MemberEditFiles& files, const ClassTarget& owner, const std::string& parameter) {
    const std::string& h = files.header;
    const ClassBody body = scanClass(h, owner.name, owner.line);
    if (!body.found) {
        return failure(files, "class " + owner.name + " was not found in the header");
    }
    if (!body.templateHead.empty()) {
        return failure(files, "'" + owner.name + "' is already a template");
    }
    const std::string head = "template <" + trim(parameter) + ">";
    const std::string arguments = templateArgumentsOf(head);
    if (arguments.empty()) {
        return failure(files, "'" + parameter + "' isn't a template parameter");
    }
    const std::string nl = body.newline;
    TextEdits header(h);
    TextEdits source(files.source);
    const std::size_t keywordLine = lineStartAt(h, body.keyword);
    if (onlyBlanks(h, keywordLine, body.keyword)) {
        header.insert(keywordLine, body.classIndent + head + nl);
    } else {
        header.insert(body.keyword, head + " ");
    }
    const std::string definitionHead = "template <" + withoutDefault(parameter) + ">";
    std::string moved;
    std::vector<FunctionDefinition> defs;
    if (hasSource(files)) {
        defs = definitionsOf(files.source, owner.name);
    }
    for (const FunctionDefinition& d : defs) {
        moved += nl + movedDefinition(files.source, d, owner.name, definitionHead + nl, arguments, nl);
        eraseLines(files.source, d.lineStart, d.lineEnd, source);
    }
    if (!moved.empty()) {
        insertAfterClass(h, body, owner.name, moved, nl, header);
        carryIncludes(files.source, files.headerPath, h, header);
    }
    MemberEditResult r = done(files, header, source);
    r.sourceEmptied = hasSource(files) && onlyScaffolding(r.source);
    return r;
}

MemberEditResult planAddTemplateParameter(const MemberEditFiles& files, const ClassTarget& owner, const std::string& parameter) {
    const std::string& h = files.header;
    const ClassBody body = scanClass(h, owner.name, owner.line);
    if (!body.found) {
        return failure(files, "class " + owner.name + " was not found in the header");
    }
    if (body.templateHead.empty()) {
        return planMakeTemplate(files, owner, parameter);
    }
    const std::string arguments = templateArgumentsOf("template <" + trim(parameter) + ">");
    const std::vector<std::string> names = argumentNames(arguments);
    if (names.size() != 1) {
        return failure(files, "'" + parameter + "' isn't a template parameter");
    }
    for (const std::string& n : argumentNames(body.templateArguments)) {
        if (n == names[0]) {
            return failure(files, owner.name + " already has a parameter named " + n + ".");
        }
    }
    const std::string argument = arguments.substr(1, arguments.size() - 2);
    TextEdits header(h);
    const std::vector<SourceToken> headTokens = codeTokens(h, body.templateStart, body.keyword);
    const std::size_t end = headEnd(h, headTokens, 0);
    if (end <= 3) {
        return failure(files, "'" + owner.name + "' is a specialization: its parameters can't be changed here");
    }
    header.insert(headTokens[end - 1].end - 1, ", " + trim(parameter));
    for (const FunctionDefinition& d : definitionsOf(h, owner.name, body.close)) {
        const std::vector<SourceToken> tokens = codeTokens(h, d.start, d.nameBegin);
        const std::size_t e = headEnd(h, tokens, 0);
        if (e > 0) {
            header.insert(tokens[e - 1].end - 1, ", " + withoutDefault(parameter));
        }
        std::size_t nameEnd = 0;
        std::size_t argsEnd = 0;
        if (qualifierClass(h, d, owner.name, nameEnd, argsEnd) && argsEnd > nameEnd) {
            header.insert(argsEnd - 1, ", " + argument);
        }
    }
    TextEdits source(files.source);
    return done(files, header, source);
}

MemberEditResult planRenameTemplateParameter(const MemberEditFiles& files, const ClassTarget& owner, const std::string& from,
                                             const std::string& to) {
    const std::string& h = files.header;
    const ClassBody body = scanClass(h, owner.name, owner.line);
    if (!body.found) {
        return failure(files, "class " + owner.name + " was not found in the header");
    }
    const std::string name = trim(to);
    if (!isCppIdentifier(name)) {
        return failure(files, "'" + name + "' isn't a C++ name.");
    }
    bool known = false;
    for (const std::string& n : argumentNames(body.templateArguments)) {
        known = known || n == from;
    }
    if (!known) {
        return failure(files, owner.name + " has no template parameter " + from);
    }
    if (name == from) {
        return failure(files, "the name is the same");
    }
    const std::vector<FunctionDefinition> defs = definitionsOf(h, owner.name, body.close);
    bool taken = !wordUses(h, body.templateStart, body.close, name).empty();
    for (const FunctionDefinition& d : defs) {
        taken = taken || !wordUses(h, d.start, d.end, name).empty();
    }
    if (taken) {
        return failure(files, owner.name + " already uses the name " + name + ".");
    }
    TextEdits header(h);
    for (const SourceToken& t : wordUses(h, body.templateStart, body.close, from)) {
        header.replace(t.begin, t.end - t.begin, name);
    }
    for (const FunctionDefinition& d : defs) {
        for (const SourceToken& t : wordUses(h, d.start, d.end, from)) {
            header.replace(t.begin, t.end - t.begin, name);
        }
    }
    TextEdits source(files.source);
    return done(files, header, source);
}

MemberEditResult planRemoveTemplate(const MemberEditFiles& files, const ClassTarget& owner, const std::string& include,
                                    const std::string& scope) {
    const std::string& h = files.header;
    const ClassBody body = scanClass(h, owner.name, owner.line);
    if (!body.found) {
        return failure(files, "class " + owner.name + " was not found in the header");
    }
    if (body.templateHead.empty()) {
        return failure(files, "'" + owner.name + "' isn't a template");
    }
    if (files.sourcePath.empty()) {
        return failure(files, "there is no .cpp for " + owner.name + "'s definitions");
    }
    const std::vector<std::string> names = argumentNames(body.templateArguments);
    const std::vector<FunctionDefinition> defs = definitionsOf(h, owner.name, body.close);
    for (const std::string& n : names) {
        bool used = !wordUses(h, body.keyword, body.close, n).empty();
        for (const FunctionDefinition& d : defs) {
            const std::vector<SourceToken> tokens = codeTokens(h, d.start, d.nameBegin);
            const std::size_t e = headEnd(h, tokens, 0);
            const std::size_t afterHead = e > 0 && e < tokens.size() ? tokens[e].begin : d.start;
            std::size_t nameEnd = d.qualifierBegin;
            std::size_t argsEnd = d.qualifierBegin;
            qualifierClass(h, d, owner.name, nameEnd, argsEnd);
            used = used || !wordUses(h, afterHead, nameEnd, n).empty() || !wordUses(h, argsEnd, d.end, n).empty();
        }
        if (used) {
            return failure(files, owner.name + "'s members use " + n + ": change those first.");
        }
    }
    const std::string nl = body.newline;
    TextEdits header(h);
    TextEdits source(files.source);
    const std::size_t headLine = lineStartAt(h, body.templateStart);
    const std::size_t keywordLine = lineStartAt(h, body.keyword);
    if (headLine != keywordLine && onlyBlanks(h, headLine, body.templateStart) && onlyBlanks(h, keywordLine, body.keyword)) {
        header.erase(headLine, keywordLine);
    } else {
        header.erase(body.templateStart, body.keyword);
    }
    std::string moved;
    for (const FunctionDefinition& d : defs) {
        const std::vector<SourceToken> tokens = codeTokens(h, d.start, d.nameBegin);
        const std::size_t e = headEnd(h, tokens, 0);
        moved += nl + movedDefinition(h, d, owner.name, std::string(), std::string(), nl, e > 0 && e < tokens.size() ? tokens[e].begin : 0);
        eraseLines(h, d.lineStart, d.lineEnd, header);
    }
    const auto wrapped = [&]() { return scope.empty() ? moved : nl + scopeOpen(scope, nl) + moved + nl + scopeClose(scope, nl); };
    if (files.source.empty()) {
        std::string s = "#include \"" + include + "\"" + nl;
        if (!moved.empty()) {
            s += wrapped();
        } else if (!scope.empty()) {
            s += nl + scopeOpen(scope, nl) + nl + scopeClose(scope, nl);
        }
        source.insert(0, s);
    } else if (!moved.empty()) {
        source.insert(files.source.size(), (files.source.back() != '\n' ? nl : std::string()) + wrapped());
    }
    return done(files, header, source);
}

MemberEditResult planMemberTemplate(const MemberEditFiles& files, const MemberTarget& method, bool on, const std::string& parameter,
                                    const DefinitionPlace& place) {
    Found found;
    std::string error;
    if (!method.isMethod) {
        return failure(files, "'" + method.name + "' is not a method");
    }
    if (!findMember(files.header, method, found, error)) {
        return failure(files, error);
    }
    const std::string& h = files.header;
    const ClassBody& body = found.body;
    const ClassItem& item = found.item();
    if (item.kind != ClassItem::Kind::Method) {
        return failure(files, "'" + method.name + "' is not a method");
    }
    const std::string nl = body.newline;
    const std::vector<SourceToken> tokens = codeTokens(h, item.start, item.end);
    const std::size_t declHead = headEnd(h, tokens, 0);
    TextEdits header(h);
    TextEdits source(files.source);
    const bool defInHeader = method.definitionLine == 0 && method.headerDefinitionLine > 0;
    FunctionDefinition def;
    if (!item.hasBody && method.definitionLine > 0) {
        def = findDefinition(files.source, method.name, method.definitionLine);
    } else if (!item.hasBody && defInHeader) {
        def = findDefinition(h, method.name, method.headerDefinitionLine);
    }
    if (on) {
        if (declHead > 0) {
            return failure(files, "'" + method.name + "' is already a member template");
        }
        const std::string head = "template <" + trim(parameter) + ">";
        if (templateArgumentsOf(head).empty()) {
            return failure(files, "'" + parameter + "' isn't a template parameter");
        }
        const std::size_t line = lineStartAt(h, item.start);
        const std::string indent = onlyBlanks(h, line, item.start) ? h.substr(line, item.start - line) : body.memberIndent;
        header.insert(item.start, head + nl + indent);
        const std::string defHead = "template <" + withoutDefault(parameter) + ">";
        if (def.found && !defInHeader) {
            // A template is defined in the header: after the class's definitions there.
            const std::string heads = (body.templateHead.empty() ? std::string() : body.templateHead + nl) + defHead + nl;
            insertAfterClass(h, body, method.owner.name,
                             nl + movedDefinition(files.source, def, method.owner.name, heads, body.templateArguments, nl), nl, header);
            eraseLines(files.source, def.lineStart, def.lineEnd, source);
            carryIncludes(files.source, files.headerPath, h, header);
        } else if (def.found) {
            const std::vector<SourceToken> dt = codeTokens(h, def.start, def.nameBegin);
            const std::size_t e = headEnd(h, dt, 0);
            const std::size_t dl = lineStartAt(h, def.start);
            const std::string dIndent = onlyBlanks(h, dl, def.start) ? h.substr(dl, def.start - dl) : std::string();
            header.insert(e > 0 && e < dt.size() ? dt[e].begin : def.start, defHead + nl + dIndent);
        }
        MemberEditResult r = done(files, header, source);
        r.sourceEmptied = hasSource(files) && r.sourceChanged && onlyScaffolding(r.source);
        return r;
    }
    if (declHead == 0 || declHead >= tokens.size()) {
        return failure(files, "'" + method.name + "' isn't a member template");
    }
    const std::string declHeadText = h.substr(tokens[0].begin, tokens[declHead - 1].end - tokens[0].begin);
    const std::vector<std::string> names = argumentNames(templateArgumentsOf(declHeadText));
    std::size_t memberHeadBegin = 0;
    std::size_t memberHeadEnd = 0;   // the next token's start
    if (def.found && defInHeader) {
        const std::vector<SourceToken> dt = codeTokens(h, def.start, def.nameBegin);
        const std::size_t k = body.templateHead.empty() ? 0 : headEnd(h, dt, 0);
        const std::size_t e = headEnd(h, dt, k);
        if (e > k && e < dt.size()) {
            memberHeadBegin = dt[k].begin;
            memberHeadEnd = dt[e].begin;
        }
    }
    for (const std::string& n : names) {
        bool used = !wordUses(h, tokens[declHead].begin, item.end, n).empty();
        if (def.found) {
            const std::string& dtext = defInHeader ? h : files.source;
            used = used || !wordUses(dtext, memberHeadEnd > 0 ? memberHeadEnd : def.start, def.end, n).empty();
        }
        if (used) {
            return failure(files, "'" + method.name + "' uses " + n + ": change that first.");
        }
    }
    header.erase(tokens[0].begin, tokens[declHead].begin);
    if (def.found && defInHeader && memberHeadEnd > 0) {
        if (body.templateHead.empty() && hasSource(files)) {
            // Not a template any more: defined out of line in a header, every file including it would define it. It
            // goes back to the .cpp.
            FunctionDefinition after;
            if (!place.afterName.empty()) {
                after = findDefinition(files.source, place.afterName, place.afterLine);
            }
            const std::string snl = newlineOf(files.source.empty() ? h : files.source);
            const std::string moved = snl + movedDefinition(h, def, method.owner.name, std::string(), std::string(), snl, memberHeadEnd);
            const std::size_t at = after.found ? after.lineEnd : files.source.size();
            source.insert(at, (at > 0 && files.source[at - 1] != '\n' ? snl : std::string()) + moved);
            eraseLines(h, def.lineStart, def.lineEnd, header);
        } else {
            header.erase(memberHeadBegin, memberHeadEnd);
            if (body.templateHead.empty()) {
                header.insert(memberHeadEnd, "inline ");
            }
        }
    }
    return done(files, header, source);
}

MemberEditResult planReturnType(const MemberEditFiles& files, const MemberTarget& method, const std::string& type) {
    Found found;
    std::string error;
    if (!method.isMethod) {
        return failure(files, "'" + method.name + "' is not a method");
    }
    if (!findMember(files.header, method, found, error)) {
        return failure(files, error);
    }
    const std::string& h = files.header;
    const ClassItem& item = found.item();
    const std::string written = trim(type);
    if (written.empty()) {
        return failure(files, "the type can't be empty");
    }
    const std::size_t from = returnTypeStart(h, item.start, item.nameBegin);
    if (from >= item.nameBegin || method.name == method.owner.name || (!method.name.empty() && method.name[0] == '~')) {
        return failure(files, "'" + method.name + "' has no return type");
    }
    if (trim(h.substr(from, item.nameBegin - from)) == written) {
        return failure(files, "'" + method.name + "' already returns " + written);
    }
    TextEdits header(h);
    TextEdits source(files.source);
    header.replace(from, item.nameBegin - from, written + " ");
    const bool defInHeader = method.definitionLine == 0 && method.headerDefinitionLine > 0;
    if (!item.hasBody && (method.definitionLine > 0 || defInHeader)) {
        const std::string& dtext = defInHeader ? h : files.source;
        const FunctionDefinition d = findDefinition(dtext, method.name, defInHeader ? method.headerDefinitionLine : method.definitionLine);
        if (d.found) {
            const std::size_t df = returnTypeStart(dtext, d.start, d.qualifierBegin);
            if (df < d.qualifierBegin) {
                (defInHeader ? header : source).replace(df, d.qualifierBegin - df, written + " ");
            }
        }
    }
    return done(files, header, source);
}

std::string returnTypeOf(const std::string& header, const MemberTarget& method) {
    Found found;
    std::string error;
    if (!method.isMethod || !findMember(header, method, found, error)) {
        return std::string();
    }
    const ClassItem& item = found.item();
    const std::size_t from = returnTypeStart(header, item.start, item.nameBegin);
    return from < item.nameBegin ? trim(header.substr(from, item.nameBegin - from)) : std::string();
}

MemberEditResult planRenameParameter(const MemberEditFiles& files, const MemberTarget& method, std::size_t index,
                                     const std::string& newName) {
    Found found;
    std::string error;
    if (!method.isMethod) {
        return failure(files, "'" + method.name + "' is not a method");
    }
    if (!findMember(files.header, method, found, error)) {
        return failure(files, error);
    }
    const std::string& h = files.header;
    const ClassItem& item = found.item();
    const std::string name = trim(newName);
    if (!isCppIdentifier(name)) {
        return failure(files, "'" + name + "' isn't a C++ name.");
    }
    const std::vector<std::pair<std::size_t, std::size_t>> params = parameterRanges(h, item.parenOpen, item.parenClose);
    if (index >= params.size()) {
        return failure(files, "'" + method.name + "' has no parameter " + std::to_string(index + 1));
    }
    std::string oldName;
    for (std::size_t i = 0; i < params.size(); ++i) {
        SourceToken t;
        std::size_t typeEnd = 0;
        if (parameterName(h, params[i].first, params[i].second, t, typeEnd)) {
            if (i == index) {
                oldName = text(h, t);
            } else if (text(h, t) == name) {
                return failure(files, method.name + " already has a parameter named " + name + ".");
            }
        }
    }
    if (oldName == name) {
        return failure(files, "the name is the same");
    }
    TextEdits header(h);
    TextEdits source(files.source);
    const auto renameIn = [&](const std::string& s, std::size_t open, std::size_t close, std::size_t bodyOpen, std::size_t end,
                              TextEdits& edits) -> bool {
        const std::vector<std::pair<std::size_t, std::size_t>> ps = parameterRanges(s, open, close);
        if (index >= ps.size()) {
            return true;
        }
        SourceToken t;
        std::size_t typeEnd = 0;
        std::string here;
        if (parameterName(s, ps[index].first, ps[index].second, t, typeEnd)) {
            here = text(s, t);
            edits.replace(t.begin, t.end - t.begin, name);
        } else {
            edits.insert(typeEnd, " " + name);
        }
        if (bodyOpen > 0 && bodyOpen < end) {
            if (!wordUses(s, bodyOpen, end, name).empty()) {
                return false;
            }
            for (const SourceToken& u : wordUses(s, bodyOpen, end, here)) {
                edits.replace(u.begin, u.end - u.begin, name);
            }
        }
        return true;
    };
    if (!renameIn(h, item.parenOpen, item.parenClose, item.hasBody ? item.bodyOpen : 0, item.end, header)) {
        return failure(files, name + " is already used in " + method.name + ".");
    }
    const bool defInHeader = method.definitionLine == 0 && method.headerDefinitionLine > 0;
    if (!item.hasBody && (method.definitionLine > 0 || defInHeader)) {
        const std::string& dtext = defInHeader ? h : files.source;
        const FunctionDefinition d = findDefinition(dtext, method.name, defInHeader ? method.headerDefinitionLine : method.definitionLine);
        if (d.found && !renameIn(dtext, d.parenOpen, d.parenClose, d.bodyOpen, d.end, defInHeader ? header : source)) {
            return failure(files, name + " is already used in " + method.name + ".");
        }
    }
    return done(files, header, source);
}

std::vector<std::string> parameterNamesOf(const std::string& header, const MemberTarget& method) {
    Found found;
    std::string error;
    std::vector<std::string> out;
    if (!method.isMethod || !findMember(header, method, found, error)) {
        return out;
    }
    const ClassItem& item = found.item();
    for (const auto& p : parameterRanges(header, item.parenOpen, item.parenClose)) {
        SourceToken t;
        std::size_t typeEnd = 0;
        out.push_back(parameterName(header, p.first, p.second, t, typeEnd) ? text(header, t) : std::string());
    }
    return out;
}

std::string memberTemplateHeadOf(const std::string& header, const MemberTarget& method) {
    Found found;
    std::string error;
    if (!method.isMethod || !findMember(header, method, found, error)) {
        return std::string();
    }
    const ClassItem& item = found.item();
    const std::vector<SourceToken> tokens = codeTokens(header, item.start, item.end);
    const std::size_t e = headEnd(header, tokens, 0);
    return e > 0 ? header.substr(tokens[0].begin, tokens[e - 1].end - tokens[0].begin) : std::string();
}


// --- Move to Namespace (CL-3d) --------------------------------------------------------------------------------------

namespace {

// A `namespace a::b {` block: where its name is written and its braces.
struct NamespaceBlock {
    std::string name;
    std::size_t keyword = 0;
    std::size_t nameBegin = 0;
    std::size_t nameEnd = 0;
    std::size_t open = 0;
    std::size_t close = 0;   // the matching `}`
};

std::vector<NamespaceBlock> namespaceBlocks(const std::string& s) {
    std::vector<NamespaceBlock> out;
    const std::vector<SourceToken> tokens = tokenizeCpp(s);
    std::vector<std::size_t> stack;   // indices into out, or npos for another brace
    for (std::size_t k = 0; k < tokens.size(); ++k) {
        const SourceToken& t = tokens[k];
        if (is(s, t, "namespace")) {
            NamespaceBlock b;
            b.keyword = t.begin;
            std::size_t j = k + 1;
            while (j < tokens.size() && (tokens[j].kind == Kind::Identifier || is(s, tokens[j], "::"))) {
                if (b.name.empty() && tokens[j].kind == Kind::Identifier) {
                    b.nameBegin = tokens[j].begin;
                }
                b.name += s.substr(tokens[j].begin, tokens[j].end - tokens[j].begin);
                b.nameEnd = tokens[j].end;
                ++j;
            }
            if (j < tokens.size() && is(s, tokens[j], "{") && !b.name.empty()) {
                b.open = tokens[j].begin;
                out.push_back(b);
                stack.push_back(out.size() - 1);
                k = j;
            }
            continue;
        }
        if (is(s, t, "{")) {
            stack.push_back(std::string::npos);
        } else if (is(s, t, "}") && !stack.empty()) {
            if (stack.back() != std::string::npos) {
                out[stack.back()].close = t.begin;
            }
            stack.pop_back();
        }
    }
    return out;
}

std::size_t lineContentEnd(const std::string& s, std::size_t pos) {
    while (pos < s.size() && s[pos] != '\n' && s[pos] != '\r') {
        ++pos;
    }
    return pos;
}

bool onlyWhitespace(const std::string& s) {
    for (char c : s) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            return false;
        }
    }
    return true;
}

std::string baseName(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The text with [begin, end) blanked (same length), for a scaffolding check of what is left.
void blankOut(std::string& s, std::size_t begin, std::size_t end) {
    for (std::size_t i = begin; i < end && i < s.size(); ++i) {
        if (s[i] != '\n' && s[i] != '\r') {
            s[i] = ' ';
        }
    }
}

// The class's spans in `text`: its definition (with its template head and `;`) and its out-of-line definitions.
std::vector<std::pair<std::size_t, std::size_t>> classSpans(const std::string& text, const std::string& className) {
    std::vector<std::pair<std::size_t, std::size_t>> out;
    const ClassBody body = scanClass(text, className);
    if (body.found) {
        std::size_t end = body.close + 1;
        while (end < text.size() && (text[end] == ' ' || text[end] == '\t')) {
            ++end;
        }
        if (end < text.size() && text[end] == ';') {
            ++end;
        }
        out.emplace_back(body.templateStart, end);
    }
    for (const FunctionDefinition& d : definitionsOf(text, className)) {
        out.emplace_back(d.start, d.end);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Moves the class's text in one file from `oldScope` to `newScope`. False with `error` when its block is shared and the
// class's spans aren't together.
bool moveInFile(std::string& text, const std::string& className, const std::string& oldScope, const std::string& newScope,
                const std::string& fileName, std::string& error) {
    const std::string nl = newlineOf(text);
    const auto spans = classSpans(text, className);
    TextEdits edits(text);
    // `old::Name` written out (a qualified definition): the qualifier changes.
    if (!oldScope.empty()) {
        const std::string qualified = oldScope + "::" + className;
        for (std::size_t at = text.find(qualified); at != std::string::npos; at = text.find(qualified, at + qualified.size())) {
            const bool before = at > 0 && (std::isalnum(static_cast<unsigned char>(text[at - 1])) != 0 || text[at - 1] == '_');
            const std::size_t after = at + qualified.size();
            const bool tail = after < text.size() && (std::isalnum(static_cast<unsigned char>(text[after])) != 0 || text[after] == '_');
            if (!before && !tail) {
                edits.replace(at, oldScope.size() + 2, newScope.empty() ? std::string() : newScope + "::");
            }
        }
    }
    std::vector<std::pair<std::size_t, std::size_t>> written;
    if (spans.empty()) {
        text = edits.apply(written);
        return true;
    }
    const NamespaceBlock* block = nullptr;
    const std::vector<NamespaceBlock> blocks = namespaceBlocks(text);
    for (const NamespaceBlock& b : blocks) {
        if (b.name == oldScope && b.open < spans.front().first && spans.back().second <= b.close) {
            block = &b;
        }
    }
    if (!oldScope.empty() && block == nullptr) {
        text = edits.apply(written);   // only qualified definitions here
        return true;
    }
    // Alone in its block: the block is renamed (or taken away, for the global namespace).
    if (block != nullptr) {
        std::string rest = text.substr(block->open + 1, block->close - block->open - 1);
        for (const auto& span : spans) {
            blankOut(rest, span.first - block->open - 1, span.second - block->open - 1);
        }
        if (onlyScaffolding(rest)) {
            if (newScope.empty()) {
                edits.erase(lineStartAt(text, block->close), lineEndAt(text, block->close));
                edits.erase(lineStartAt(text, block->keyword), lineEndAt(text, block->open));
            } else {
                edits.replace(block->close, lineContentEnd(text, block->close) - block->close, "}  // namespace " + newScope);
                edits.replace(block->nameBegin, block->nameEnd - block->nameBegin, newScope);
            }
            text = edits.apply(written);
            return true;
        }
    }
    // Shared: the class's text gets its own block, the old one closed around it. Only when its spans are together.
    const std::size_t begin = lineStartAt(text, spans.front().first);
    const std::size_t end = lineEndAt(text, spans.back().second);
    std::string between = text.substr(begin, end - begin);
    for (const auto& span : spans) {
        blankOut(between, span.first - begin, span.second - begin);
    }
    for (std::size_t i = 0; i < between.size(); ++i) {
        if (between[i] == '/' && i + 1 < between.size() && (between[i + 1] == '/' || between[i + 1] == '*')) {
            blankOut(between, i, lineEndAt(between, i));
        }
    }
    if (!onlyWhitespace(between)) {
        error = fileName + " has other code between " + className + "'s definitions: move them together first";
        return false;
    }
    std::string head;
    std::string tail;
    if (block != nullptr && !newScope.empty() && onlyWhitespace(text.substr(block->open + 1, begin - block->open - 1))) {
        // First in the block: the block becomes the new one, and the old one opens again after the class.
        edits.replace(block->nameBegin, block->nameEnd - block->nameBegin, newScope);
        edits.insert(end, nl + "}  // namespace " + newScope + nl + nl + "namespace " + oldScope + " {" + nl);
        text = edits.apply(written);
        return true;
    }
    if (!oldScope.empty()) {
        head += "}  // namespace " + oldScope + nl + nl;
        tail += nl + "namespace " + oldScope + " {" + nl;
    }
    if (!newScope.empty()) {
        head += "namespace " + newScope + " {" + nl + nl;
        tail = nl + "}  // namespace " + newScope + nl + tail;
    }
    edits.insert(begin, head);
    edits.insert(end, end == text.size() && (text.empty() || text.back() != '\n') ? nl + tail : tail);
    text = edits.apply(written);
    return true;
}

}  // namespace

MemberEditResult planMoveNamespace(const MemberEditFiles& files, const std::string& className, const std::string& oldScope,
                                   const std::string& newScope) {
    MemberEditResult r;
    if (oldScope == newScope) {
        r.error = className + " is already in " + (newScope.empty() ? std::string("the global namespace") : newScope);
        return r;
    }
    std::size_t from = 0;
    while (from <= newScope.size() && !newScope.empty()) {
        std::size_t to = newScope.find("::", from);
        const std::string part = newScope.substr(from, to == std::string::npos ? std::string::npos : to - from);
        if (!isCppIdentifier(part)) {
            r.error = "'" + newScope + "' isn't a namespace name";
            return r;
        }
        if (to == std::string::npos) {
            break;
        }
        from = to + 2;
    }
    r.header = files.header;
    if (!moveInFile(r.header, className, oldScope, newScope, baseName(files.headerPath), r.error)) {
        return r;
    }
    r.source = files.source;
    if (!files.source.empty() && !moveInFile(r.source, className, oldScope, newScope, baseName(files.sourcePath), r.error)) {
        return r;
    }
    r.headerChanged = r.header != files.header;
    r.sourceChanged = r.source != files.source;
    r.ok = true;
    return r;
}

MemberEditResult planAddBase(const MemberEditFiles& files, const ClassTarget& owner, const std::string& base, MemberAccess access) {
    const ClassBody body = scanClass(files.header, owner.name, owner.line);
    if (!body.found) {
        return failure(files, "class " + owner.name + " was not found in the header");
    }
    const std::string b = trim(base);
    if (b.empty() || b == owner.name || b == owner.qualifiedName) {
        return failure(files, owner.name + " can't derive from itself");
    }
    if (!baseAsWritten(files.header, owner, b).empty()) {
        return failure(files, owner.name + " derives from " + b + " already");
    }
    const std::vector<SourceToken> tokens = codeTokens(files.header, body.keyword, body.open);
    bool hasBases = false;
    for (const SourceToken& t : tokens) {
        hasBases = hasBases || is(files.header, t, ":");
    }
    std::size_t end = body.open;
    while (end > body.keyword && std::isspace(static_cast<unsigned char>(files.header[end - 1])) != 0) {
        --end;
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    header.insert(end, std::string(hasBases ? ", " : " : ") + accessKeyword(access) + " " + b);
    return done(files, header, source);
}

MemberCopy copyOfMember(const MemberEditFiles& files, const MemberTarget& member) {
    MemberCopy out;
    Found found;
    if (!findMember(files.header, member, found, out.error)) {
        return out;
    }
    const ClassBody& body = found.body;
    const ClassItem& item = found.item();
    if (item.kind == ClassItem::Kind::Field && item.names.size() > 1) {
        out.error = "'" + member.name + "' is declared together with other fields: split the declaration first";
        return out;
    }
    out.name = member.name;
    out.isMethod = item.kind == ClassItem::Kind::Method;
    out.access = item.access;
    // Each line without the class's member indent.
    const std::string text = files.header.substr(item.lineStart, item.lineEnd - item.lineStart);
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        end = end == std::string::npos ? text.size() : end + 1;
        std::string line = text.substr(at, end - at);
        if (line.compare(0, body.memberIndent.size(), body.memberIndent) == 0) {
            line = line.substr(body.memberIndent.size());
        }
        out.lines += line;
        at = end;
    }
    if (out.isMethod && !item.hasBody) {
        if (member.headerDefinitionLine > 0 && member.definitionLine == 0) {
            out.error = "'" + member.name + "' is defined after a template's class body: move it by hand";
            return out;
        }
        if (member.definitionLine > 0) {
            const FunctionDefinition def = findDefinition(files.source, member.name, member.definitionLine);
            if (def.found) {
                out.definitionHead = files.source.substr(def.lineStart, def.qualifierBegin - def.lineStart);
                out.definitionTail = files.source.substr(def.nameBegin, def.end - def.nameBegin);
            }
        }
    }
    out.ok = true;
    return out;
}

MemberEditResult planPutMember(const MemberEditFiles& files, const ClassTarget& owner, const MemberCopy& member,
                               const DefinitionPlace& place) {
    const ClassBody body = scanClass(files.header, owner.name, owner.line);
    if (!body.found) {
        return failure(files, "class " + owner.name + " was not found in the header");
    }
    for (const ClassItem& item : body.items) {
        if ((item.kind == ClassItem::Kind::Field || item.kind == ClassItem::Kind::Method) && item.name == member.name) {
            return failure(files, owner.name + " already has a member called '" + member.name + "'");
        }
    }
    const bool defines = !member.definitionTail.empty();
    if (defines && (!hasSource(files) || !body.templateHead.empty())) {
        return failure(files, owner.name + (body.templateHead.empty() ? " has no .cpp for the definition of '" : " is a template: move '") +
                                  member.name + (body.templateHead.empty() ? "'" : "' by hand"));
    }
    std::string lines;
    std::size_t at = 0;
    while (at < member.lines.size()) {
        std::size_t end = member.lines.find('\n', at);
        end = end == std::string::npos ? member.lines.size() : end + 1;
        const std::string line = member.lines.substr(at, end - at);
        lines += (trim(line).empty() ? std::string() : body.memberIndent) + line;
        at = end;
    }
    if (!lines.empty() && lines.back() != '\n') {
        lines += body.newline;
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    insertInSection(files.header, body, member.access, -1, lines, header);
    if (defines) {
        const std::string nl = newlineOf(files.source.empty() ? files.header : files.source);
        FunctionDefinition after;
        if (!place.afterName.empty()) {
            after = findDefinition(files.source, place.afterName, place.afterLine);
        }
        std::string qualifier = (owner.qualifiedName.empty() ? owner.name : owner.qualifiedName) + "::";
        std::size_t offset = files.source.size();
        std::string prefix;
        if (after.found) {
            qualifier = files.source.substr(after.qualifierBegin, after.nameBegin - after.qualifierBegin);
            offset = after.lineEnd;
            if (offset > 0 && files.source[offset - 1] != '\n') {
                prefix = nl;
            }
        } else if (!files.source.empty() && files.source.back() != '\n') {
            prefix = nl;
        }
        source.insert(offset, prefix + nl + member.definitionHead + qualifier + member.definitionTail + nl);
    }
    return done(files, header, source);
}

namespace {

// `using <scope>::<name>;` or `using namespace <scope>;` anywhere before `before` (blanks allowed between tokens).
bool usingBefore(const std::string& s, std::size_t before, const std::string& scope, const std::string& name) {
    const std::vector<SourceToken> tokens = tokenizeCpp(s, 0, before);
    for (std::size_t k = 0; k + 1 < tokens.size(); ++k) {
        if (!is(s, tokens[k], "using")) {
            continue;
        }
        std::string spelled;
        std::size_t j = k + 1;
        for (; j < tokens.size() && !is(s, tokens[j], ";"); ++j) {
            spelled += s.substr(tokens[j].begin, tokens[j].end - tokens[j].begin);
        }
        if (j < tokens.size() && (spelled == "namespace" + scope || spelled == scope + "::" + name || spelled == "::" + scope + "::" + name)) {
            return true;
        }
    }
    return false;
}

} // namespace

MoveUsesResult moveUsesInFile(const std::string& text, const std::vector<std::size_t>& offsets, const std::string& className,
                              const std::string& oldScope, const std::string& newScope) {
    MoveUsesResult out;
    std::vector<std::size_t> sorted = offsets;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    const std::string qualifier = oldScope + "::";
    const std::vector<NamespaceBlock> blocks = namespaceBlocks(text);
    TextEdits edits(text);
    // `using old::Name;` (the index gives it no reference site): found in the text.
    if (!oldScope.empty()) {
        const std::vector<SourceToken> tokens = tokenizeCpp(text);
        for (std::size_t k = 0; k + 1 < tokens.size(); ++k) {
            if (!is(text, tokens[k], "using")) {
                continue;
            }
            std::size_t j = k + 1;
            std::string spelled;
            for (; j < tokens.size() && !is(text, tokens[j], ";"); ++j) {
                spelled += text.substr(tokens[j].begin, tokens[j].end - tokens[j].begin);
            }
            const std::string wanted = oldScope + "::" + className;
            if (j < tokens.size() && (spelled == wanted || spelled == "::" + wanted)) {
                const std::size_t nameAt = tokens[j - 1].begin;
                if (std::find(sorted.begin(), sorted.end(), nameAt) == sorted.end()) {
                    sorted.push_back(nameAt);
                }
            }
        }
        std::sort(sorted.begin(), sorted.end());
    }
    for (std::size_t at : sorted) {
        if (at + className.size() > text.size() || text.compare(at, className.size(), className) != 0) {
            continue;
        }
        if (!oldScope.empty() && at >= qualifier.size() && text.compare(at - qualifier.size(), qualifier.size(), qualifier) == 0) {
            // `old::Name`, a using-declaration's included; a global target keeps a using-declaration valid with `::`.
            std::size_t lineStart = lineStartAt(text, at);
            const std::string before = trim(text.substr(lineStart, at - qualifier.size() - lineStart));
            const bool usingDecl = before == "using" || (before.size() > 5 && before.compare(before.size() - 5, 5, "using") == 0);
            edits.replace(at - qualifier.size(), qualifier.size(), newScope.empty() ? (usingDecl ? "::" : "") : newScope + "::");
            continue;
        }
        if (at >= 2 && text.compare(at - 2, 2, "::") == 0) {
            continue;   // qualified some other way (an alias, the global scope)
        }
        if (newScope.empty() || oldScope.empty()) {
            continue;   // to the global namespace a bare name still resolves; from it, the class's own files say
        }
        bool inside = false;
        for (const NamespaceBlock& b : blocks) {
            inside = inside || (b.name == oldScope && b.open < at && at < b.close);
        }
        if (inside || usingBefore(text, at, oldScope, className)) {
            edits.insert(at, newScope + "::");
        } else {
            out.left.push_back(at);   // through a using-directive the file doesn't hold (from a header)
        }
    }
    std::vector<std::pair<std::size_t, std::size_t>> written;
    out.text = edits.apply(written);
    return out;
}

} // namespace cpptools_codegen
