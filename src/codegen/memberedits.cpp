#include "cpptools_codegen/memberedits.h"

#include "cpptools_codegen/classbody.h"
#include "cpptools_codegen/projectedits.h"

#include <clang/Format/Format.h>
#include <clang/Tooling/Core/Replacement.h>

#include <algorithm>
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

// A definition's text (no trailing line break): signature with `qualifier` before the name, and a body.
std::string definitionText(const Declaration& d, const std::string& qualifier, const std::vector<std::string>& bodyLines,
                           const SourceStyle& style, const std::string& nl, std::size_t& unnamed) {
    std::string out;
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

// Writes definitions into `source` at the place (after the definition named there, else at the end), qualified as
// that definition is (else with the class's qualified name).
void writeDefinitions(const MemberEditFiles& files, const ClassTarget& owner, const DefinitionPlace& place,
                      const std::vector<std::pair<Declaration, std::vector<std::string>>>& definitions, bool nameUnnamed,
                      TextEdits& edits) {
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
    for (const auto& def : definitions) {
        std::size_t unnamed = nameUnnamed ? 1 : 0;
        out += nl + definitionText(def.first, qualifier, def.second, style, nl, unnamed) + nl;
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
    FunctionDefinition def;
    if (method.definitionLine > 0 && !item.hasBody) {
        def = findDefinition(files.source, method.name, method.definitionLine);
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
            const std::vector<SourceToken> tokens = codeTokens(files.source, def.parenClose, def.bodyOpen);
            const SourceToken* c = findWord(files.source, tokens, def.parenClose + 1, def.bodyOpen, "const");
            if (on && c == nullptr) {
                source.insert(def.parenClose + 1, " const");
            } else if (!on && c != nullptr) {
                eraseWord(files.source, *c, source);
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
                    const std::vector<SourceToken> tokens = codeTokens(files.source, def.parenClose, def.bodyOpen);
                    const SourceToken* c = findWord(files.source, tokens, def.parenClose + 1, def.bodyOpen, "const");
                    if (c != nullptr) {
                        eraseWord(files.source, *c, source);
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
            if (method.definitionLine == 0) {
                const Declaration d = parseDeclaration(memberDeclaration(h, method));
                if (d.ok && hasSource(files)) {
                    writeDefinitions(files, method.owner, place, { { d, emptyBody(d) } }, false, source);
                } else if (d.ok) {
                    // No .cpp: an empty body in the class.
                    header.replace(item.end - 1, 1, std::string(" {}"));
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
    if (hasSource(files) || pure) {
        insertInSection(files.header, body, access, -1, body.memberIndent + decl + ";" + body.newline, header);
        if (!pure) {
            writeDefinitions(files, owner, place, { { d, emptyBody(d) } }, false, source);
        }
    } else {
        std::string inlineBody = d.isVoid ? " {}" : " { return {}; }";
        insertInSection(files.header, body, access, -1, body.memberIndent + decl + inlineBody + body.newline, header);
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
    if (method.definitionLine > 0 && !item.hasBody) {
        const FunctionDefinition def = findDefinition(files.source, method.name, method.definitionLine);
        if (def.found && def.parenClose > def.parenOpen) {
            std::vector<std::string> defined = splitArguments(files.source.substr(def.parenOpen + 1, def.parenClose - def.parenOpen - 1));
            if (defined.size() == 1 && defined[0] == "void") {
                defined.clear();
            }
            if (defined.size() != declared.size()) {
                return failure(files, "the definition of '" + method.name + "' has a different number of parameters");
            }
            source.replace(def.parenOpen + 1, def.parenClose - def.parenOpen - 1, listText(defined, false));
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
    if (member.isMethod && member.definitionLine > 0 && !item.hasBody) {
        const FunctionDefinition def = findDefinition(files.source, member.name, member.definitionLine);
        if (def.found) {
            std::size_t to = def.lineEnd;
            const std::string& s = files.source;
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
                source.erase(from, to);
                return done(files, header, source);
            }
            source.erase(def.lineStart, to);
        }
    }
    return done(files, header, source);
}

MemberEditResult planImplement(const MemberEditFiles& files, const std::vector<MemberTarget>& methods,
                               const DefinitionPlace& place) {
    if (methods.empty()) {
        return failure(files, "nothing to implement");
    }
    if (!hasSource(files)) {
        return failure(files, "there is no .cpp to write the definitions in");
    }
    std::vector<std::pair<Declaration, std::vector<std::string>>> definitions;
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
        definitions.emplace_back(d, emptyBody(d));
    }
    TextEdits header(files.header);
    TextEdits source(files.source);
    writeDefinitions(files, methods.front().owner, place, definitions, false, source);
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
        const bool inClass = !hasSource(files);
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
        writeDefinitions(files, owner, place, definitions, true, source);
    }
    return done(files, header, source);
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

} // namespace cpptools_codegen
